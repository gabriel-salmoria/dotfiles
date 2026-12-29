use crate::ipc::{AlbumMeta, ArtistProfileResult, LyricsLineMeta, LyricsResult, RadioResult};
use crate::queue::TrackMeta;
use librespot_core::{Session, SpotifyId, SpotifyUri};
use librespot_metadata::{
    Album as SpAlbum, Artist as SpArtist, Lyrics as SpLyrics, Metadata, Playlist as SpPlaylist,
    Track as SpTrack, image::Image, lyrics::SyncType,
};
use librespot_protocol::autoplay_context_request::AutoplayContextRequest;
use std::collections::HashSet;
use std::sync::Arc;
use tokio::sync::Semaphore;

fn uri_to_id(uri: &SpotifyUri) -> String {
    match uri.to_uri() {
        Ok(s) => s.rsplit(':').next().unwrap_or("").to_string(),
        Err(_) => String::new(),
    }
}

fn pick_image_url(images: &[Image]) -> String {
    if images.is_empty() {
        return String::new();
    }
    let mut best = &images[0];
    let mut best_diff = (best.width - 300).abs();
    for img in images.iter().skip(1) {
        let diff = (img.width - 300).abs();
        if diff < best_diff {
            best = img;
            best_diff = diff;
        }
    }
    match best.id.to_base16() {
        Ok(hex) => format!("https://i.scdn.co/image/{hex}"),
        Err(_) => String::new(),
    }
}

fn sp_track_to_meta(t: &SpTrack) -> TrackMeta {
    let uri = t.id.to_uri().unwrap_or_default();
    let artist_names: Vec<&str> = t.artists.0.iter().map(|a| a.name.as_str()).collect();
    let artist_id_vec: Vec<String> = t.artists.0.iter().map(|a| uri_to_id(&a.id)).collect();
    let artist_id = artist_id_vec.first().cloned().unwrap_or_default();
    let album_id = uri_to_id(&t.album.id);
    let cover_url = if !t.album.covers.0.is_empty() {
        pick_image_url(&t.album.covers.0)
    } else {
        pick_image_url(&t.album.cover_group.0)
    };
    TrackMeta {
        uri,
        title: t.name.clone(),
        artist: artist_names.join(", "),
        album: t.album.name.clone(),
        album_id,
        artist_id,
        artist_parts: artist_names.join("|"),
        artist_ids: artist_id_vec.join("|"),
        cover_url,
        duration_ms: t.duration.max(0) as u32,
    }
}

fn sp_album_to_meta(a: &SpAlbum) -> AlbumMeta {
    let id = uri_to_id(&a.id);
    let artist_names: Vec<&str> = a.artists.0.iter().map(|ar| ar.name.as_str()).collect();
    let artist_id_vec: Vec<String> = a.artists.0.iter().map(|ar| uri_to_id(&ar.id)).collect();
    let artist_id = artist_id_vec.first().cloned().unwrap_or_default();
    let cover_url = if !a.covers.0.is_empty() {
        pick_image_url(&a.covers.0)
    } else {
        pick_image_url(&a.cover_group.0)
    };
    let total_tracks: i32 = a.discs.0.iter().map(|d| d.tracks.0.len() as i32).sum();
    let release_date = a.date.to_string();
    AlbumMeta {
        id,
        name: a.name.clone(),
        artist: artist_names.join(", "),
        artist_id,
        artist_parts: artist_names.join("|"),
        artist_ids: artist_id_vec.join("|"),
        cover_url,
        release_date: release_date.chars().take(10).collect(),
        total_tracks,
    }
}

async fn resolve_tracks_batch(session: &Session, uris: Vec<SpotifyUri>, limit: usize) -> Vec<TrackMeta> {
    let sem = Arc::new(Semaphore::new(8));
    let mut handles = Vec::new();
    for (idx, uri) in uris.into_iter().take(limit).enumerate() {
        let sess = session.clone();
        let s = sem.clone();
        handles.push(tokio::spawn(async move {
            let _permit = s.acquire().await.ok()?;
            let t = SpTrack::get(&sess, &uri).await.ok()?;
            Some((idx, sp_track_to_meta(&t)))
        }));
    }
    let mut results = Vec::new();
    for h in handles {
        if let Ok(Some(item)) = h.await {
            results.push(item);
        }
    }
    results.sort_by_key(|(idx, _)| *idx);
    results.into_iter().map(|(_, m)| m).collect()
}

async fn resolve_albums_batch(session: &Session, uris: Vec<SpotifyUri>, limit: usize) -> Vec<AlbumMeta> {
    let sem = Arc::new(Semaphore::new(8));
    let mut handles = Vec::new();
    for (idx, uri) in uris.into_iter().take(limit).enumerate() {
        let sess = session.clone();
        let s = sem.clone();
        handles.push(tokio::spawn(async move {
            let _permit = s.acquire().await.ok()?;
            let a = SpAlbum::get(&sess, &uri).await.ok()?;
            Some((idx, sp_album_to_meta(&a)))
        }));
    }
    let mut results = Vec::new();
    for h in handles {
        if let Ok(Some(item)) = h.await {
            results.push(item);
        }
    }
    results.sort_by_key(|(idx, _)| *idx);
    results.into_iter().map(|(_, m)| m).collect()
}

pub async fn fetch_artist_profile(session: &Session, artist_id: &str) -> Result<ArtistProfileResult, String> {
    let uri_str = if artist_id.starts_with("spotify:") {
        artist_id.to_string()
    } else {
        format!("spotify:artist:{artist_id}")
    };
    let sp_uri = SpotifyUri::from_uri(&uri_str).map_err(|e| format!("Invalid artist URI: {e}"))?;
    let artist = SpArtist::get(session, &sp_uri)
        .await
        .map_err(|e| format!("Artist metadata failed: {e}"))?;

    let cover_url = if !artist.portrait_group.0.is_empty() {
        pick_image_url(&artist.portrait_group.0)
    } else {
        pick_image_url(&artist.portraits.0)
    };

    // Pick country-matching or first top_tracks list
    let country = session.country();
    let top_uris: Vec<SpotifyUri> = artist
        .top_tracks
        .0
        .iter()
        .find(|tt| tt.country.eq_ignore_ascii_case(&country))
        .or_else(|| artist.top_tracks.0.iter().find(|tt| tt.country.is_empty()))
        .or_else(|| artist.top_tracks.0.first())
        .map(|tt| tt.tracks.0.clone())
        .unwrap_or_default();

    // Collect primary release from each AlbumGroup (albums first, then singles)
    let mut album_uris: Vec<SpotifyUri> = Vec::new();
    let mut seen: HashSet<String> = HashSet::new();
    for grp in artist.albums.0.iter().chain(artist.singles.0.iter()) {
        if let Some(u) = grp.0.0.first() {
            if let Ok(s) = u.to_uri() {
                if seen.insert(s) {
                    album_uris.push(u.clone());
                }
            }
        }
    }

    let (tracks, albums) = tokio::join!(
        resolve_tracks_batch(session, top_uris, 10),
        resolve_albums_batch(session, album_uris, 24)
    );

    Ok(ArtistProfileResult {
        kind: "artist_profile",
        id: uri_to_id(&artist.id),
        name: artist.name,
        cover_url,
        tracks,
        albums,
    })
}

fn extract_radio_playlist_uri(v: &serde_json::Value) -> Option<String> {
    if let Some(arr) = v.get("mediaItems").and_then(|x| x.as_array()) {
        for item in arr {
            if let Some(u) = item.get("uri").and_then(|s| s.as_str()) {
                if u.starts_with("spotify:playlist:") {
                    return Some(u.to_string());
                }
            }
        }
    }
    if let Some(u) = v.get("uri").and_then(|s| s.as_str()) {
        if u.starts_with("spotify:playlist:") {
            return Some(u.to_string());
        }
    }
    None
}

pub async fn fetch_autoplay_uris(
    session: &Session,
    seed_uri: &str,
    recent_uris: &[String],
) -> Result<Vec<SpotifyUri>, String> {
    let mut req = AutoplayContextRequest::new();
    req.context_uri = Some(seed_uri.to_string());
    req.recent_track_uri = recent_uris.iter().take(5).cloned().collect();

    let ctx = session
        .spclient()
        .get_autoplay_context(&req)
        .await
        .map_err(|e| format!("Autoplay request failed: {e}"))?;

    let mut out = Vec::new();
    for page in &ctx.pages {
        for tr in &page.tracks {
            if let Some(uri_s) = tr.uri.as_deref() {
                if let Ok(u) = SpotifyUri::from_uri(uri_s) {
                    out.push(u);
                }
            }
        }
    }
    Ok(out)
}

pub async fn fetch_song_radio(
    session: &Session,
    seed_uri: &str,
    seed_title: &str,
) -> Result<RadioResult, String> {
    let sp_uri = SpotifyUri::from_uri(seed_uri).map_err(|e| format!("Invalid track URI: {e}"))?;

    // Strategy 1: Official Spotify "Go to Song Radio" 50-track playlist
    let mut playlist_uri_out = String::new();
    let mut radio_title = if seed_title.is_empty() {
        "Song Radio".to_string()
    } else {
        format!("{seed_title} Radio")
    };
    let mut track_uris: Vec<SpotifyUri> = Vec::new();

    if let Ok(bytes) = session.spclient().get_radio_for_track(&sp_uri).await {
        if let Ok(val) = serde_json::from_slice::<serde_json::Value>(&bytes) {
            if let Some(pl_uri_s) = extract_radio_playlist_uri(&val) {
                if let Ok(pl_uri) = SpotifyUri::from_uri(&pl_uri_s) {
                    if let Ok(pl) = SpPlaylist::get(session, &pl_uri).await {
                        playlist_uri_out = pl_uri_s;
                        if !pl.attributes.name.is_empty() {
                            radio_title = pl.attributes.name;
                        }
                        for it in &pl.contents.items.0 {
                            if matches!(it.id, SpotifyUri::Track { .. }) {
                                track_uris.push(it.id.clone());
                            }
                        }
                    }
                }
            }
        }
    }

    // Strategy 2: Modern Spotify Autoplay context fallback
    if track_uris.is_empty() {
        if let Ok(auto_uris) = fetch_autoplay_uris(session, seed_uri, &[seed_uri.to_string()]).await {
            track_uris = auto_uris;
        }
    }

    // Strategy 3: Radio Apollo tracks endpoint fallback
    if track_uris.is_empty() {
        if let Ok(bytes) = session
            .spclient()
            .get_apollo_station("tracks", seed_uri, Some(50), Vec::new(), false)
            .await
        {
            if let Ok(val) = serde_json::from_slice::<serde_json::Value>(&bytes) {
                if let Some(arr) = val.get("tracks").and_then(|x| x.as_array()) {
                    for tr in arr {
                        if let Some(u) = tr.get("uri").and_then(|s| s.as_str()) {
                            if let Ok(su) = SpotifyUri::from_uri(u) {
                                track_uris.push(su);
                            }
                        }
                    }
                }
            }
        }
    }

    if track_uris.is_empty() {
        return Err("Spotify returned no Song Radio tracks".to_string());
    }

    let tracks = resolve_tracks_batch(session, track_uris, 50).await;
    Ok(RadioResult {
        kind: "radio_result",
        seed_uri: seed_uri.to_string(),
        playlist_uri: playlist_uri_out,
        title: radio_title,
        tracks,
    })
}

pub async fn fetch_autoplay_tracks(
    session: &Session,
    seed_uri: &str,
    recent_uris: &[String],
) -> Vec<TrackMeta> {
    if let Ok(uris) = fetch_autoplay_uris(session, seed_uri, recent_uris).await {
        if !uris.is_empty() {
            return resolve_tracks_batch(session, uris, 20).await;
        }
    }
    if let Ok(r) = fetch_song_radio(session, seed_uri, "").await {
        return r.tracks.into_iter().take(20).collect();
    }
    Vec::new()
}

pub async fn fetch_lyrics(session: &Session, track_id: &str) -> LyricsResult {
    let raw_id = track_id.rsplit(':').next().unwrap_or(track_id);
    let Ok(sp_id) = SpotifyId::from_base62(raw_id) else {
        return LyricsResult {
            kind: "lyrics_result",
            track_id: raw_id.to_string(),
            source: "Spotify",
            ok: false,
            synced: false,
            lines: Vec::new(),
        };
    };

    match SpLyrics::get(session, &sp_id).await {
        Ok(lyr) if !lyr.lyrics.lines.is_empty() => {
            let synced = lyr.lyrics.sync_type == SyncType::LineSynced;
            let lines = lyr
                .lyrics
                .lines
                .into_iter()
                .map(|l| LyricsLineMeta {
                    start_ms: l.start_time_ms.parse::<u32>().unwrap_or(0),
                    words: l.words,
                })
                .collect();
            LyricsResult {
                kind: "lyrics_result",
                track_id: raw_id.to_string(),
                source: "Spotify",
                ok: true,
                synced,
                lines,
            }
        }
        _ => LyricsResult {
            kind: "lyrics_result",
            track_id: raw_id.to_string(),
            source: "Spotify",
            ok: false,
            synced: false,
            lines: Vec::new(),
        },
    }
}

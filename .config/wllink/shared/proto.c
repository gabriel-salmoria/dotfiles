#include "proto.h"
#include <stdlib.h>
#include <string.h>

void replay_window_init(ReplayWindow *rw) {
    memset(rw, 0, sizeof(*rw));
}

bool replay_window_check(const ReplayWindow *rw, uint64_t seq) {
    if (!rw->initialized) return true;
    if (seq > rw->max_seq) return true;
    uint64_t diff = rw->max_seq - seq;
    if (diff >= 64U) return false;
    return ((rw->bitmap >> diff) & 1ULL) == 0ULL;
}

void replay_window_accept(ReplayWindow *rw, uint64_t seq) {
    if (!rw->initialized) {
        rw->initialized = true;
        rw->max_seq = seq;
        rw->bitmap = 1ULL;
        return;
    }
    if (seq > rw->max_seq) {
        uint64_t shift = seq - rw->max_seq;
        if (shift >= 64U) rw->bitmap = 1ULL;
        else rw->bitmap = (rw->bitmap << shift) | 1ULL;
        rw->max_seq = seq;
    } else {
        uint64_t diff = rw->max_seq - seq;
        if (diff < 64U) rw->bitmap |= (1ULL << diff);
    }
}

void proto_encode_beacon(uint8_t out[BEACON_SIZE], uint8_t flags, uint16_t tcp_port,
                         const uint8_t pubkey_prefix[8]) {
    out[0] = 'W'; out[1] = 'L'; out[2] = 'L'; out[3] = 'K';
    out[4] = WLLINK_PROTO_VER;
    out[5] = flags;
    wl_put_u16(out + 6, tcp_port);
    memcpy(out + 8, pubkey_prefix, 8);
}

bool proto_decode_beacon(const uint8_t in[BEACON_SIZE], uint8_t *out_flags,
                         uint16_t *out_tcp_port, uint8_t out_prefix[8]) {
    if (in[0] != 'W' || in[1] != 'L' || in[2] != 'L' || in[3] != 'K') return false;
    if (in[4] != WLLINK_PROTO_VER) return false;
    if (out_flags) *out_flags = in[5];
    if (out_tcp_port) *out_tcp_port = wl_get_u16(in + 6);
    if (out_prefix) memcpy(out_prefix, in + 8, 8);
    return true;
}

void proto_pack_cam_params(uint8_t out[10], const CamParams *cp) {
    wl_put_u16(out + 0, cp->width);
    wl_put_u16(out + 2, cp->height);
    out[4] = cp->fps;
    out[5] = cp->lens;
    out[6] = cp->torch;
    out[7] = cp->rotation;
    wl_put_u16(out + 8, cp->bitrate_kbps);
}

void proto_unpack_cam_params(const uint8_t in[10], CamParams *cp) {
    cp->width        = wl_get_u16(in + 0);
    cp->height       = wl_get_u16(in + 2);
    cp->fps          = in[4];
    cp->lens         = in[5];
    cp->torch        = in[6];
    cp->rotation     = in[7];
    cp->bitrate_kbps = wl_get_u16(in + 8);
}

void video_reasm_init(VideoReassembler *vr) {
    memset(vr, 0, sizeof(*vr));
}

void video_reasm_free(VideoReassembler *vr) {
    if (!vr) return;
    free(vr->buf);
    free(vr->frag_lens);
    free(vr->frag_seen);
    memset(vr, 0, sizeof(*vr));
}

static bool video_reasm_ensure(VideoReassembler *vr, size_t need_bytes, uint16_t total_frags) {
    if (need_bytes > WLLINK_MAX_VIDEO_FRAME || total_frags == 0 || total_frags > WLLINK_MAX_VIDEO_FRAGS) {
        return false;
    }
    if (need_bytes > vr->buf_cap) {
        size_t ncap = vr->buf_cap ? vr->buf_cap : 65536U;
        while (ncap < need_bytes) ncap *= 2U;
        if (ncap > WLLINK_MAX_VIDEO_FRAME) ncap = WLLINK_MAX_VIDEO_FRAME;
        uint8_t *nb = realloc(vr->buf, ncap);
        if (!nb) return false;
        vr->buf = nb;
        vr->buf_cap = ncap;
    }
    if (!vr->frag_lens) {
        vr->frag_lens = calloc(WLLINK_MAX_VIDEO_FRAGS, sizeof(uint32_t));
        vr->frag_seen = calloc(WLLINK_MAX_VIDEO_FRAGS, sizeof(uint8_t));
        if (!vr->frag_lens || !vr->frag_seen) return false;
    }
    return true;
}

int video_reasm_push(VideoReassembler *vr, const uint8_t *pkt, size_t pkt_len,
                     const uint8_t **out_data, size_t *out_len,
                     uint32_t *out_pts_us, uint8_t *out_flags) {
    if (!vr || !pkt || pkt_len < VIDEO_HDR_SIZE) return -1;

    uint32_t fid    = wl_get_u32(pkt + 0);
    uint32_t pts    = wl_get_u32(pkt + 4);
    uint16_t fidx   = wl_get_u16(pkt + 8);
    uint16_t ftotal = wl_get_u16(pkt + 10);
    uint8_t  flags  = pkt[12];
    const uint8_t *data = pkt + VIDEO_HDR_SIZE;
    size_t dlen = pkt_len - VIDEO_HDR_SIZE;

    if (ftotal == 0 || ftotal > WLLINK_MAX_VIDEO_FRAGS || fidx >= ftotal || dlen == 0) return -1;

    /* Fast path: unfragmented single-packet frame (always used on USB TCP!) */
    if (ftotal == 1 && fidx == 0) {
        if (!vr->active && vr->has_last_fid && (int32_t)(fid - vr->last_completed_fid) <= 0) {
            return 0; /* stale duplicate/out-of-order frame */
        }
        int lost_prev = (vr->active && vr->frag_received < vr->frag_total) ? 1 : 0;
        if (vr->has_last_fid && fid != vr->last_completed_fid + 1U) lost_prev = 1;
        vr->active = false;
        vr->has_last_fid = true;
        vr->last_completed_fid = fid;
        if (out_data) *out_data = data;
        if (out_len) *out_len = dlen;
        if (out_pts_us) *out_pts_us = pts;
        if (out_flags) *out_flags = flags;
        return lost_prev ? 2 : 1;
    }

    int ret_drop = 0;
    if (!vr->active || fid != vr->frame_id) {
        /* Ignore stale older frame IDs (with wrap-around comparison) */
        if (vr->active && (int32_t)(fid - vr->frame_id) < 0) return 0;
        if (!vr->active && vr->has_last_fid && (int32_t)(fid - vr->last_completed_fid) <= 0) return 0;
        if (vr->active && vr->frag_received < vr->frag_total) ret_drop = -1;
        if (vr->has_last_fid && fid != vr->last_completed_fid + 1U) ret_drop = -1;
        size_t est_stride = (dlen > WLLINK_VIDEO_FRAG_MAX) ? dlen : WLLINK_VIDEO_FRAG_MAX;
        if (!video_reasm_ensure(vr, (size_t)ftotal * est_stride, ftotal)) return -1;
        memset(vr->frag_seen, 0, ftotal);
        memset(vr->frag_lens, 0, (size_t)ftotal * sizeof(uint32_t));
        vr->active = true;
        vr->frame_id = fid;
        vr->pts_us = pts;
        vr->flags = flags;
        vr->frag_total = ftotal;
        vr->frag_received = 0;
        vr->max_frag_len = (uint16_t)est_stride;
        vr->total_bytes = 0;
    }

    if (fidx >= vr->frag_total || dlen > vr->max_frag_len) return -1;
    if (vr->frag_seen[fidx]) return 0; /* duplicate UDP packet */

    size_t off = (size_t)fidx * (size_t)vr->max_frag_len;
    if (off + dlen > vr->buf_cap) return -1;
    memcpy(vr->buf + off, data, dlen);
    vr->frag_seen[fidx] = 1;
    vr->frag_lens[fidx] = (uint32_t)dlen;
    vr->frag_received++;
    vr->total_bytes += (uint32_t)dlen;

    if (vr->frag_received < vr->frag_total) return ret_drop;

    /* Compact fragments in-place if non-final fragments were smaller than max_frag_len */
    size_t wpos = 0;
    for (uint16_t i = 0; i < vr->frag_total; i++) {
        size_t src_off = (size_t)i * (size_t)vr->max_frag_len;
        uint32_t fl = vr->frag_lens[i];
        if (wpos != src_off) memmove(vr->buf + wpos, vr->buf + src_off, fl);
        wpos += fl;
    }
    vr->active = false;
    vr->has_last_fid = true;
    vr->last_completed_fid = vr->frame_id;
    if (out_data) *out_data = vr->buf;
    if (out_len) *out_len = wpos;
    if (out_pts_us) *out_pts_us = vr->pts_us;
    if (out_flags) *out_flags = vr->flags;
    return 1;
}

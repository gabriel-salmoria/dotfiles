#define _GNU_SOURCE
#include "store.h"

#include <ctype.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

#define BROWSE_PAGE_SIZE 36
#define BROWSE_MAX_ITEMS 360

static const StoreCategory g_categories[] = {
    { "All Genres",   0 },
    { "Action",       19 },
    { "RPG",          122 },
    { "Indie",        492 },
    { "Metroidvania", 1628 },
    { "Soulslike",    29482 },
    { "Roguelike",    1716 },
    { "Horror",       1667 },
    { "Strategy",     9 },
    { "Open World",   1695 },
    { "Co-op",        1685 },
    { "Platformer",   1625 },
    { "Simulation",   599 },
};

static const struct { uint32_t id; const char *name; } g_tag_names[] = {
    { 19,    "Action" },
    { 21,    "Adventure" },
    { 122,   "RPG" },
    { 492,   "Indie" },
    { 9,     "Strategy" },
    { 599,   "Simulation" },
    { 1628,  "Metroidvania" },
    { 29482, "Soulslike" },
    { 1716,  "Roguelike" },
    { 3959,  "Roguelite" },
    { 1667,  "Horror" },
    { 1721,  "Psychological Horror" },
    { 1695,  "Open World" },
    { 1685,  "Co-op" },
    { 3843,  "Online Co-op" },
    { 3859,  "Multiplayer" },
    { 1625,  "Platformer" },
    { 5379,  "2D Platformer" },
    { 1663,  "FPS" },
    { 1774,  "Shooter" },
    { 1662,  "Survival" },
    { 1664,  "Puzzle" },
    { 1742,  "Story Rich" },
    { 4604,  "Dark Fantasy" },
    { 1684,  "Fantasy" },
    { 3942,  "Sci-Fi" },
    { 4115,  "Cyberpunk" },
    { 4231,  "Action RPG" },
    { 1646,  "Hack and Slash" },
    { 4106,  "Action-Adventure" },
    { 1773,  "Arcade" },
    { 699,   "Racing" },
    { 701,   "Sports" },
    { 1676,  "RTS" },
    { 1677,  "Turn-Based" },
    { 1741,  "Turn-Based Strategy" },
    { 4325,  "Turn-Based Combat" },
    { 4364,  "Grand Strategy" },
    { 1708,  "Tactical" },
    { 1687,  "Stealth" },
    { 3810,  "Sandbox" },
    { 1643,  "Building" },
    { 1702,  "Crafting" },
    { 4026,  "Difficult" },
    { 3871,  "2D" },
    { 3964,  "Pixel Graphics" },
    { 4085,  "Anime" },
    { 1654,  "Relaxing" },
    { 17305, "Strategy RPG" },
    { 4434,  "JRPG" },
    { 3799,  "Visual Novel" },
    { 1697,  "Third Person" },
    { 3834,  "Exploration" },
    { 1645,  "Tower Defense" },
    { 7332,  "Base Building" },
    { 8945,  "Resource Management" },
    { 4166,  "Atmospheric" },
    { 4342,  "Dark" },
    { 128,   "MMO" },
    { 1754,  "MMORPG" },
    { 113,   "Free to Play" },
};

size_t store_category_count(void) {
    return sizeof(g_categories) / sizeof(g_categories[0]);
}

const StoreCategory *store_category_get(size_t idx) {
    if (idx >= store_category_count()) return NULL;
    return &g_categories[idx];
}

const char *store_category_name(uint32_t tagid) {
    if (tagid == 0) return "All Genres";
    for (size_t i = 0; i < store_category_count(); i++) {
        if (g_categories[i].tagid == tagid) return g_categories[i].name;
    }
    for (size_t i = 0; i < sizeof(g_tag_names) / sizeof(g_tag_names[0]); i++) {
        if (g_tag_names[i].id == tagid) return g_tag_names[i].name;
    }
    return "Category";
}

uint32_t store_tagid_for_genre_name(const char *genre_name) {
    if (!genre_name || !*genre_name) return 0;
    for (size_t i = 1; i < store_category_count(); i++) {
        if (strcasecmp(g_categories[i].name, genre_name) == 0) return g_categories[i].tagid;
    }
    for (size_t i = 0; i < sizeof(g_tag_names) / sizeof(g_tag_names[0]); i++) {
        if (strcasecmp(g_tag_names[i].name, genre_name) == 0) return g_tag_names[i].id;
    }
    if (strcasecmp(genre_name, "Casual") == 0) return 597;
    if (strcasecmp(genre_name, "Massively Multiplayer") == 0) return 128;
    if (strcasecmp(genre_name, "Free To Play") == 0) return 113;
    return 0;
}

static const char *lookup_tag_name(uint32_t id) {
    for (size_t i = 0; i < sizeof(g_tag_names) / sizeof(g_tag_names[0]); i++) {
        if (g_tag_names[i].id == id) return g_tag_names[i].name;
    }
    return NULL;
}

typedef enum {
    JOB_DISCOVER = 0,
    JOB_BROWSE,
    JOB_SEARCH,
    JOB_WISHLIST,
    JOB_DETAIL,
    JOB_WISHLIST_TOGGLE,
    JOB_QR_BEGIN,
    JOB_QR_POLL,
} JobKind;

typedef struct StoreJob {
    JobKind kind;
    uint32_t appid;
    bool flag;
    char query[128];
    StoreQuery bq;
    uint32_t start;
    uint32_t gen;
    struct StoreJob *next;
} StoreJob;

struct StoreClient {
    char config_dir[PATH_MAX - 64];
    char steamid64[32];

    int efd;
    pthread_t thr;
    bool thr_started;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    bool stop;
    StoreJob *req_head, *req_tail;

    /* Discover shelves */
    StoreItem *disc_featured; size_t disc_featured_cnt;
    StoreItem *disc_specials; size_t disc_specials_cnt;
    StoreItem *disc_tops;     size_t disc_tops_cnt;
    StoreItem *disc_under50;  size_t disc_under50_cnt;
    StoreItem *disc_new;      size_t disc_new_cnt;
    bool discover_loaded;
    bool discover_loading;

    /* Paginated Browse */
    StoreQuery browse_q;
    StoreItem *browse_items;
    size_t browse_cnt;
    size_t browse_cap;
    uint32_t browse_total;
    uint32_t browse_next_start;
    uint32_t browse_gen;
    bool browse_has_more;
    bool browse_loaded;
    bool browse_loading;
    bool browse_loading_more;

    /* Search */
    StoreItem *search_items; size_t search_cnt;
    char search_query[128];
    bool search_loading;

    /* Wishlist */
    StoreItem *wishlist;     size_t wishlist_cnt;
    bool wishlist_loaded;
    bool wishlist_loading;
    int wishlist_sale_cnt;

    /* Store Detail */
    StoreDetail detail;
    uint32_t detail_req_appid;
    bool detail_loading;

    /* Steam Guard QR / Web API Auth */
    bool signed_in;
    char access_token[2048];
    char refresh_token[2048];
    bool qr_active;
    bool qr_just_ok;
    char qr_url[128];
    char qr_client_id[64];
    char qr_request_id[128];
    char qr_status[128];
    uint32_t pending_wl_appid;

    char pending_toast[224];
    bool dirty;
};

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    safe_copy(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') { *p = '\0'; mkdir(tmp, 0755); *p = '/'; }
    }
    mkdir(tmp, 0755);
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} HttpBuf;

static size_t http_write_cb(void *ptr, size_t sz, size_t nm, void *ud) {
    size_t n = sz * nm;
    HttpBuf *b = ud;
    if (b->len + n > 4U * 1024U * 1024U) return 0;
    if (b->len + n + 1 > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 16384;
        while (ncap < b->len + n + 1) ncap *= 2;
        char *p = realloc(b->data, ncap);
        if (!p) return 0;
        b->data = p;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, ptr, n);
    b->len += n;
    b->data[b->len] = '\0';
    return n;
}

static char *http_request(CURL *c, const char *url, const char *post_body, long *out_code) {
    if (out_code) *out_code = 0;
    if (!c || !url) return NULL;
    HttpBuf b = {0};
    curl_easy_reset(c);
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_USERAGENT, "wlplay/1.0");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, http_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 12L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    if (post_body) {
        curl_easy_setopt(c, CURLOPT_POST, 1L);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, post_body);
    }
    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    if (out_code) *out_code = code;
    if (rc != CURLE_OK || !b.data) {
        free(b.data);
        return NULL;
    }
    return b.data;
}

static void strip_html(const char *src, char *dst, size_t cap) {
    if (!dst || cap == 0) return;
    dst[0] = '\0';
    if (!src) return;
    size_t w = 0;
    bool in_tag = false;
    bool last_sp = false;
    for (const char *p = src; *p && w + 1 < cap; p++) {
        if (*p == '<') { in_tag = true; continue; }
        if (*p == '>') { in_tag = false; continue; }
        if (in_tag) continue;
        char ch = *p;
        if (ch == '&') {
            if (strncmp(p, "&quot;", 6) == 0) { ch = '"'; p += 5; }
            else if (strncmp(p, "&amp;", 5) == 0) { ch = '&'; p += 4; }
            else if (strncmp(p, "&apos;", 6) == 0 || strncmp(p, "&#39;", 5) == 0) { ch = '\''; p += (p[1] == '#' ? 4 : 5); }
            else if (strncmp(p, "&lt;", 4) == 0) { ch = '<'; p += 3; }
            else if (strncmp(p, "&gt;", 4) == 0) { ch = '>'; p += 3; }
            else if (strncmp(p, "&nbsp;", 6) == 0) { ch = ' '; p += 5; }
        }
        if (ch == '\r' || ch == '\n' || ch == '\t') ch = ' ';
        if (ch == ' ') {
            if (last_sp || w == 0) continue;
            last_sp = true;
        } else {
            last_sp = false;
        }
        dst[w++] = ch;
    }
    dst[w] = '\0';
}

static void fmt_brl_cents(int cents, char *out, size_t cap) {
    if (cents <= 0) { safe_copy(out, cap, "Free"); return; }
    snprintf(out, cap, "R$%d,%02d", cents / 100, cents % 100);
}

static void build_cdn_asset_url(const char *fmt, const char *filename, char *out, size_t cap) {
    if (!fmt || !*fmt || !filename || !*filename) { out[0] = '\0'; return; }
    const char *ph = strstr(fmt, "${FILENAME}");
    if (!ph) { out[0] = '\0'; return; }
    size_t pre_len = (size_t)(ph - fmt);
    const char *post = ph + 11;
    snprintf(out, cap, "https://shared.fastly.steamstatic.com/store_item_assets/%.*s%s%s",
             (int)pre_len, fmt, filename, post);
}

/* ---------- Auth Token Persistence (0600) ---------- */

static void load_auth_file(StoreClient *sc) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/auth.json", sc->config_dir);
    yyjson_doc *doc = yyjson_read_file(p, 0, NULL, NULL);
    if (!doc) return;
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (yyjson_is_obj(root)) {
        const char *at = yyjson_get_str(yyjson_obj_get(root, "access_token"));
        const char *rt = yyjson_get_str(yyjson_obj_get(root, "refresh_token"));
        if (at && *at && rt && *rt) {
            safe_copy(sc->access_token, sizeof(sc->access_token), at);
            safe_copy(sc->refresh_token, sizeof(sc->refresh_token), rt);
            sc->signed_in = true;
        }
    }
    yyjson_doc_free(doc);
}

static void save_auth_file(const StoreClient *sc) {
    mkdir_p(sc->config_dir);
    char p[PATH_MAX], tmp[PATH_MAX + 16];
    snprintf(p, sizeof(p), "%s/auth.json", sc->config_dir);
    snprintf(tmp, sizeof(tmp), "%s.tmp", p);

    if (!sc->signed_in) { unlink(p); return; }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_str(doc, root, "steamid64", sc->steamid64);
    yyjson_mut_obj_add_str(doc, root, "access_token", sc->access_token);
    yyjson_mut_obj_add_str(doc, root, "refresh_token", sc->refresh_token);

    size_t jlen = 0;
    char *jstr = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, &jlen);
    yyjson_mut_doc_free(doc);
    if (!jstr) return;

    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t w = write(fd, jstr, jlen);
        fsync(fd);
        close(fd);
        if (w == (ssize_t)jlen) rename(tmp, p);
        else unlink(tmp);
    }
    free(jstr);
}

/* ---------- Steam IStoreBrowseService / IStoreQueryService Item Parser ---------- */

static void parse_browse_item(yyjson_val *it, StoreItem *out, StoreDetail *opt_detail) {
    if (!yyjson_is_obj(it) || !out) return;
    yyjson_val *aid = yyjson_obj_get(it, "appid");
    if (aid && (yyjson_is_uint(aid) || yyjson_is_int(aid))) out->appid = (uint32_t)yyjson_get_uint(aid);
    const char *nm = yyjson_get_str(yyjson_obj_get(it, "name"));
    if (nm && *nm) safe_copy(out->name, sizeof(out->name), nm);

    yyjson_val *bi = yyjson_obj_get(it, "basic_info");
    if (yyjson_is_obj(bi)) {
        const char *sd = yyjson_get_str(yyjson_obj_get(bi, "short_description"));
        if (sd && *sd && opt_detail) strip_html(sd, opt_detail->short_desc, sizeof(opt_detail->short_desc));
        yyjson_val *devs = yyjson_obj_get(bi, "developers");
        if (yyjson_is_arr(devs) && yyjson_arr_size(devs) > 0) {
            const char *dn = yyjson_get_str(yyjson_obj_get(yyjson_arr_get_first(devs), "name"));
            if (dn && *dn) safe_copy(out->developer, sizeof(out->developer), dn);
        }
        yyjson_val *pubs = yyjson_obj_get(bi, "publishers");
        if (yyjson_is_arr(pubs) && yyjson_arr_size(pubs) > 0) {
            const char *pn = yyjson_get_str(yyjson_obj_get(yyjson_arr_get_first(pubs), "name"));
            if (pn && *pn) safe_copy(out->publisher, sizeof(out->publisher), pn);
        }
    }

    /* Tag IDs -> store up to 4 IDs and build concise 2-tag human summary */
    yyjson_val *tids = yyjson_obj_get(it, "tagids");
    if (yyjson_is_arr(tids)) {
        out->tag_count = 0;
        out->tag_summary[0] = '\0';
        size_t idx, max, pos = 0;
        int shown = 0;
        yyjson_val *tv;
        yyjson_arr_foreach(tids, idx, max, tv) {
            uint32_t tid = (uint32_t)yyjson_get_uint(tv);
            if (tid == 0) continue;
            if (out->tag_count < 4) out->tagids[out->tag_count++] = tid;
            if (shown < 2) {
                const char *tn = lookup_tag_name(tid);
                if (tn) {
                    if (shown > 0 && pos + 2 < sizeof(out->tag_summary)) {
                        memcpy(out->tag_summary + pos, ", ", 2);
                        pos += 2;
                    }
                    size_t tl = strlen(tn);
                    if (pos + tl < sizeof(out->tag_summary)) {
                        memcpy(out->tag_summary + pos, tn, tl);
                        pos += tl;
                        out->tag_summary[pos] = '\0';
                        shown++;
                    }
                }
            }
        }
    }

    yyjson_val *isf = yyjson_obj_get(it, "is_free");
    if (isf && yyjson_is_bool(isf) && yyjson_get_bool(isf)) {
        out->is_free = true;
        safe_copy(out->price_str, sizeof(out->price_str), "Free");
    }

    yyjson_val *bp = yyjson_obj_get(it, "best_purchase_option");
    if (yyjson_is_obj(bp)) {
        const char *fp = yyjson_get_str(yyjson_obj_get(bp, "formatted_final_price"));
        const char *op = yyjson_get_str(yyjson_obj_get(bp, "formatted_original_price"));
        if (fp && *fp) safe_copy(out->price_str, sizeof(out->price_str), fp);
        if (op && *op) safe_copy(out->orig_price_str, sizeof(out->orig_price_str), op);
        yyjson_val *dp = yyjson_obj_get(bp, "discount_pct");
        if (dp && yyjson_is_int(dp)) out->discount_pct = yyjson_get_int(dp);
        const char *fc = yyjson_get_str(yyjson_obj_get(bp, "final_price_in_cents"));
        if (fc) out->final_cents = atoi(fc);
        const char *oc = yyjson_get_str(yyjson_obj_get(bp, "original_price_in_cents"));
        if (oc) out->orig_cents = atoi(oc);
        if (!out->price_str[0] && out->final_cents > 0)
            fmt_brl_cents(out->final_cents, out->price_str, sizeof(out->price_str));
    }

    yyjson_val *rel = yyjson_obj_get(it, "release");
    if (yyjson_is_obj(rel)) {
        yyjson_val *cs = yyjson_obj_get(rel, "is_coming_soon");
        const char *cm = yyjson_get_str(yyjson_obj_get(rel, "custom_release_date_message"));
        yyjson_val *ts = yyjson_obj_get(rel, "steam_release_date");
        if (cm && *cm) {
            safe_copy(out->release_str, sizeof(out->release_str), cm);
        } else if (ts && (yyjson_is_int(ts) || yyjson_is_uint(ts)) && yyjson_get_sint(ts) > 0) {
            time_t t = (time_t)yyjson_get_sint(ts);
            struct tm tm;
            localtime_r(&t, &tm);
            strftime(out->release_str, sizeof(out->release_str), "%b %d, %Y", &tm);
        } else if (cs && yyjson_is_bool(cs) && yyjson_get_bool(cs)) {
            safe_copy(out->release_str, sizeof(out->release_str), "Coming Soon");
        }
        if (!out->price_str[0] && cs && yyjson_is_bool(cs) && yyjson_get_bool(cs))
            safe_copy(out->price_str, sizeof(out->price_str), "Coming Soon");
    }

    yyjson_val *plat = yyjson_obj_get(it, "platforms");
    if (yyjson_is_obj(plat)) {
        yyjson_val *w = yyjson_obj_get(plat, "windows");
        yyjson_val *l = yyjson_obj_get(plat, "steamos_linux");
        if (w && yyjson_is_bool(w)) out->win_ok = yyjson_get_bool(w);
        if (l && yyjson_is_bool(l)) out->lin_ok = yyjson_get_bool(l);
    }

    yyjson_val *rev = yyjson_obj_get(it, "reviews");
    if (yyjson_is_obj(rev)) {
        yyjson_val *sf = yyjson_obj_get(rev, "summary_filtered");
        if (yyjson_is_obj(sf)) {
            const char *lbl = yyjson_get_str(yyjson_obj_get(sf, "review_score_label"));
            if (lbl && *lbl) safe_copy(out->review_label, sizeof(out->review_label), lbl);
            yyjson_val *pp = yyjson_obj_get(sf, "percent_positive");
            yyjson_val *rc = yyjson_obj_get(sf, "review_count");
            if (pp && yyjson_is_int(pp)) out->review_pct = yyjson_get_int(pp);
            if (rc && yyjson_is_int(rc)) out->review_count = yyjson_get_int(rc);
        }
    }

    yyjson_val *as = yyjson_obj_get(it, "assets");
    if (yyjson_is_obj(as)) {
        const char *fmt = yyjson_get_str(yyjson_obj_get(as, "asset_url_format"));
        const char *cap = yyjson_get_str(yyjson_obj_get(as, "library_capsule"));
        if (!cap || !*cap) cap = yyjson_get_str(yyjson_obj_get(as, "library_capsule_2x"));
        if (!cap || !*cap) cap = yyjson_get_str(yyjson_obj_get(as, "main_capsule"));
        if (!cap || !*cap) cap = yyjson_get_str(yyjson_obj_get(as, "header"));
        if (fmt && cap && *cap) build_cdn_asset_url(fmt, cap, out->cover_url, sizeof(out->cover_url));

        const char *mc = yyjson_get_str(yyjson_obj_get(as, "main_capsule"));
        const char *hdr = yyjson_get_str(yyjson_obj_get(as, "header"));
        if (fmt && mc && *mc) build_cdn_asset_url(fmt, mc, out->main_url, sizeof(out->main_url));
        else if (fmt && hdr && *hdr) build_cdn_asset_url(fmt, hdr, out->main_url, sizeof(out->main_url));

        if (fmt && hdr && *hdr) build_cdn_asset_url(fmt, hdr, out->header_url, sizeof(out->header_url));
    }

    if (opt_detail) {
        yyjson_val *sc = yyjson_obj_get(it, "screenshots");
        if (yyjson_is_obj(sc)) {
            yyjson_val *all = yyjson_obj_get(sc, "all_ages_screenshots");
            if (yyjson_is_arr(all)) {
                size_t idx, max;
                yyjson_val *sh;
                yyjson_arr_foreach(all, idx, max, sh) {
                    if (opt_detail->shot_count >= 6) break;
                    const char *fn = yyjson_get_str(yyjson_obj_get(sh, "filename"));
                    if (fn && *fn) {
                        char *dst = opt_detail->screenshots[opt_detail->shot_count];
                        size_t dcap = sizeof(opt_detail->screenshots[0]);
                        if (strncmp(fn, "http", 4) == 0) {
                            safe_copy(dst, dcap, fn);
                        } else {
                            snprintf(dst, dcap, "https://shared.fastly.steamstatic.com/store_item_assets/%s", fn);
                        }
                        safe_copy(opt_detail->screenshots_thumb[opt_detail->shot_count],
                                  sizeof(opt_detail->screenshots_thumb[0]), dst);
                        opt_detail->shot_count++;
                    }
                }
            }
        }
    }
}

static void enrich_items_batch(CURL *c, StoreItem *items, size_t count) {
    if (!c || !items || count == 0) return;
    for (size_t off = 0; off < count; off += 32) {
        size_t chunk = (count - off > 32) ? 32 : (count - off);
        yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
        yyjson_mut_val *root = yyjson_mut_obj(mdoc);
        yyjson_mut_doc_set_root(mdoc, root);

        yyjson_mut_val *ids = yyjson_mut_arr(mdoc);
        for (size_t i = 0; i < chunk; i++) {
            yyjson_mut_val *io = yyjson_mut_obj(mdoc);
            yyjson_mut_obj_add_uint(mdoc, io, "appid", items[off + i].appid);
            yyjson_mut_arr_append(ids, io);
        }
        yyjson_mut_obj_add_val(mdoc, root, "ids", ids);

        yyjson_mut_val *ctx = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_str(mdoc, ctx, "language", "english");
        yyjson_mut_obj_add_str(mdoc, ctx, "country_code", "BR");
        yyjson_mut_obj_add_val(mdoc, root, "context", ctx);

        yyjson_mut_val *dr = yyjson_mut_obj(mdoc);
        yyjson_mut_obj_add_bool(mdoc, dr, "include_assets", true);
        yyjson_mut_obj_add_bool(mdoc, dr, "include_release", true);
        yyjson_mut_obj_add_bool(mdoc, dr, "include_platforms", true);
        yyjson_mut_obj_add_bool(mdoc, dr, "include_basic_info", true);
        yyjson_mut_obj_add_bool(mdoc, dr, "include_reviews", true);
        yyjson_mut_obj_add_int(mdoc, dr, "include_tag_count", 4);
        yyjson_mut_obj_add_val(mdoc, root, "data_request", dr);

        char *jstr = yyjson_mut_write(mdoc, 0, NULL);
        yyjson_mut_doc_free(mdoc);
        if (!jstr) continue;

        char *esc = curl_easy_escape(c, jstr, 0);
        free(jstr);
        if (!esc) continue;

        size_t ulen = strlen(esc) + 128;
        char *url = malloc(ulen);
        if (url) {
            snprintf(url, ulen, "https://api.steampowered.com/IStoreBrowseService/GetItems/v1/?input_json=%s", esc);
            long code = 0;
            char *resp = http_request(c, url, NULL, &code);
            free(url);
            if (resp && code == 200) {
                yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
                if (doc) {
                    yyjson_val *sitems = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "response"), "store_items");
                    if (yyjson_is_arr(sitems)) {
                        size_t idx, max;
                        yyjson_val *sv;
                        yyjson_arr_foreach(sitems, idx, max, sv) {
                            uint32_t aid = (uint32_t)yyjson_get_uint(yyjson_obj_get(sv, "appid"));
                            for (size_t i = 0; i < chunk; i++) {
                                if (items[off + i].appid == aid) {
                                    parse_browse_item(sv, &items[off + i], NULL);
                                    break;
                                }
                            }
                        }
                    }
                    yyjson_doc_free(doc);
                }
            }
            free(resp);
        }
        curl_free(esc);
    }
}

/* ---------- Generic IStoreQueryService/Query/v1 Runner ---------- */

static int steam_sort_code(StoreSort s) {
    switch (s) {
    case STORE_SORT_TOP_SELLERS: return 12;
    case STORE_SORT_POPULAR:     return 10;
    case STORE_SORT_TOP_RATED:   return 21;
    case STORE_SORT_TRENDING:    return 11;
    case STORE_SORT_NEWEST:      return 40;
    }
    return 12;
}

typedef struct {
    uint32_t start;
    uint32_t count;
    int sort;
    bool released_only;
    bool coming_soon_only;
    bool only_free;
    bool exclude_free;
    int min_discount_pct;
    int max_price_cents; /* local BRL post-filter if > 0 */
    uint32_t tagids[2];
    int tag_cnt;
} QuerySpec;

static StoreItem *run_store_query(CURL *c, const QuerySpec *qs, size_t *out_cnt, uint32_t *out_total) {
    *out_cnt = 0;
    if (out_total) *out_total = 0;
    if (!c || !qs) return NULL;

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);

    yyjson_mut_val *q = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_uint(mdoc, q, "start", qs->start);
    yyjson_mut_obj_add_uint(mdoc, q, "count", qs->count);
    yyjson_mut_obj_add_int(mdoc, q, "sort", qs->sort);

    yyjson_mut_val *flt = yyjson_mut_obj(mdoc);
    if (qs->coming_soon_only) yyjson_mut_obj_add_bool(mdoc, flt, "coming_soon_only", true);
    else if (qs->released_only) yyjson_mut_obj_add_bool(mdoc, flt, "released_only", true);

    yyjson_mut_val *tf = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, tf, "include_games", true);
    yyjson_mut_obj_add_val(mdoc, flt, "type_filters", tf);

    if (qs->only_free || qs->exclude_free || qs->min_discount_pct > 0) {
        yyjson_mut_val *pf = yyjson_mut_obj(mdoc);
        if (qs->only_free) yyjson_mut_obj_add_bool(mdoc, pf, "only_free_items", true);
        if (qs->exclude_free) yyjson_mut_obj_add_bool(mdoc, pf, "exclude_free_items", true);
        if (qs->min_discount_pct > 0) yyjson_mut_obj_add_int(mdoc, pf, "min_discount_percent", qs->min_discount_pct);
        yyjson_mut_obj_add_val(mdoc, flt, "price_filters", pf);
    }

    if (qs->tag_cnt > 0) {
        yyjson_mut_val *tm = yyjson_mut_arr(mdoc);
        for (int i = 0; i < qs->tag_cnt; i++) {
            if (qs->tagids[i] == 0) continue;
            yyjson_mut_val *obj = yyjson_mut_obj(mdoc);
            yyjson_mut_val *arr = yyjson_mut_arr(mdoc);
            yyjson_mut_arr_add_uint(mdoc, arr, qs->tagids[i]);
            yyjson_mut_obj_add_val(mdoc, obj, "tagids", arr);
            yyjson_mut_arr_append(tm, obj);
        }
        yyjson_mut_obj_add_val(mdoc, flt, "tagids_must_match", tm);
    }

    yyjson_mut_obj_add_val(mdoc, q, "filters", flt);
    yyjson_mut_obj_add_val(mdoc, root, "query", q);

    yyjson_mut_val *ctx = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_str(mdoc, ctx, "language", "english");
    yyjson_mut_obj_add_str(mdoc, ctx, "country_code", "BR");
    yyjson_mut_obj_add_int(mdoc, ctx, "steam_realm", 1);
    yyjson_mut_obj_add_val(mdoc, root, "context", ctx);

    yyjson_mut_val *dr = yyjson_mut_obj(mdoc);
    yyjson_mut_obj_add_bool(mdoc, dr, "include_assets", true);
    yyjson_mut_obj_add_bool(mdoc, dr, "include_release", true);
    yyjson_mut_obj_add_bool(mdoc, dr, "include_platforms", true);
    yyjson_mut_obj_add_bool(mdoc, dr, "include_basic_info", true);
    yyjson_mut_obj_add_bool(mdoc, dr, "include_reviews", true);
    yyjson_mut_obj_add_int(mdoc, dr, "include_tag_count", 4);
    yyjson_mut_obj_add_val(mdoc, root, "data_request", dr);

    char *jstr = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    if (!jstr) return NULL;

    char *esc = curl_easy_escape(c, jstr, 0);
    free(jstr);
    if (!esc) return NULL;

    size_t ulen = strlen(esc) + 128;
    char *url = malloc(ulen);
    StoreItem *items = NULL;
    size_t cnt = 0;

    if (url) {
        snprintf(url, ulen, "https://api.steampowered.com/IStoreQueryService/Query/v1/?input_json=%s", esc);
        long code = 0;
        char *resp = http_request(c, url, NULL, &code);
        free(url);
        if (resp && code == 200) {
            yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
            if (doc) {
                yyjson_val *r = yyjson_obj_get(yyjson_doc_get_root(doc), "response");
                yyjson_val *meta = yyjson_obj_get(r, "metadata");
                if (yyjson_is_obj(meta) && out_total) {
                    yyjson_val *tot = yyjson_obj_get(meta, "total_matching_records");
                    if (tot && (yyjson_is_int(tot) || yyjson_is_uint(tot)))
                        *out_total = (uint32_t)yyjson_get_uint(tot);
                }
                yyjson_val *sitems = yyjson_obj_get(r, "store_items");
                if (yyjson_is_arr(sitems)) {
                    size_t n = yyjson_arr_size(sitems);
                    if (n > 0) {
                        items = calloc(n, sizeof(StoreItem));
                        if (items) {
                            size_t idx, max;
                            yyjson_val *sv;
                            yyjson_arr_foreach(sitems, idx, max, sv) {
                                StoreItem tmp;
                                memset(&tmp, 0, sizeof(tmp));
                                parse_browse_item(sv, &tmp, NULL);
                                if (tmp.appid == 0 || !tmp.name[0]) continue;
                                if (qs->max_price_cents > 0) {
                                    if (tmp.final_cents <= 0 || tmp.final_cents > qs->max_price_cents) continue;
                                }
                                bool dup = false;
                                for (size_t k = 0; k < cnt; k++) {
                                    if (items[k].appid == tmp.appid) { dup = true; break; }
                                }
                                if (dup) continue;
                                items[cnt++] = tmp;
                            }
                        }
                    }
                }
                yyjson_doc_free(doc);
            }
        }
        free(resp);
    }
    curl_free(esc);
    *out_cnt = cnt;
    return items;
}

/* ---------- Fetch Operations ---------- */

static void exec_fetch_discover(StoreClient *sc, CURL *c) {
    /* 1. Featured spotlights: top-selling well-reviewed discounted paid games with wide 616x353 art */
    QuerySpec q_feat = {
        .start = 0, .count = 32, .sort = 12,
        .released_only = true, .exclude_free = true, .min_discount_pct = 15,
    };
    size_t raw_fc = 0;
    StoreItem *raw_f = run_store_query(c, &q_feat, &raw_fc, NULL);
    StoreItem *feat = NULL;
    size_t feat_cnt = 0;
    if (raw_f && raw_fc > 0) {
        feat = calloc(raw_fc, sizeof(StoreItem));
        if (feat) {
            /* Pass 1: highly-rated (>= 75% positive) with wide main_url */
            for (size_t i = 0; i < raw_fc && feat_cnt < 18; i++) {
                if (raw_f[i].main_url[0] && raw_f[i].review_pct >= 75) feat[feat_cnt++] = raw_f[i];
            }
            /* Pass 2: fallback if fewer than 12 */
            for (size_t i = 0; i < raw_fc && feat_cnt < 12; i++) {
                if (!raw_f[i].main_url[0]) continue;
                bool seen = false;
                for (size_t k = 0; k < feat_cnt; k++) if (feat[k].appid == raw_f[i].appid) { seen = true; break; }
                if (!seen) feat[feat_cnt++] = raw_f[i];
            }
        }
    }

    /* 2. Specials shelf (reuse raw_f items with >= 20% off or query fresh) */
    QuerySpec q_sp = {
        .start = 0, .count = 28, .sort = 12,
        .released_only = true, .exclude_free = true, .min_discount_pct = 20,
    };
    size_t sp_cnt = 0;
    StoreItem *sp = NULL;
    if (raw_f && raw_fc >= 18) {
        sp = calloc(raw_fc, sizeof(StoreItem));
        if (sp) {
            for (size_t i = 0; i < raw_fc; i++) {
                if (raw_f[i].discount_pct >= 20 && raw_f[i].cover_url[0]) sp[sp_cnt++] = raw_f[i];
            }
        }
    }
    if (!sp || sp_cnt < 8) {
        free(sp);
        sp = run_store_query(c, &q_sp, &sp_cnt, NULL);
    }
    free(raw_f);

    /* 3. Top Sellers shelf */
    QuerySpec q_ts = {
        .start = 0, .count = 24, .sort = 12, .released_only = true,
    };
    size_t ts_cnt = 0;
    StoreItem *ts = run_store_query(c, &q_ts, &ts_cnt, NULL);

    /* 4. Under R$50 shelf (BRL <= 5000 cents, paid popular games) */
    QuerySpec q_u50 = {
        .start = 0, .count = 54, .sort = 10,
        .released_only = true, .exclude_free = true, .min_discount_pct = 10,
        .max_price_cents = 5000,
    };
    size_t u50_cnt = 0;
    StoreItem *u50 = run_store_query(c, &q_u50, &u50_cnt, NULL);

    /* 5. New & Popular shelf */
    QuerySpec q_new = {
        .start = 0, .count = 24, .sort = 20, .released_only = true,
    };
    size_t new_cnt = 0;
    StoreItem *nw = run_store_query(c, &q_new, &new_cnt, NULL);

    pthread_mutex_lock(&sc->mu);
    free(sc->disc_featured); sc->disc_featured = feat; sc->disc_featured_cnt = feat_cnt;
    free(sc->disc_specials); sc->disc_specials = sp;   sc->disc_specials_cnt = sp_cnt;
    free(sc->disc_tops);     sc->disc_tops     = ts;   sc->disc_tops_cnt     = ts_cnt;
    free(sc->disc_under50);  sc->disc_under50  = u50;  sc->disc_under50_cnt  = u50_cnt;
    free(sc->disc_new);      sc->disc_new      = nw;   sc->disc_new_cnt      = new_cnt;
    sc->discover_loaded = (feat_cnt > 0 || sp_cnt > 0 || ts_cnt > 0);
    sc->discover_loading = false;
    sc->dirty = true;
    pthread_mutex_unlock(&sc->mu);
}

static void build_browse_spec(StoreQuery q, uint32_t start, QuerySpec *out) {
    memset(out, 0, sizeof(*out));
    out->start = start;
    out->count = (q.price == STORE_PRICE_UNDER_50) ? 54 : BROWSE_PAGE_SIZE;
    out->sort = steam_sort_code(q.sort);
    out->released_only = true;

    if (q.tab == STORE_TAB_SPECIALS) {
        out->exclude_free = true;
        out->min_discount_pct = 10;
    } else if (q.tab == STORE_TAB_NEW) {
        if (q.sort == STORE_SORT_TOP_SELLERS) out->sort = 20; /* New & Popular */
    } else if (q.tab == STORE_TAB_UPCOMING) {
        out->released_only = false;
        out->coming_soon_only = true;
    } else if (q.tab == STORE_TAB_FREE) {
        out->only_free = true;
    }

    /* Apply explicit price filter on top */
    switch (q.price) {
    case STORE_PRICE_ANY: break;
    case STORE_PRICE_ON_SALE:
        out->only_free = false;
        out->exclude_free = true;
        if (out->min_discount_pct < 10) out->min_discount_pct = 10;
        break;
    case STORE_PRICE_50_OFF:
        out->only_free = false;
        out->exclude_free = true;
        out->min_discount_pct = 50;
        break;
    case STORE_PRICE_UNDER_50:
        out->only_free = false;
        out->exclude_free = true;
        out->max_price_cents = 5000;
        break;
    case STORE_PRICE_FREE:
        out->only_free = true;
        out->exclude_free = false;
        out->min_discount_pct = 0;
        out->max_price_cents = 0;
        break;
    }

    if (q.tagid > 0) {
        out->tagids[0] = q.tagid;
        out->tag_cnt = 1;
    }
}

static void exec_fetch_browse(StoreClient *sc, CURL *c, StoreQuery q, uint32_t start, uint32_t gen) {
    QuerySpec qs;
    build_browse_spec(q, start, &qs);

    size_t got = 0;
    uint32_t total = 0;
    StoreItem *page = run_store_query(c, &qs, &got, &total);

    pthread_mutex_lock(&sc->mu);
    if (gen != sc->browse_gen) {
        pthread_mutex_unlock(&sc->mu);
        free(page);
        return;
    }

    if (start == 0) {
        free(sc->browse_items);
        sc->browse_items = page;
        sc->browse_cnt = got;
        sc->browse_cap = got;
        sc->browse_total = total;
        sc->browse_next_start = qs.count;
        sc->browse_loaded = true;
        sc->browse_loading = false;
        sc->browse_loading_more = false;
        sc->browse_has_more = (got > 0 && sc->browse_next_start < total && sc->browse_cnt < BROWSE_MAX_ITEMS);
    } else {
        if (page && got > 0) {
            size_t need = sc->browse_cnt + got;
            if (need > BROWSE_MAX_ITEMS) need = BROWSE_MAX_ITEMS;
            if (need > sc->browse_cap) {
                size_t ncap = sc->browse_cap ? sc->browse_cap * 2 : 64;
                while (ncap < need) ncap *= 2;
                StoreItem *na = realloc(sc->browse_items, ncap * sizeof(StoreItem));
                if (na) { sc->browse_items = na; sc->browse_cap = ncap; }
            }
            if (sc->browse_items) {
                for (size_t i = 0; i < got && sc->browse_cnt < sc->browse_cap && sc->browse_cnt < BROWSE_MAX_ITEMS; i++) {
                    bool dup = false;
                    for (size_t k = 0; k < sc->browse_cnt; k++) {
                        if (sc->browse_items[k].appid == page[i].appid) { dup = true; break; }
                    }
                    if (!dup) sc->browse_items[sc->browse_cnt++] = page[i];
                }
            }
        }
        free(page);
        sc->browse_next_start = start + qs.count;
        if (total > 0) sc->browse_total = total;
        sc->browse_loading_more = false;
        sc->browse_has_more = (got > 0 && sc->browse_next_start < sc->browse_total && sc->browse_cnt < BROWSE_MAX_ITEMS);
    }
    sc->dirty = true;
    pthread_mutex_unlock(&sc->mu);
}

static void exec_fetch_search(StoreClient *sc, CURL *c, const char *query) {
    char *esc = curl_easy_escape(c, query, 0);
    if (!esc) return;
    char url[512];
    snprintf(url, sizeof(url), "https://store.steampowered.com/api/storesearch/?term=%s&l=english&cc=BR", esc);
    curl_free(esc);

    long code = 0;
    char *resp = http_request(c, url, NULL, &code);
    StoreItem *items = NULL;
    size_t cnt = 0;
    if (resp && code == 200) {
        yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
        if (doc) {
            yyjson_val *arr = yyjson_obj_get(yyjson_doc_get_root(doc), "items");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                if (n > 36) n = 36;
                items = calloc(n ? n : 1, sizeof(StoreItem));
                if (items) {
                    size_t idx, max;
                    yyjson_val *it;
                    yyjson_arr_foreach(arr, idx, max, it) {
                        if (cnt >= n || !yyjson_is_obj(it)) break;
                        uint32_t aid = (uint32_t)yyjson_get_uint(yyjson_obj_get(it, "id"));
                        if (aid == 0) continue;
                        StoreItem *s = &items[cnt++];
                        s->appid = aid;
                        safe_copy(s->name, sizeof(s->name), yyjson_get_str(yyjson_obj_get(it, "name")));
                        const char *ti = yyjson_get_str(yyjson_obj_get(it, "tiny_image"));
                        if (ti) safe_copy(s->cover_url, sizeof(s->cover_url), ti);
                        yyjson_val *pr = yyjson_obj_get(it, "price");
                        if (yyjson_is_obj(pr)) {
                            s->orig_cents = (int)yyjson_get_int(yyjson_obj_get(pr, "initial"));
                            s->final_cents = (int)yyjson_get_int(yyjson_obj_get(pr, "final"));
                            if (s->final_cents > 0) fmt_brl_cents(s->final_cents, s->price_str, sizeof(s->price_str));
                            if (s->orig_cents > s->final_cents && s->orig_cents > 0) {
                                s->discount_pct = (int)((s->orig_cents - s->final_cents) * 100 / s->orig_cents);
                                fmt_brl_cents(s->orig_cents, s->orig_price_str, sizeof(s->orig_price_str));
                            }
                        }
                    }
                    enrich_items_batch(c, items, cnt);
                }
            }
            yyjson_doc_free(doc);
        }
    }
    free(resp);

    pthread_mutex_lock(&sc->mu);
    free(sc->search_items);
    sc->search_items = items;
    sc->search_cnt = cnt;
    safe_copy(sc->search_query, sizeof(sc->search_query), query);
    sc->search_loading = false;
    sc->dirty = true;
    pthread_mutex_unlock(&sc->mu);
}

static void exec_fetch_wishlist(StoreClient *sc, CURL *c) {
    if (!sc->steamid64[0]) {
        pthread_mutex_lock(&sc->mu);
        sc->wishlist_loading = false;
        sc->wishlist_loaded = true;
        sc->dirty = true;
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    char url[256];
    snprintf(url, sizeof(url), "https://api.steampowered.com/IWishlistService/GetWishlist/v1/?steamid=%s", sc->steamid64);
    long code = 0;
    char *resp = http_request(c, url, NULL, &code);
    StoreItem *items = NULL;
    size_t cnt = 0;
    int sales = 0;

    if (resp && code == 200) {
        yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
        if (doc) {
            yyjson_val *arr = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "response"), "items");
            if (yyjson_is_arr(arr)) {
                size_t n = yyjson_arr_size(arr);
                if (n > 128) n = 128;
                items = calloc(n ? n : 1, sizeof(StoreItem));
                if (items) {
                    size_t idx, max;
                    yyjson_val *it;
                    yyjson_arr_foreach(arr, idx, max, it) {
                        if (cnt >= n || !yyjson_is_obj(it)) break;
                        uint32_t aid = (uint32_t)yyjson_get_uint(yyjson_obj_get(it, "appid"));
                        if (aid == 0) continue;
                        items[cnt].appid = aid;
                        items[cnt].date_added = yyjson_get_sint(yyjson_obj_get(it, "date_added"));
                        cnt++;
                    }
                    enrich_items_batch(c, items, cnt);
                    size_t w = 0;
                    for (size_t i = 0; i < cnt; i++) {
                        if (!items[i].name[0]) continue;
                        if (items[i].discount_pct > 0) sales++;
                        if (w != i) items[w] = items[i];
                        w++;
                    }
                    cnt = w;
                }
            }
            yyjson_doc_free(doc);
        }
    }
    free(resp);

    pthread_mutex_lock(&sc->mu);
    free(sc->wishlist);
    sc->wishlist = items;
    sc->wishlist_cnt = cnt;
    sc->wishlist_sale_cnt = sales;
    sc->wishlist_loaded = true;
    sc->wishlist_loading = false;
    sc->dirty = true;
    pthread_mutex_unlock(&sc->mu);
}

static void exec_fetch_detail(StoreClient *sc, CURL *c, uint32_t appid) {
    StoreDetail det;
    memset(&det, 0, sizeof(det));
    det.base.appid = appid;

    /* 1. IStoreBrowseService with screenshots + tags + full metadata */
    char inp[512];
    snprintf(inp, sizeof(inp),
             "{\"ids\":[{\"appid\":%u}],\"context\":{\"language\":\"english\",\"country_code\":\"BR\"},"
             "\"data_request\":{\"include_assets\":true,\"include_release\":true,\"include_platforms\":true,"
             "\"include_basic_info\":true,\"include_reviews\":true,\"include_screenshots\":true,\"include_tag_count\":4}}",
             appid);
    char *esc = curl_easy_escape(c, inp, 0);
    if (esc) {
        size_t ulen = strlen(esc) + 128;
        char *url = malloc(ulen);
        if (url) {
            snprintf(url, ulen, "https://api.steampowered.com/IStoreBrowseService/GetItems/v1/?input_json=%s", esc);
            long code = 0;
            char *resp = http_request(c, url, NULL, &code);
            free(url);
            if (resp && code == 200) {
                yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
                if (doc) {
                    yyjson_val *arr = yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "response"), "store_items");
                    if (yyjson_is_arr(arr) && yyjson_arr_size(arr) > 0)
                        parse_browse_item(yyjson_arr_get_first(arr), &det.base, &det);
                    yyjson_doc_free(doc);
                }
            }
            free(resp);
        }
        curl_free(esc);
    }

    /* 2. appdetails for clickable genres, guaranteed short_description & 600x338 thumbs */
    char aurl[192];
    snprintf(aurl, sizeof(aurl), "https://store.steampowered.com/api/appdetails?appids=%u&cc=BR&l=english", appid);
    long acode = 0;
    char *aresp = http_request(c, aurl, NULL, &acode);
    if (aresp && acode == 200) {
        yyjson_doc *doc = yyjson_read(aresp, strlen(aresp), 0);
        if (doc) {
            char kbuf[24];
            snprintf(kbuf, sizeof(kbuf), "%u", appid);
            yyjson_val *entry = yyjson_obj_get(yyjson_doc_get_root(doc), kbuf);
            yyjson_val *data = yyjson_is_obj(entry) ? yyjson_obj_get(entry, "data") : NULL;
            if (yyjson_is_obj(data)) {
                if (!det.short_desc[0]) {
                    const char *sd = yyjson_get_str(yyjson_obj_get(data, "short_description"));
                    if (sd) strip_html(sd, det.short_desc, sizeof(det.short_desc));
                }
                yyjson_val *gs = yyjson_obj_get(data, "genres");
                if (yyjson_is_arr(gs)) {
                    size_t idx, max, pos = 0;
                    yyjson_val *gv;
                    yyjson_arr_foreach(gs, idx, max, gv) {
                        const char *d = yyjson_get_str(yyjson_obj_get(gv, "description"));
                        if (!d || !*d) continue;
                        if (det.genre_count < 6) {
                            safe_copy(det.genre_names[det.genre_count], sizeof(det.genre_names[0]), d);
                            det.genre_tagids[det.genre_count] = store_tagid_for_genre_name(d);
                            det.genre_count++;
                        }
                        if (pos > 0 && pos + 4 < sizeof(det.genres)) {
                            memcpy(det.genres + pos, " · ", 4);
                            pos += 4;
                        }
                        size_t dl = strlen(d);
                        if (pos + dl >= sizeof(det.genres)) break;
                        memcpy(det.genres + pos, d, dl);
                        pos += dl;
                        det.genres[pos] = '\0';
                    }
                }
                yyjson_val *ss = yyjson_obj_get(data, "screenshots");
                if (yyjson_is_arr(ss) && yyjson_arr_size(ss) > 0) {
                    det.shot_count = 0;
                    size_t idx, max;
                    yyjson_val *sv;
                    yyjson_arr_foreach(ss, idx, max, sv) {
                        if (det.shot_count >= 6) break;
                        const char *pt = yyjson_get_str(yyjson_obj_get(sv, "path_thumbnail"));
                        const char *pf = yyjson_get_str(yyjson_obj_get(sv, "path_full"));
                        if (pf && *pf) {
                            safe_copy(det.screenshots[det.shot_count], sizeof(det.screenshots[0]), pf);
                            safe_copy(det.screenshots_thumb[det.shot_count], sizeof(det.screenshots_thumb[0]),
                                      (pt && *pt) ? pt : pf);
                            det.shot_count++;
                        }
                    }
                }
            }
            yyjson_doc_free(doc);
        }
    }
    free(aresp);

    /* Add top specific tag (e.g. Metroidvania / Soulslike) to clickable genre chips if not already present */
    for (int i = 0; i < det.base.tag_count && det.genre_count < 6; i++) {
        uint32_t tid = det.base.tagids[i];
        const char *tn = lookup_tag_name(tid);
        if (!tn) continue;
        bool exists = false;
        for (int k = 0; k < det.genre_count; k++) {
            if (det.genre_tagids[k] == tid || strcasecmp(det.genre_names[k], tn) == 0) { exists = true; break; }
        }
        if (!exists) {
            safe_copy(det.genre_names[det.genre_count], sizeof(det.genre_names[0]), tn);
            det.genre_tagids[det.genre_count] = tid;
            det.genre_count++;
        }
    }

    /* 3. ProtonDB tier summary */
    char purl[160];
    snprintf(purl, sizeof(purl), "https://www.protondb.com/api/v1/reports/summaries/%u.json", appid);
    long pcode = 0;
    char *presp = http_request(c, purl, NULL, &pcode);
    if (presp && pcode == 200) {
        yyjson_doc *doc = yyjson_read(presp, strlen(presp), 0);
        if (doc) {
            yyjson_val *r = yyjson_doc_get_root(doc);
            const char *tier = yyjson_get_str(yyjson_obj_get(r, "tier"));
            if (tier && *tier) safe_copy(det.protondb_tier, sizeof(det.protondb_tier), tier);
            yyjson_val *tot = yyjson_obj_get(r, "total");
            if (tot && yyjson_is_int(tot)) det.protondb_total = yyjson_get_int(tot);
            yyjson_doc_free(doc);
        }
    }
    free(presp);

    /* 4. More Like This (top 12 similar games by first 2 tags) */
    if (det.base.tag_count > 0) {
        QuerySpec q_sim = {
            .start = 0, .count = 16, .sort = 10, .released_only = true,
            .tag_cnt = det.base.tag_count >= 2 ? 2 : 1,
        };
        q_sim.tagids[0] = det.base.tagids[0];
        if (q_sim.tag_cnt > 1) q_sim.tagids[1] = det.base.tagids[1];
        size_t scnt = 0;
        StoreItem *sim = run_store_query(c, &q_sim, &scnt, NULL);
        if ((!sim || scnt < 5) && q_sim.tag_cnt > 1) {
            free(sim);
            q_sim.tag_cnt = 1;
            sim = run_store_query(c, &q_sim, &scnt, NULL);
        }
        if (sim) {
            for (size_t i = 0; i < scnt && det.similar_count < 12; i++) {
                if (sim[i].appid == appid || !sim[i].cover_url[0]) continue;
                if (!sim[i].price_str[0] && !sim[i].is_free) continue;
                det.similar[det.similar_count++] = sim[i];
            }
            free(sim);
        }
    }

    det.loaded = true;

    pthread_mutex_lock(&sc->mu);
    if (sc->detail_req_appid == appid) {
        sc->detail = det;
        sc->detail_loading = false;
        sc->dirty = true;
    }
    pthread_mutex_unlock(&sc->mu);
}

/* ---------- Steam Guard QR Auth & Native Wishlist Mutations ---------- */

static bool refresh_access_token(StoreClient *sc, CURL *c) {
    pthread_mutex_lock(&sc->mu);
    char rtok[2048], sid[32];
    safe_copy(rtok, sizeof(rtok), sc->refresh_token);
    safe_copy(sid, sizeof(sid), sc->steamid64);
    pthread_mutex_unlock(&sc->mu);
    if (!rtok[0] || !sid[0]) return false;

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_str(mdoc, root, "refresh_token", rtok);
    yyjson_mut_obj_add_str(mdoc, root, "steamid", sid);
    char *jstr = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    if (!jstr) return false;

    char *esc = curl_easy_escape(c, jstr, 0);
    free(jstr);
    if (!esc) return false;

    size_t blen = strlen(esc) + 32;
    char *body = malloc(blen);
    bool ok = false;
    if (body) {
        snprintf(body, blen, "input_json=%s", esc);
        long code = 0;
        char *resp = http_request(c, "https://api.steampowered.com/IAuthenticationService/GenerateAccessTokenForApp/v1/", body, &code);
        free(body);
        if (resp && code == 200) {
            yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
            if (doc) {
                const char *at = yyjson_get_str(yyjson_obj_get(yyjson_obj_get(yyjson_doc_get_root(doc), "response"), "access_token"));
                if (at && *at) {
                    pthread_mutex_lock(&sc->mu);
                    safe_copy(sc->access_token, sizeof(sc->access_token), at);
                    save_auth_file(sc);
                    pthread_mutex_unlock(&sc->mu);
                    ok = true;
                }
                yyjson_doc_free(doc);
            }
        }
        free(resp);
    }
    curl_free(esc);
    return ok;
}

static void exec_qr_begin(StoreClient *sc, CURL *c) {
    const char *post = "input_json=%7B%22device_friendly_name%22%3A%22wlplay%22%2C%22platform_type%22%3A2%7D";
    long code = 0;
    char *resp = http_request(c, "https://api.steampowered.com/IAuthenticationService/BeginAuthSessionViaQR/v1/", post, &code);

    pthread_mutex_lock(&sc->mu);
    if (resp && code == 200) {
        yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
        if (doc) {
            yyjson_val *r = yyjson_obj_get(yyjson_doc_get_root(doc), "response");
            const char *cid = yyjson_get_str(yyjson_obj_get(r, "client_id"));
            const char *url = yyjson_get_str(yyjson_obj_get(r, "challenge_url"));
            const char *rid = yyjson_get_str(yyjson_obj_get(r, "request_id"));
            if (cid && url && rid) {
                safe_copy(sc->qr_client_id, sizeof(sc->qr_client_id), cid);
                safe_copy(sc->qr_url, sizeof(sc->qr_url), url);
                safe_copy(sc->qr_request_id, sizeof(sc->qr_request_id), rid);
                safe_copy(sc->qr_status, sizeof(sc->qr_status), "Scan with the Steam Mobile app");
                sc->qr_active = true;
                sc->qr_just_ok = false;
            } else {
                safe_copy(sc->qr_status, sizeof(sc->qr_status), "Failed to initialize QR session");
            }
            yyjson_doc_free(doc);
        }
    } else {
        safe_copy(sc->qr_status, sizeof(sc->qr_status), "Could not reach Steam authentication servers");
    }
    sc->dirty = true;
    pthread_mutex_unlock(&sc->mu);
    free(resp);
}

static void exec_qr_poll(StoreClient *sc, CURL *c) {
    pthread_mutex_lock(&sc->mu);
    if (!sc->qr_active || !sc->qr_client_id[0] || !sc->qr_request_id[0]) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    char cid[64], rid[128];
    safe_copy(cid, sizeof(cid), sc->qr_client_id);
    safe_copy(rid, sizeof(rid), sc->qr_request_id);
    pthread_mutex_unlock(&sc->mu);

    yyjson_mut_doc *mdoc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(mdoc);
    yyjson_mut_doc_set_root(mdoc, root);
    yyjson_mut_obj_add_str(mdoc, root, "client_id", cid);
    yyjson_mut_obj_add_str(mdoc, root, "request_id", rid);
    char *jstr = yyjson_mut_write(mdoc, 0, NULL);
    yyjson_mut_doc_free(mdoc);
    if (!jstr) return;

    char *esc = curl_easy_escape(c, jstr, 0);
    free(jstr);
    if (!esc) return;

    size_t blen = strlen(esc) + 32;
    char *body = malloc(blen);
    if (body) {
        snprintf(body, blen, "input_json=%s", esc);
        long code = 0;
        char *resp = http_request(c, "https://api.steampowered.com/IAuthenticationService/PollAuthSessionStatus/v1/", body, &code);
        free(body);
        if (resp && code == 200) {
            yyjson_doc *doc = yyjson_read(resp, strlen(resp), 0);
            if (doc) {
                yyjson_val *r = yyjson_obj_get(yyjson_doc_get_root(doc), "response");
                const char *at = yyjson_get_str(yyjson_obj_get(r, "access_token"));
                const char *rt = yyjson_get_str(yyjson_obj_get(r, "refresh_token"));
                const char *ncu = yyjson_get_str(yyjson_obj_get(r, "new_challenge_url"));
                const char *ncid = yyjson_get_str(yyjson_obj_get(r, "new_client_id"));
                yyjson_val *hri = yyjson_obj_get(r, "had_remote_interaction");

                pthread_mutex_lock(&sc->mu);
                if (at && *at && rt && *rt) {
                    safe_copy(sc->access_token, sizeof(sc->access_token), at);
                    safe_copy(sc->refresh_token, sizeof(sc->refresh_token), rt);
                    sc->signed_in = true;
                    sc->qr_active = false;
                    sc->qr_just_ok = true;
                    safe_copy(sc->qr_status, sizeof(sc->qr_status), "Signed in to Steam");
                    safe_copy(sc->pending_toast, sizeof(sc->pending_toast), "Signed in to Steam (Wishlist sync enabled)");
                    save_auth_file(sc);
                    sc->dirty = true;
                } else {
                    if (ncu && *ncu) safe_copy(sc->qr_url, sizeof(sc->qr_url), ncu);
                    if (ncid && *ncid) safe_copy(sc->qr_client_id, sizeof(sc->qr_client_id), ncid);
                    if (hri && yyjson_is_bool(hri) && yyjson_get_bool(hri)) {
                        safe_copy(sc->qr_status, sizeof(sc->qr_status), "Confirm sign-in on your phone...");
                        sc->dirty = true;
                    }
                }
                pthread_mutex_unlock(&sc->mu);
                yyjson_doc_free(doc);
            }
        }
        free(resp);
    }
    curl_free(esc);
}

static void exec_wishlist_toggle(StoreClient *sc, CURL *c, uint32_t appid, bool add) {
    for (int attempt = 0; attempt < 2; attempt++) {
        pthread_mutex_lock(&sc->mu);
        char tok[2048];
        safe_copy(tok, sizeof(tok), sc->access_token);
        bool si = sc->signed_in;
        pthread_mutex_unlock(&sc->mu);

        if (!si || !tok[0]) {
            pthread_mutex_lock(&sc->mu);
            safe_copy(sc->pending_toast, sizeof(sc->pending_toast), "Sign in with Steam QR to edit Wishlist");
            sc->dirty = true;
            pthread_mutex_unlock(&sc->mu);
            return;
        }

        char *esc_tok = curl_easy_escape(c, tok, 0);
        if (!esc_tok) return;
        size_t ulen = strlen(esc_tok) + 128;
        char *url = malloc(ulen);
        if (!url) { curl_free(esc_tok); return; }
        snprintf(url, ulen, "https://api.steampowered.com/IWishlistService/%s/v1/?access_token=%s",
                 add ? "AddToWishlist" : "RemoveFromWishlist", esc_tok);
        curl_free(esc_tok);

        char post[96];
        snprintf(post, sizeof(post), "input_json=%%7B%%22appid%%22%%3A%u%%7D", appid);
        long code = 0;
        char *resp = http_request(c, url, post, &code);
        free(url);
        free(resp);

        if (code == 401 && attempt == 0 && refresh_access_token(sc, c)) continue;

        if (code == 200) {
            exec_fetch_wishlist(sc, c);
            pthread_mutex_lock(&sc->mu);
            safe_copy(sc->pending_toast, sizeof(sc->pending_toast),
                      add ? "Added to Steam Wishlist" : "Removed from Steam Wishlist");
            sc->dirty = true;
            pthread_mutex_unlock(&sc->mu);
        } else {
            pthread_mutex_lock(&sc->mu);
            if (code == 401) {
                sc->signed_in = false;
                save_auth_file(sc);
                safe_copy(sc->pending_toast, sizeof(sc->pending_toast), "Steam session expired — please sign in again");
            } else {
                snprintf(sc->pending_toast, sizeof(sc->pending_toast),
                         "Wishlist update failed (HTTP %ld)", code);
            }
            sc->dirty = true;
            pthread_mutex_unlock(&sc->mu);
        }
        return;
    }
}

/* ---------- Worker Thread ---------- */

static void notify_ui(StoreClient *sc) {
    uint64_t one = 1;
    ssize_t _w = write(sc->efd, &one, sizeof(one));
    (void)_w;
}

static void *store_worker_main(void *arg) {
    StoreClient *sc = arg;
    CURL *c = NULL; /* Lazily created on first request! */

    for (;;) {
        pthread_mutex_lock(&sc->mu);
        while (!sc->req_head && !sc->stop) pthread_cond_wait(&sc->cv, &sc->mu);
        if (sc->stop) {
            pthread_mutex_unlock(&sc->mu);
            break;
        }
        StoreJob *job = sc->req_head;
        sc->req_head = job->next;
        if (!sc->req_head) sc->req_tail = NULL;
        pthread_mutex_unlock(&sc->mu);

        if (!c) c = curl_easy_init();
        if (c) {
            switch (job->kind) {
            case JOB_DISCOVER:        exec_fetch_discover(sc, c); break;
            case JOB_BROWSE:          exec_fetch_browse(sc, c, job->bq, job->start, job->gen); break;
            case JOB_SEARCH:          exec_fetch_search(sc, c, job->query); break;
            case JOB_WISHLIST:        exec_fetch_wishlist(sc, c); break;
            case JOB_DETAIL:          exec_fetch_detail(sc, c, job->appid); break;
            case JOB_WISHLIST_TOGGLE: exec_wishlist_toggle(sc, c, job->appid, job->flag); break;
            case JOB_QR_BEGIN:        exec_qr_begin(sc, c); break;
            case JOB_QR_POLL:         exec_qr_poll(sc, c); break;
            }
        }
        free(job);
        notify_ui(sc);
    }

    if (c) curl_easy_cleanup(c);
    return NULL;
}

static void enqueue_job(StoreClient *sc, StoreJob *j) {
    pthread_mutex_lock(&sc->mu);
    if (!sc->thr_started) {
        if (pthread_create(&sc->thr, NULL, store_worker_main, sc) == 0) sc->thr_started = true;
    }
    if (sc->req_tail) sc->req_tail->next = j;
    else sc->req_head = j;
    sc->req_tail = j;
    pthread_cond_signal(&sc->cv);
    pthread_mutex_unlock(&sc->mu);
}

/* ---------- Public API ---------- */

StoreClient *store_create(const char *config_dir, const char *steamid64) {
    StoreClient *sc = calloc(1, sizeof(*sc));
    if (!sc) return NULL;
    safe_copy(sc->config_dir, sizeof(sc->config_dir), config_dir);
    safe_copy(sc->steamid64, sizeof(sc->steamid64), steamid64);
    sc->efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    pthread_mutex_init(&sc->mu, NULL);
    pthread_cond_init(&sc->cv, NULL);
    load_auth_file(sc);
    return sc;
}

void store_destroy(StoreClient *sc) {
    if (!sc) return;
    if (sc->thr_started) {
        pthread_mutex_lock(&sc->mu);
        sc->stop = true;
        pthread_cond_signal(&sc->cv);
        pthread_mutex_unlock(&sc->mu);
        pthread_join(sc->thr, NULL);
    }
    while (sc->req_head) {
        StoreJob *n = sc->req_head->next;
        free(sc->req_head);
        sc->req_head = n;
    }
    free(sc->disc_featured);
    free(sc->disc_specials);
    free(sc->disc_tops);
    free(sc->disc_under50);
    free(sc->disc_new);
    free(sc->browse_items);
    free(sc->search_items);
    free(sc->wishlist);
    if (sc->efd >= 0) close(sc->efd);
    pthread_cond_destroy(&sc->cv);
    pthread_mutex_destroy(&sc->mu);
    free(sc);
}

int store_get_fd(const StoreClient *sc) { return sc ? sc->efd : -1; }

bool store_pump(StoreClient *sc, char *toast_out, size_t toast_cap) {
    if (!sc) return false;
    uint64_t val = 0;
    ssize_t _r = read(sc->efd, &val, sizeof(val));
    (void)_r;

    pthread_mutex_lock(&sc->mu);
    bool d = sc->dirty;
    sc->dirty = false;
    if (toast_out && toast_cap > 0) {
        toast_out[0] = '\0';
        if (sc->pending_toast[0]) {
            safe_copy(toast_out, toast_cap, sc->pending_toast);
            sc->pending_toast[0] = '\0';
        }
    }
    pthread_mutex_unlock(&sc->mu);
    return d;
}

void store_req_discover(StoreClient *sc, bool force) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    if ((sc->discover_loaded && !force) || sc->discover_loading) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    sc->discover_loading = true;
    pthread_mutex_unlock(&sc->mu);
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_DISCOVER; enqueue_job(sc, j); }
}

static bool query_eq(StoreQuery a, StoreQuery b) {
    return a.tab == b.tab && a.tagid == b.tagid && a.sort == b.sort && a.price == b.price;
}

void store_req_browse(StoreClient *sc, StoreQuery q, bool force) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    if (!force && sc->browse_loaded && query_eq(sc->browse_q, q)) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    sc->browse_q = q;
    sc->browse_gen++;
    uint32_t gen = sc->browse_gen;
    sc->browse_loading = true;
    sc->browse_loading_more = false;
    sc->browse_has_more = false;
    sc->browse_next_start = 0;
    pthread_mutex_unlock(&sc->mu);

    StoreJob *j = calloc(1, sizeof(*j));
    if (j) {
        j->kind = JOB_BROWSE;
        j->bq = q;
        j->start = 0;
        j->gen = gen;
        enqueue_job(sc, j);
    }
}

void store_req_browse_more(StoreClient *sc) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    if (sc->browse_loading || sc->browse_loading_more || !sc->browse_has_more || !sc->browse_loaded) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    sc->browse_loading_more = true;
    StoreQuery q = sc->browse_q;
    uint32_t st = sc->browse_next_start;
    uint32_t gen = sc->browse_gen;
    pthread_mutex_unlock(&sc->mu);

    StoreJob *j = calloc(1, sizeof(*j));
    if (j) {
        j->kind = JOB_BROWSE;
        j->bq = q;
        j->start = st;
        j->gen = gen;
        enqueue_job(sc, j);
    }
}

void store_req_search(StoreClient *sc, const char *query) {
    if (!sc || !query || !*query) return;
    pthread_mutex_lock(&sc->mu);
    sc->search_loading = true;
    safe_copy(sc->search_query, sizeof(sc->search_query), query);
    pthread_mutex_unlock(&sc->mu);
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) {
        j->kind = JOB_SEARCH;
        safe_copy(j->query, sizeof(j->query), query);
        enqueue_job(sc, j);
    }
}

void store_req_wishlist(StoreClient *sc, bool force) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    if ((sc->wishlist_loaded && !force) || sc->wishlist_loading) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    sc->wishlist_loading = true;
    pthread_mutex_unlock(&sc->mu);
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_WISHLIST; enqueue_job(sc, j); }
}

void store_req_detail(StoreClient *sc, uint32_t appid) {
    if (!sc || appid == 0) return;
    pthread_mutex_lock(&sc->mu);
    if (sc->detail.loaded && sc->detail.base.appid == appid) {
        pthread_mutex_unlock(&sc->mu);
        return;
    }
    sc->detail_req_appid = appid;
    sc->detail_loading = true;
    memset(&sc->detail, 0, sizeof(sc->detail));
    sc->detail.base.appid = appid;
    pthread_mutex_unlock(&sc->mu);

    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_DETAIL; j->appid = appid; enqueue_job(sc, j); }
}

void store_req_wishlist_toggle(StoreClient *sc, uint32_t appid, bool add) {
    if (!sc || appid == 0) return;
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_WISHLIST_TOGGLE; j->appid = appid; j->flag = add; enqueue_job(sc, j); }
}

void store_qr_begin(StoreClient *sc) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    sc->qr_active = true;
    sc->qr_just_ok = false;
    sc->qr_url[0] = '\0';
    safe_copy(sc->qr_status, sizeof(sc->qr_status), "Connecting to Steam...");
    pthread_mutex_unlock(&sc->mu);
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_QR_BEGIN; enqueue_job(sc, j); }
}

void store_qr_poll(StoreClient *sc) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    bool act = sc->qr_active && sc->qr_url[0] != '\0';
    pthread_mutex_unlock(&sc->mu);
    if (!act) return;
    StoreJob *j = calloc(1, sizeof(*j));
    if (j) { j->kind = JOB_QR_POLL; enqueue_job(sc, j); }
}

void store_qr_cancel(StoreClient *sc) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    sc->qr_active = false;
    sc->qr_url[0] = '\0';
    sc->pending_wl_appid = 0;
    pthread_mutex_unlock(&sc->mu);
}

void store_sign_out(StoreClient *sc) {
    if (!sc) return;
    pthread_mutex_lock(&sc->mu);
    sc->signed_in = false;
    sc->access_token[0] = '\0';
    sc->refresh_token[0] = '\0';
    save_auth_file(sc);
    pthread_mutex_unlock(&sc->mu);
}

/* ---------- Accessors ---------- */

const StoreItem *store_get_discover_shelf(const StoreClient *sc, DiscoverShelf shelf, size_t *out_count) {
    if (out_count) *out_count = 0;
    if (!sc) return NULL;
    switch (shelf) {
    case DISCOVER_FEATURED:    if (out_count) *out_count = sc->disc_featured_cnt; return sc->disc_featured;
    case DISCOVER_SPECIALS:    if (out_count) *out_count = sc->disc_specials_cnt; return sc->disc_specials;
    case DISCOVER_TOP_SELLERS: if (out_count) *out_count = sc->disc_tops_cnt;     return sc->disc_tops;
    case DISCOVER_UNDER_50:    if (out_count) *out_count = sc->disc_under50_cnt;  return sc->disc_under50;
    case DISCOVER_NEW:         if (out_count) *out_count = sc->disc_new_cnt;      return sc->disc_new;
    }
    return NULL;
}

bool store_is_discover_loaded(const StoreClient *sc) { return sc && sc->discover_loaded; }
bool store_is_discover_loading(const StoreClient *sc) { return sc && sc->discover_loading; }

const StoreItem *store_get_browse_items(const StoreClient *sc, size_t *out_count) {
    if (out_count) *out_count = sc ? sc->browse_cnt : 0;
    return sc ? sc->browse_items : NULL;
}
uint32_t store_get_browse_total(const StoreClient *sc) { return sc ? sc->browse_total : 0; }
bool store_is_browse_loading(const StoreClient *sc) { return sc && sc->browse_loading; }
bool store_is_browse_loading_more(const StoreClient *sc) { return sc && sc->browse_loading_more; }
bool store_browse_has_more(const StoreClient *sc) { return sc && sc->browse_has_more; }

const StoreItem *store_get_search_items(const StoreClient *sc, size_t *out_count) {
    if (out_count) *out_count = sc ? sc->search_cnt : 0;
    return sc ? sc->search_items : NULL;
}
bool store_is_search_loading(const StoreClient *sc) { return sc && sc->search_loading; }
const char *store_get_search_query(const StoreClient *sc) { return sc ? sc->search_query : ""; }

const StoreItem *store_get_wishlist(const StoreClient *sc, size_t *out_count) {
    if (out_count) *out_count = sc ? sc->wishlist_cnt : 0;
    return sc ? sc->wishlist : NULL;
}
bool store_is_wishlist_loaded(const StoreClient *sc) { return sc && sc->wishlist_loaded; }
bool store_is_wishlist_loading(const StoreClient *sc) { return sc && sc->wishlist_loading; }
int store_wishlist_sale_count(const StoreClient *sc) { return sc ? sc->wishlist_sale_cnt : 0; }

bool store_is_wishlisted(const StoreClient *sc, uint32_t appid) {
    if (!sc || appid == 0) return false;
    for (size_t i = 0; i < sc->wishlist_cnt; i++) {
        if (sc->wishlist[i].appid == appid) return true;
    }
    return false;
}

const StoreDetail *store_get_detail(const StoreClient *sc) { return sc ? &sc->detail : NULL; }
bool store_is_detail_loading(const StoreClient *sc) { return sc && sc->detail_loading; }
bool store_is_signed_in(const StoreClient *sc) { return sc && sc->signed_in; }
bool store_qr_is_active(const StoreClient *sc) { return sc && sc->qr_active; }
const char *store_qr_url(const StoreClient *sc) { return sc ? sc->qr_url : ""; }
const char *store_qr_status(const StoreClient *sc) { return sc ? sc->qr_status : ""; }

bool store_qr_just_succeeded(StoreClient *sc) {
    if (!sc) return false;
    pthread_mutex_lock(&sc->mu);
    bool r = sc->qr_just_ok;
    sc->qr_just_ok = false;
    pthread_mutex_unlock(&sc->mu);
    return r;
}

uint32_t store_pending_wishlist_appid(const StoreClient *sc) { return sc ? sc->pending_wl_appid : 0; }
void store_set_pending_wishlist_appid(StoreClient *sc, uint32_t appid) { if (sc) sc->pending_wl_appid = appid; }

/* ---------- Sync Helpers (--render-shot) ---------- */

void store_fetch_discover_sync(StoreClient *sc) {
    if (!sc) return;
    CURL *c = curl_easy_init();
    if (c) { exec_fetch_discover(sc, c); curl_easy_cleanup(c); }
}

void store_fetch_browse_sync(StoreClient *sc, StoreQuery q) {
    if (!sc) return;
    sc->browse_q = q;
    sc->browse_gen++;
    CURL *c = curl_easy_init();
    if (c) { exec_fetch_browse(sc, c, q, 0, sc->browse_gen); curl_easy_cleanup(c); }
}

void store_fetch_wishlist_sync(StoreClient *sc) {
    if (!sc) return;
    CURL *c = curl_easy_init();
    if (c) { exec_fetch_wishlist(sc, c); curl_easy_cleanup(c); }
}

void store_fetch_detail_sync(StoreClient *sc, uint32_t appid) {
    if (!sc) return;
    sc->detail_req_appid = appid;
    CURL *c = curl_easy_init();
    if (c) { exec_fetch_detail(sc, c, appid); curl_easy_cleanup(c); }
}

void store_qr_begin_sync(StoreClient *sc) {
    if (!sc) return;
    sc->qr_active = true;
    sc->qr_just_ok = false;
    sc->qr_url[0] = '\0';
    CURL *c = curl_easy_init();
    if (c) { exec_qr_begin(sc, c); curl_easy_cleanup(c); }
}

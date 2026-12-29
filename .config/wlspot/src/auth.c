#define _GNU_SOURCE
#include "auth.h"
#include "model.h"
#include <arpa/inet.h>
#include <ctype.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <openssl/evp.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

struct Auth {
    pthread_mutex_t mu;
    char config_path[PATH_MAX];
    char token_path[PATH_MAX];
    char client_id[128];
    char redirect_uri[256];
    char access_token[512];
    char refresh_token[512];
    int64_t expires_at;
};

static void ensure_dir_mode(const char *path, mode_t mode) {
    char tmp[PATH_MAX];
    str_copy(tmp, sizeof(tmp), path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, mode);
    chmod(tmp, mode);
}

static void parse_toml_string(const char *path, const char *key, char *out, size_t out_sz) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    size_t klen = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '#' || strncmp(p, key, klen) != 0) continue;
        p += klen;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p != '=') continue;
        p++;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '"' || *p == '\'') {
            char q = *p++;
            char *end = strchr(p, q);
            if (end) *end = '\0';
        } else {
            char *end = p + strlen(p);
            while (end > p && (isspace((unsigned char)end[-1]) || end[-1] == '\r' || end[-1] == '\n'))
                *--end = '\0';
        }
        if (*p) str_copy(out, out_sz, p);
        break;
    }
    fclose(f);
}

static bool load_token_file(Auth *a, const char *path) {
    yyjson_doc *doc = yyjson_read_file(path, 0, NULL, NULL);
    if (!doc) return false;
    yyjson_val *root = yyjson_doc_get_root(doc);
    yyjson_val *at = yyjson_obj_get(root, "access_token");
    yyjson_val *rt = yyjson_obj_get(root, "refresh_token");
    yyjson_val *ea = yyjson_obj_get(root, "expires_at");

    bool ok = false;
    if (at && yyjson_is_str(at)) {
        str_copy(a->access_token, sizeof(a->access_token), yyjson_get_str(at));
        ok = a->access_token[0] != '\0';
    }
    if (rt && yyjson_is_str(rt)) {
        str_copy(a->refresh_token, sizeof(a->refresh_token), yyjson_get_str(rt));
        if (a->refresh_token[0] != '\0') ok = true;
    }
    if (ea && yyjson_is_int(ea)) {
        a->expires_at = yyjson_get_sint(ea);
    } else if (ea && yyjson_is_str(ea)) {
        /* ISO-8601 string from rspotify: "2026-12-28T22:35:00Z" */
        struct tm tm;
        memset(&tm, 0, sizeof(tm));
        const char *s = yyjson_get_str(ea);
        if (s && strptime(s, "%Y-%m-%dT%H:%M:%S", &tm)) {
            a->expires_at = (int64_t)timegm(&tm);
        }
    }
    yyjson_doc_free(doc);
    return ok;
}

static bool save_token_file(const Auth *a) {
    char dir[PATH_MAX];
    str_copy(dir, sizeof(dir), a->token_path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        ensure_dir_mode(dir, 0700);
    }

    yyjson_mut_doc *doc = yyjson_mut_doc_new(NULL);
    yyjson_mut_val *root = yyjson_mut_obj(doc);
    yyjson_mut_doc_set_root(doc, root);
    yyjson_mut_obj_add_str(doc, root, "access_token", a->access_token);
    yyjson_mut_obj_add_str(doc, root, "refresh_token", a->refresh_token);
    yyjson_mut_obj_add_sint(doc, root, "expires_at", a->expires_at);

    char *json = yyjson_mut_write(doc, YYJSON_WRITE_PRETTY, NULL);
    yyjson_mut_doc_free(doc);
    if (!json) return false;

    char tmp[PATH_MAX + 16];
    snprintf(tmp, sizeof(tmp), "%s.tmp", a->token_path);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        free(json);
        return false;
    }
    size_t len = strlen(json);
    ssize_t w = write(fd, json, len);
    close(fd);
    free(json);
    if (w != (ssize_t)len) {
        unlink(tmp);
        return false;
    }
    rename(tmp, a->token_path);
    chmod(a->token_path, 0600);
    return true;
}

static void save_config_file(const Auth *a) {
    char dir[PATH_MAX];
    str_copy(dir, sizeof(dir), a->config_path);
    char *slash = strrchr(dir, '/');
    if (slash) {
        *slash = '\0';
        ensure_dir_mode(dir, 0755);
    }
    FILE *f = fopen(a->config_path, "w");
    if (!f) return;
    fprintf(f, "client_id = \"%s\"\n", a->client_id);
    fprintf(f, "redirect_uri = \"%s\"\n", a->redirect_uri);
    fprintf(f, "idle_exit_secs = 600\n");
    fclose(f);
}

Auth *auth_create(void) {
    Auth *a = calloc(1, sizeof(Auth));
    if (!a) return NULL;
    pthread_mutex_init(&a->mu, NULL);

    const char *home = getenv("HOME");
    if (!home) home = "/tmp";
    const char *xdg_cfg = getenv("XDG_CONFIG_HOME");
    const char *xdg_cache = getenv("XDG_CACHE_HOME");

    if (xdg_cfg && *xdg_cfg)
        snprintf(a->config_path, sizeof(a->config_path), "%s/wlspot/config.toml", xdg_cfg);
    else
        snprintf(a->config_path, sizeof(a->config_path), "%s/.config/wlspot/config.toml", home);

    if (xdg_cache && *xdg_cache)
        snprintf(a->token_path, sizeof(a->token_path), "%s/wlspot/token.json", xdg_cache);
    else
        snprintf(a->token_path, sizeof(a->token_path), "%s/.cache/wlspot/token.json", home);

    str_copy(a->redirect_uri, sizeof(a->redirect_uri), "http://127.0.0.1:8989/login");

    parse_toml_string(a->config_path, "client_id", a->client_id, sizeof(a->client_id));
    parse_toml_string(a->config_path, "redirect_uri", a->redirect_uri, sizeof(a->redirect_uri));

    /* Auto-import client_id from ~/.config/ncspot/config.toml if missing */
    if (!a->client_id[0]) {
        char nc_cfg[PATH_MAX];
        snprintf(nc_cfg, sizeof(nc_cfg), "%s/.config/ncspot/config.toml", home);
        parse_toml_string(nc_cfg, "client_id", a->client_id, sizeof(a->client_id));
        if (a->client_id[0]) save_config_file(a);
    }

    /* Load own token or auto-import from ~/.cache/ncspot/ (read-only) */
    if (!load_token_file(a, a->token_path)) {
        char nc_tok[PATH_MAX];
        bool imported = false;
        if (a->client_id[0]) {
            snprintf(nc_tok, sizeof(nc_tok), "%s/.cache/ncspot/rspotify_token_%s.json",
                     home, a->client_id);
            imported = load_token_file(a, nc_tok);
        }
        if (!imported) {
            snprintf(nc_tok, sizeof(nc_tok), "%s/.cache/ncspot/rspotify_token.json", home);
            imported = load_token_file(a, nc_tok);
        }
        if (imported) save_token_file(a);
    }

    return a;
}

void auth_destroy(Auth *a) {
    if (!a) return;
    pthread_mutex_destroy(&a->mu);
    free(a);
}

bool auth_has_client_id(const Auth *a) { return a && a->client_id[0] != '\0'; }
bool auth_has_token(const Auth *a) {
    return a && (a->access_token[0] != '\0' || a->refresh_token[0] != '\0');
}
const char *auth_client_id(const Auth *a) { return a ? a->client_id : ""; }

bool auth_set_client_id(Auth *a, const char *client_id) {
    if (!a || !client_id || !*client_id) return false;
    pthread_mutex_lock(&a->mu);
    str_copy(a->client_id, sizeof(a->client_id), client_id);
    save_config_file(a);
    pthread_mutex_unlock(&a->mu);
    return true;
}

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} MemBuf;

static size_t mem_write_cb(void *ptr, size_t size, size_t nmemb, void *ud) {
    size_t n = size * nmemb;
    MemBuf *mb = ud;
    if (mb->len + n + 1 > mb->cap) {
        size_t ncap = mb->cap ? mb->cap * 2 : 4096;
        while (ncap < mb->len + n + 1) ncap *= 2;
        char *p = realloc(mb->data, ncap);
        if (!p) return 0;
        mb->data = p;
        mb->cap = ncap;
    }
    memcpy(mb->data + mb->len, ptr, n);
    mb->len += n;
    mb->data[mb->len] = '\0';
    return n;
}

static bool token_post_locked(Auth *a, const char *post_fields, char *err, size_t err_sz) {
    CURL *c = curl_easy_init();
    if (!c) {
        str_copy(err, err_sz, "curl_easy_init failed");
        return false;
    }
    MemBuf mb = {0};
    curl_easy_setopt(c, CURLOPT_URL, "https://accounts.spotify.com/api/token");
    curl_easy_setopt(c, CURLOPT_POSTFIELDS, post_fields);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, mem_write_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &mb);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);

    CURLcode rc = curl_easy_perform(c);
    long code = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(c);

    if (rc != CURLE_OK || !mb.data) {
        snprintf(err, err_sz, "Token request failed: %s", curl_easy_strerror(rc));
        free(mb.data);
        return false;
    }

    yyjson_doc *doc = yyjson_read(mb.data, mb.len, 0);
    free(mb.data);
    if (!doc) {
        snprintf(err, err_sz, "Invalid JSON from Spotify token endpoint (HTTP %ld)", code);
        return false;
    }
    yyjson_val *root = yyjson_doc_get_root(doc);
    if (code != 200) {
        yyjson_val *ed = yyjson_obj_get(root, "error_description");
        yyjson_val *ev = yyjson_obj_get(root, "error");
        snprintf(err, err_sz, "Spotify auth error (%ld): %s", code,
                 (ed && yyjson_is_str(ed)) ? yyjson_get_str(ed)
                 : (ev && yyjson_is_str(ev)) ? yyjson_get_str(ev) : "unknown");
        yyjson_doc_free(doc);
        return false;
    }

    yyjson_val *at = yyjson_obj_get(root, "access_token");
    yyjson_val *rt = yyjson_obj_get(root, "refresh_token");
    yyjson_val *ei = yyjson_obj_get(root, "expires_in");
    if (!at || !yyjson_is_str(at)) {
        str_copy(err, err_sz, "Missing access_token in response");
        yyjson_doc_free(doc);
        return false;
    }

    str_copy(a->access_token, sizeof(a->access_token), yyjson_get_str(at));
    if (rt && yyjson_is_str(rt) && yyjson_get_str(rt)[0]) {
        str_copy(a->refresh_token, sizeof(a->refresh_token), yyjson_get_str(rt));
    }
    int64_t ttl = (ei && yyjson_is_int(ei)) ? yyjson_get_sint(ei) : 3600;
    a->expires_at = (int64_t)time(NULL) + ttl;
    yyjson_doc_free(doc);
    save_token_file(a);
    return true;
}

static bool refresh_locked(Auth *a, char *err, size_t err_sz) {
    if (!a->client_id[0]) {
        str_copy(err, err_sz, "Missing Spotify client_id in ~/.config/wlspot/config.toml");
        return false;
    }
    if (!a->refresh_token[0]) {
        str_copy(err, err_sz, "Not authenticated (no refresh_token)");
        return false;
    }
    CURL *esc_c = curl_easy_init();
    char *esc_rt = esc_c ? curl_easy_escape(esc_c, a->refresh_token, 0) : NULL;
    char *esc_cid = esc_c ? curl_easy_escape(esc_c, a->client_id, 0) : NULL;
    if (!esc_rt || !esc_cid) {
        if (esc_rt) curl_free(esc_rt);
        if (esc_cid) curl_free(esc_cid);
        if (esc_c) curl_easy_cleanup(esc_c);
        str_copy(err, err_sz, "OOM escaping refresh_token");
        return false;
    }
    char body[1536];
    snprintf(body, sizeof(body),
             "grant_type=refresh_token&refresh_token=%s&client_id=%s",
             esc_rt, esc_cid);
    curl_free(esc_rt);
    curl_free(esc_cid);
    curl_easy_cleanup(esc_c);
    return token_post_locked(a, body, err, err_sz);
}

bool auth_get_token(Auth *a, char *out, size_t out_sz, char *err, size_t err_sz) {
    if (!a) return false;
    pthread_mutex_lock(&a->mu);
    int64_t now = (int64_t)time(NULL);
    bool ok = true;
    if (!a->access_token[0] || now >= a->expires_at - 90) {
        ok = refresh_locked(a, err, err_sz);
    }
    if (ok) str_copy(out, out_sz, a->access_token);
    pthread_mutex_unlock(&a->mu);
    return ok;
}

bool auth_force_refresh(Auth *a, char *out, size_t out_sz, char *err, size_t err_sz) {
    if (!a) return false;
    pthread_mutex_lock(&a->mu);
    bool ok = refresh_locked(a, err, err_sz);
    if (ok) str_copy(out, out_sz, a->access_token);
    pthread_mutex_unlock(&a->mu);
    return ok;
}

static void base64url_encode(const uint8_t *in, size_t len, char *out) {
    static const char tab[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t i = 0, j = 0;
    while (i + 2 < len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[j++] = tab[(v >> 18) & 63];
        out[j++] = tab[(v >> 12) & 63];
        out[j++] = tab[(v >> 6) & 63];
        out[j++] = tab[v & 63];
        i += 3;
    }
    if (i < len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) v |= (uint32_t)in[i + 1] << 8;
        out[j++] = tab[(v >> 18) & 63];
        out[j++] = tab[(v >> 12) & 63];
        if (i + 1 < len) out[j++] = tab[(v >> 6) & 63];
    }
    out[j] = '\0';
}

bool auth_pkce_login(Auth *a, char *err, size_t err_sz) {
    if (!a || !a->client_id[0]) {
        str_copy(err, err_sz, "Configure client_id in ~/.config/wlspot/config.toml first");
        return false;
    }

    uint8_t rnd[48];
    int ufd = open("/dev/urandom", O_RDONLY);
    if (ufd < 0 || read(ufd, rnd, sizeof(rnd)) != (ssize_t)sizeof(rnd)) {
        if (ufd >= 0) close(ufd);
        str_copy(err, err_sz, "Failed to read /dev/urandom");
        return false;
    }
    close(ufd);

    char verifier[96];
    base64url_encode(rnd, sizeof(rnd), verifier);

    uint8_t digest[32];
    unsigned int dlen = 0;
    EVP_Digest(verifier, strlen(verifier), digest, &dlen, EVP_sha256(), NULL);
    char challenge[64];
    base64url_encode(digest, dlen, challenge);

    /* Extract port from redirect_uri (default 8989) */
    int port = 8989;
    const char *colon = strrchr(a->redirect_uri, ':');
    if (colon) {
        int p = atoi(colon + 1);
        if (p > 1024 && p < 65535) port = p;
    }

    int srv = socket(AF_INET, SOCK_STREAM, 0);
    if (srv < 0) { str_copy(err, err_sz, "socket() failed"); return false; }
    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    struct sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons((uint16_t)port);
    inet_pton(AF_INET, "127.0.0.1", &sa.sin_addr);
    if (bind(srv, (struct sockaddr *)&sa, sizeof(sa)) < 0 || listen(srv, 4) < 0) {
        snprintf(err, err_sz, "Failed to bind 127.0.0.1:%d: %s", port, strerror(errno));
        close(srv);
        return false;
    }

    struct timeval tv = { .tv_sec = 180, .tv_usec = 0 };
    setsockopt(srv, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    const char *scopes =
        "user-library-read user-library-modify playlist-read-private "
        "playlist-read-collaborative playlist-modify-public playlist-modify-private "
        "user-follow-read user-follow-modify user-read-recently-played "
        "user-top-read user-read-private streaming";

    CURL *ec = curl_easy_init();
    char *esc_redir = curl_easy_escape(ec, a->redirect_uri, 0);
    char *esc_scope = curl_easy_escape(ec, scopes, 0);
    char url[1536];
    snprintf(url, sizeof(url),
             "https://accounts.spotify.com/authorize?response_type=code&client_id=%s"
             "&scope=%s&redirect_uri=%s&code_challenge_method=S256&code_challenge=%s",
             a->client_id, esc_scope, esc_redir, challenge);
    curl_free(esc_scope);

    /* Open browser cleanly without shell injection */
    pid_t pid = fork();
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) { dup2(devnull, 0); dup2(devnull, 1); dup2(devnull, 2); close(devnull); }
        close_range(3, ~0U, 0);
        execlp("xdg-open", "xdg-open", url, (char *)NULL);
        _exit(127);
    }

    int cli = accept(srv, NULL, NULL);
    close(srv);
    if (cli < 0) {
        curl_free(esc_redir);
        curl_easy_cleanup(ec);
        str_copy(err, err_sz, "Timed out waiting for Spotify OAuth callback");
        return false;
    }

    char req[4096];
    ssize_t rn = read(cli, req, sizeof(req) - 1);
    if (rn < 0) rn = 0;
    req[rn] = '\0';

    char code[512] = {0};
    char *q = strstr(req, "code=");
    if (q) {
        q += 5;
        size_t ci = 0;
        while (*q && *q != '&' && *q != ' ' && *q != '\r' && *q != '\n' && ci + 1 < sizeof(code))
            code[ci++] = *q++;
        code[ci] = '\0';
    }

    const char *resp =
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
        "<!doctype html><html><body style='background:#09090b;color:#e4e4e7;"
        "font-family:monospace;display:grid;place-items:center;height:100vh;margin:0'>"
        "<div style='border:1px solid #27272a;padding:24px 32px;border-radius:10px'>"
        "<div style='color:#fafafa;font-weight:600'>wlspot authenticated</div>"
        "<div style='color:#71717a;margin-top:8px'>You can close this tab.</div>"
        "</div></body></html>";
    ssize_t _w = write(cli, resp, strlen(resp));
    (void)_w;
    close(cli);

    if (!code[0]) {
        curl_free(esc_redir);
        curl_easy_cleanup(ec);
        str_copy(err, err_sz, "No authorization code received from Spotify");
        return false;
    }

    char *esc_code = curl_easy_escape(ec, code, 0);
    char body[2048];
    snprintf(body, sizeof(body),
             "grant_type=authorization_code&code=%s&redirect_uri=%s"
             "&client_id=%s&code_verifier=%s",
             esc_code, esc_redir, a->client_id, verifier);
    curl_free(esc_code);
    curl_free(esc_redir);
    curl_easy_cleanup(ec);

    pthread_mutex_lock(&a->mu);
    bool ok = token_post_locked(a, body, err, err_sz);
    pthread_mutex_unlock(&a->mu);
    return ok;
}

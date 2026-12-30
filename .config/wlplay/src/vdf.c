#define _GNU_SOURCE
#include "vdf.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static void safe_copy(char *dst, size_t cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t n = strlen(src);
    if (n >= cap) n = cap - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

static VdfNode *vdf_node_new(const char *key, bool is_section, const char *val) {
    VdfNode *n = calloc(1, sizeof(*n));
    if (!n) return NULL;
    n->key = strdup(key ? key : "");
    n->is_section = is_section;
    if (!is_section) n->val = strdup(val ? val : "");
    return n;
}

static bool vdf_add_child(VdfNode *parent, VdfNode *child) {
    if (!parent || !child || !parent->is_section) return false;
    if (parent->n_children == parent->cap_children) {
        size_t ncap = parent->cap_children ? parent->cap_children * 2 : 8;
        VdfNode **arr = realloc(parent->children, ncap * sizeof(VdfNode *));
        if (!arr) return false;
        parent->children = arr;
        parent->cap_children = ncap;
    }
    parent->children[parent->n_children++] = child;
    return true;
}

void vdf_free(VdfNode *node) {
    if (!node) return;
    free(node->key);
    free(node->val);
    for (size_t i = 0; i < node->n_children; i++) vdf_free(node->children[i]);
    free(node->children);
    free(node);
}

/* ---------- Text VDF Parser ---------- */

typedef struct {
    const char *s;
    size_t pos;
    size_t len;
} Lex;

static void lex_skip_ws(Lex *lx) {
    while (lx->pos < lx->len) {
        unsigned char c = (unsigned char)lx->s[lx->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            lx->pos++;
        } else if (c == '/' && lx->pos + 1 < lx->len && lx->s[lx->pos + 1] == '/') {
            lx->pos += 2;
            while (lx->pos < lx->len && lx->s[lx->pos] != '\n') lx->pos++;
        } else {
            break;
        }
    }
}

static char *lex_read_quoted(Lex *lx) {
    lx->pos++; /* skip opening '"' */
    size_t cap = 64, out_len = 0;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    while (lx->pos < lx->len) {
        char c = lx->s[lx->pos++];
        if (c == '"') break;
        if (c == '\\' && lx->pos < lx->len) {
            char e = lx->s[lx->pos++];
            switch (e) {
            case 'n':  c = '\n'; break;
            case 't':  c = '\t'; break;
            case 'r':  c = '\r'; break;
            case '\\': c = '\\'; break;
            case '"':  c = '"';  break;
            default:   c = e;    break;
            }
        }
        if (out_len + 2 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) { free(buf); return NULL; }
            buf = nb;
        }
        buf[out_len++] = c;
    }
    buf[out_len] = '\0';
    return buf;
}

static char *lex_read_bare(Lex *lx) {
    size_t start = lx->pos;
    while (lx->pos < lx->len) {
        char c = lx->s[lx->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '{' || c == '}' || c == '"')
            break;
        lx->pos++;
    }
    size_t n = lx->pos - start;
    char *buf = malloc(n + 1);
    if (!buf) return NULL;
    memcpy(buf, lx->s + start, n);
    buf[n] = '\0';
    return buf;
}

static void parse_section(Lex *lx, VdfNode *parent, int depth) {
    if (depth > 64) return;
    for (;;) {
        lex_skip_ws(lx);
        if (lx->pos >= lx->len) return;
        char c = lx->s[lx->pos];
        if (c == '}') {
            lx->pos++;
            return;
        }
        /* Skip optional conditional tags like [$WIN32] */
        if (c == '[') {
            while (lx->pos < lx->len && lx->s[lx->pos] != ']') lx->pos++;
            if (lx->pos < lx->len) lx->pos++;
            continue;
        }
        char *key = (c == '"') ? lex_read_quoted(lx) : lex_read_bare(lx);
        if (!key) return;
        if (key[0] == '\0' && c != '"') {
            free(key);
            lx->pos++;
            continue;
        }
        lex_skip_ws(lx);
        if (lx->pos >= lx->len) {
            free(key);
            return;
        }
        char nc = lx->s[lx->pos];
        if (nc == '{') {
            lx->pos++;
            VdfNode *sec = vdf_node_new(key, true, NULL);
            free(key);
            if (!sec) return;
            parse_section(lx, sec, depth + 1);
            vdf_add_child(parent, sec);
        } else if (nc == '}') {
            free(key);
            lx->pos++;
            return;
        } else {
            char *val = (nc == '"') ? lex_read_quoted(lx) : lex_read_bare(lx);
            VdfNode *leaf = vdf_node_new(key, false, val ? val : "");
            free(key);
            free(val);
            if (leaf) vdf_add_child(parent, leaf);
            /* Optional trailing conditional tag on same line */
            lex_skip_ws(lx);
            if (lx->pos < lx->len && lx->s[lx->pos] == '[') {
                while (lx->pos < lx->len && lx->s[lx->pos] != ']') lx->pos++;
                if (lx->pos < lx->len) lx->pos++;
            }
        }
    }
}

VdfNode *vdf_parse_str(const char *text) {
    if (!text) return NULL;
    /* Skip UTF-8 BOM if present */
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF)
        text += 3;
    VdfNode *root = vdf_node_new("", true, NULL);
    if (!root) return NULL;
    Lex lx = { .s = text, .pos = 0, .len = strlen(text) };
    parse_section(&lx, root, 0);
    return root;
}

VdfNode *vdf_parse_file(const char *path) {
    if (!path) return NULL;
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 64L * 1024L * 1024L) { fclose(f); return NULL; }
    rewind(f);
    char *buf = malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t rn = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[rn] = '\0';
    VdfNode *root = vdf_parse_str(buf);
    free(buf);
    return root;
}

VdfNode *vdf_find(const VdfNode *node, const char *key) {
    if (!node || !node->is_section || !key) return NULL;
    for (size_t i = 0; i < node->n_children; i++) {
        if (strcasecmp(node->children[i]->key, key) == 0)
            return node->children[i];
    }
    return NULL;
}

VdfNode *vdf_find_path(const VdfNode *root, const char *dot_path) {
    if (!root || !dot_path) return NULL;
    const VdfNode *cur = root;
    const char *p = dot_path;
    char seg[128];
    while (*p && cur) {
        const char *dot = strchr(p, '.');
        size_t n = dot ? (size_t)(dot - p) : strlen(p);
        if (n >= sizeof(seg)) n = sizeof(seg) - 1;
        memcpy(seg, p, n);
        seg[n] = '\0';
        cur = vdf_find(cur, seg);
        if (!dot) break;
        p = dot + 1;
    }
    return (VdfNode *)cur;
}

const char *vdf_str(const VdfNode *node, const char *key, const char *def) {
    VdfNode *c = vdf_find(node, key);
    if (!c || c->is_section || !c->val) return def;
    return c->val;
}

int64_t vdf_i64(const VdfNode *node, const char *key, int64_t def) {
    const char *s = vdf_str(node, key, NULL);
    if (!s || !*s) return def;
    char *end = NULL;
    long long v = strtoll(s, &end, 10);
    if (end == s) return def;
    return (int64_t)v;
}

uint64_t vdf_u64(const VdfNode *node, const char *key, uint64_t def) {
    const char *s = vdf_str(node, key, NULL);
    if (!s || !*s) return def;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 10);
    if (end == s) return def;
    return (uint64_t)v;
}

VdfNode *vdf_ensure_section(VdfNode *parent, const char *key) {
    if (!parent || !parent->is_section || !key) return NULL;
    VdfNode *c = vdf_find(parent, key);
    if (c && c->is_section) return c;
    VdfNode *sec = vdf_node_new(key, true, NULL);
    if (!sec) return NULL;
    if (!vdf_add_child(parent, sec)) { vdf_free(sec); return NULL; }
    return sec;
}

bool vdf_set_str(VdfNode *parent, const char *key, const char *val) {
    if (!parent || !parent->is_section || !key) return false;
    VdfNode *c = vdf_find(parent, key);
    if (c && !c->is_section) {
        char *nv = strdup(val ? val : "");
        if (!nv) return false;
        free(c->val);
        c->val = nv;
        return true;
    }
    VdfNode *leaf = vdf_node_new(key, false, val ? val : "");
    if (!leaf) return false;
    if (!vdf_add_child(parent, leaf)) { vdf_free(leaf); return false; }
    return true;
}

static void write_escaped(FILE *f, const char *s) {
    fputc('"', f);
    if (s) {
        for (const char *p = s; *p; p++) {
            switch (*p) {
            case '\\': fputs("\\\\", f); break;
            case '"':  fputs("\\\"", f); break;
            case '\t': fputs("\\t", f); break;
            default:   fputc(*p, f); break;
            }
        }
    }
    fputc('"', f);
}

static void write_tabs(FILE *f, int n) {
    for (int i = 0; i < n; i++) fputc('\t', f);
}

static void write_node(FILE *f, const VdfNode *n, int indent) {
    if (n->is_section) {
        write_tabs(f, indent);
        write_escaped(f, n->key);
        fputc('\n', f);
        write_tabs(f, indent);
        fputs("{\n", f);
        for (size_t i = 0; i < n->n_children; i++)
            write_node(f, n->children[i], indent + 1);
        write_tabs(f, indent);
        fputs("}\n", f);
    } else {
        write_tabs(f, indent);
        write_escaped(f, n->key);
        fputs("\t\t", f);
        write_escaped(f, n->val);
        fputc('\n', f);
    }
}

bool vdf_write_file(const VdfNode *root, const char *path) {
    if (!root || !path) return false;

    /* Create one-time safety backup if original exists and no backup yet */
    char bak[PATH_MAX + 32];
    snprintf(bak, sizeof(bak), "%s.wlplay.bak", path);
    struct stat st;
    if (stat(path, &st) == 0 && stat(bak, &st) != 0) {
        FILE *in = fopen(path, "rb");
        FILE *out = fopen(bak, "wb");
        if (in && out) {
            char buf[16384];
            size_t r;
            while ((r = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, r, out);
        }
        if (in) fclose(in);
        if (out) fclose(out);
    }

    char tmp[PATH_MAX + 32];
    snprintf(tmp, sizeof(tmp), "%s.wlplay.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    for (size_t i = 0; i < root->n_children; i++)
        write_node(f, root->children[i], 0);
    bool ok = (fflush(f) == 0 && !ferror(f));
    if (ok) fsync(fileno(f));
    fclose(f);
    if (!ok) { unlink(tmp); return false; }
    if (rename(tmp, path) != 0) { unlink(tmp); return false; }
    return true;
}

/* ---------- Binary Sharded appinfo_XX.vdf Parser ---------- */

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

typedef struct {
    const uint8_t *buf;
    size_t pos;
    size_t end;
    const char **strs;
    uint32_t n_strs;
    bool use_strtab;
} BinCur;

static const char *bin_read_key(BinCur *c) {
    if (c->use_strtab) {
        if (c->pos + 4 > c->end) return NULL;
        uint32_t idx = rd_u32(c->buf + c->pos);
        c->pos += 4;
        if (idx >= c->n_strs) return "";
        return c->strs[idx];
    } else {
        if (c->pos >= c->end) return NULL;
        const char *s = (const char *)(c->buf + c->pos);
        const uint8_t *nul = memchr(c->buf + c->pos, 0, c->end - c->pos);
        if (!nul) { c->pos = c->end; return NULL; }
        c->pos = (size_t)(nul - c->buf) + 1;
        return s;
    }
}

static const char *bin_read_cstr(BinCur *c) {
    if (c->pos >= c->end) return NULL;
    const char *s = (const char *)(c->buf + c->pos);
    const uint8_t *nul = memchr(c->buf + c->pos, 0, c->end - c->pos);
    if (!nul) { c->pos = c->end; return NULL; }
    c->pos = (size_t)(nul - c->buf) + 1;
    return s;
}

typedef struct {
    char exe[256];
    char args[256];
    char wd[256];
    char oslist[64];
    char type[32];
} LaunchEntry;

static void bin_walk_launch_entry(BinCur *c, LaunchEntry *le, int depth) {
    if (depth > 8) return;
    while (c->pos < c->end) {
        uint8_t t = c->buf[c->pos++];
        if (t == 8) return;
        const char *k = bin_read_key(c);
        if (!k) return;
        if (t == 0) {
            if (depth == 0 && strcasecmp(k, "config") == 0) {
                bin_walk_launch_entry(c, le, depth + 1);
            } else {
                /* Skip nested subtable */
                int sub = 1;
                while (c->pos < c->end && sub > 0) {
                    uint8_t st = c->buf[c->pos++];
                    if (st == 8) { sub--; continue; }
                    if (!bin_read_key(c)) return;
                    if (st == 0) sub++;
                    else if (st == 1) { if (!bin_read_cstr(c)) return; }
                    else if (st == 2 || st == 3) { if (c->pos + 4 > c->end) return; c->pos += 4; }
                    else if (st == 7 || st == 10) { if (c->pos + 8 > c->end) return; c->pos += 8; }
                    else return;
                }
            }
        } else if (t == 1) {
            const char *v = bin_read_cstr(c);
            if (!v) return;
            if (depth == 0) {
                if (strcasecmp(k, "executable") == 0) safe_copy(le->exe, sizeof(le->exe), v);
                else if (strcasecmp(k, "arguments") == 0) safe_copy(le->args, sizeof(le->args), v);
                else if (strcasecmp(k, "workingdir") == 0) safe_copy(le->wd, sizeof(le->wd), v);
                else if (strcasecmp(k, "type") == 0) safe_copy(le->type, sizeof(le->type), v);
            } else if (depth == 1) {
                if (strcasecmp(k, "oslist") == 0) safe_copy(le->oslist, sizeof(le->oslist), v);
            }
        } else if (t == 2 || t == 3) {
            if (c->pos + 4 > c->end) return;
            c->pos += 4;
        } else if (t == 7 || t == 10) {
            if (c->pos + 8 > c->end) return;
            c->pos += 8;
        } else {
            return;
        }
    }
}

static void bin_skip_table(BinCur *c) {
    int depth = 1;
    while (c->pos < c->end && depth > 0) {
        uint8_t t = c->buf[c->pos++];
        if (t == 8) { depth--; continue; }
        if (!bin_read_key(c)) return;
        if (t == 0) depth++;
        else if (t == 1) { if (!bin_read_cstr(c)) return; }
        else if (t == 2 || t == 3) { if (c->pos + 4 > c->end) return; c->pos += 4; }
        else if (t == 7 || t == 10) { if (c->pos + 8 > c->end) return; c->pos += 8; }
        else return;
    }
}

static void bin_walk_appinfo(BinCur *c, AppInfoMeta *m, const char *sec_name, int depth) {
    if (depth > 8) { bin_skip_table(c); return; }
    while (c->pos < c->end) {
        uint8_t t = c->buf[c->pos++];
        if (t == 8) return;
        const char *k = bin_read_key(c);
        if (!k) return;
        if (t == 0) {
            if (depth == 0 && strcasecmp(k, "appinfo") == 0) {
                bin_walk_appinfo(c, m, "appinfo", 1);
            } else if (depth == 1 && strcasecmp(k, "common") == 0) {
                bin_walk_appinfo(c, m, "common", 2);
            } else if (depth == 1 && strcasecmp(k, "extended") == 0) {
                bin_walk_appinfo(c, m, "extended", 2);
            } else if (depth == 1 && strcasecmp(k, "config") == 0) {
                bin_walk_appinfo(c, m, "config", 2);
            } else if (depth == 2 && strcmp(sec_name, "config") == 0 && strcasecmp(k, "launch") == 0) {
                bin_walk_appinfo(c, m, "launch", 3);
            } else if (depth == 3 && strcmp(sec_name, "launch") == 0) {
                LaunchEntry le;
                memset(&le, 0, sizeof(le));
                bin_walk_launch_entry(c, &le, 0);
                if (le.exe[0]) {
                    bool is_def = (!le.type[0] || strcasecmp(le.type, "default") == 0 || strcasecmp(le.type, "none") == 0);
                    bool is_lin = (le.oslist[0] && strcasestr(le.oslist, "linux") != NULL);
                    bool is_win = (!le.oslist[0] || strcasestr(le.oslist, "windows") != NULL);
                    if (is_lin && (!m->exe_linux[0] || is_def)) {
                        if (!m->exe_linux[0]) {
                            safe_copy(m->exe_linux, sizeof(m->exe_linux), le.exe);
                            safe_copy(m->args_linux, sizeof(m->args_linux), le.args);
                            safe_copy(m->wd_linux, sizeof(m->wd_linux), le.wd);
                        }
                    }
                    if (is_win && (!m->exe_win[0] || is_def)) {
                        if (!m->exe_win[0]) {
                            safe_copy(m->exe_win, sizeof(m->exe_win), le.exe);
                            safe_copy(m->args_win, sizeof(m->args_win), le.args);
                            safe_copy(m->wd_win, sizeof(m->wd_win), le.wd);
                        }
                    }
                }
            } else {
                bin_skip_table(c);
            }
        } else if (t == 1) {
            const char *v = bin_read_cstr(c);
            if (!v) return;
            if (depth == 2 && strcmp(sec_name, "common") == 0) {
                if (strcasecmp(k, "name") == 0) safe_copy(m->name, sizeof(m->name), v);
                else if (strcasecmp(k, "type") == 0) safe_copy(m->type, sizeof(m->type), v);
                else if (strcasecmp(k, "oslist") == 0) safe_copy(m->oslist, sizeof(m->oslist), v);
                else if (strcasecmp(k, "developer") == 0 && !m->developer[0]) safe_copy(m->developer, sizeof(m->developer), v);
                else if (strcasecmp(k, "publisher") == 0 && !m->publisher[0]) safe_copy(m->publisher, sizeof(m->publisher), v);
            } else if (depth == 2 && strcmp(sec_name, "extended") == 0) {
                if (strcasecmp(k, "developer") == 0) safe_copy(m->developer, sizeof(m->developer), v);
                else if (strcasecmp(k, "publisher") == 0) safe_copy(m->publisher, sizeof(m->publisher), v);
            }
        } else if (t == 2 || t == 3) {
            if (c->pos + 4 > c->end) return;
            c->pos += 4;
        } else if (t == 7 || t == 10) {
            if (c->pos + 8 > c->end) return;
            c->pos += 8;
        } else {
            return;
        }
    }
}

int vdf_parse_appinfo_shard(const char *path, AppInfoCb cb, void *ud) {
    if (!path || !cb) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz < 44 || fsz > 64L * 1024L * 1024L) { fclose(f); return -1; }
    rewind(f);
    uint8_t *buf = malloc((size_t)fsz);
    if (!buf) { fclose(f); return -1; }
    size_t len = fread(buf, 1, (size_t)fsz, f);
    fclose(f);
    if (len < 44) { free(buf); return -1; }

    uint32_t magic = rd_u32(buf + 0);
    if (magic != 0x0756442au) {
        free(buf);
        return -1;
    }

    uint32_t count = rd_u32(buf + 16);
    uint32_t toc_sz = rd_u32(buf + 20);
    uint32_t str_cnt = rd_u32(buf + 24);
    uint32_t str_sz = rd_u32(buf + 28);
    uint32_t vdf_sz = rd_u32(buf + 32);

    if (count == 0) { free(buf); return 0; }
    size_t toc_off = 44;
    size_t str_off = toc_off + (size_t)toc_sz;
    size_t vdf_off = str_off + (size_t)str_sz;
    if (str_off > len || vdf_off > len || vdf_off + (size_t)vdf_sz > len) {
        free(buf);
        return -1;
    }
    size_t ent_sz = toc_sz / count;
    if (ent_sz < 12) { free(buf); return -1; }

    const char **strs = calloc(str_cnt ? str_cnt : 1, sizeof(const char *));
    if (!strs) { free(buf); return -1; }
    size_t sp = str_off;
    uint32_t parsed_strs = 0;
    while (parsed_strs < str_cnt && sp < vdf_off) {
        strs[parsed_strs++] = (const char *)(buf + sp);
        const uint8_t *nul = memchr(buf + sp, 0, vdf_off - sp);
        if (!nul) break;
        sp = (size_t)(nul - buf) + 1;
    }

    int n_apps = 0;
    for (uint32_t i = 0; i < count; i++) {
        size_t eo = toc_off + (size_t)i * ent_sz;
        uint32_t appid = rd_u32(buf + eo + 0);
        uint32_t boff = rd_u32(buf + eo + 4);
        uint32_t blen = rd_u32(buf + eo + 8);
        if (blen <= 20) continue;
        size_t start = vdf_off + (size_t)boff + 20; /* skip 20-byte SHA-1 prefix */
        size_t end = vdf_off + (size_t)boff + (size_t)blen;
        if (start >= len || end > len || start >= end) continue;

        AppInfoMeta meta;
        memset(&meta, 0, sizeof(meta));
        meta.appid = appid;
        BinCur cur = {
            .buf = buf,
            .pos = start,
            .end = end,
            .strs = strs,
            .n_strs = parsed_strs,
            .use_strtab = true,
        };
        bin_walk_appinfo(&cur, &meta, "", 0);
        cb(&meta, ud);
        n_apps++;
    }

    free(strs);
    free(buf);
    return n_apps;
}

/* ---------- Binary shortcuts.vdf Parser ---------- */

static void parse_shortcut_entry(BinCur *c, SteamShortcut *sc) {
    while (c->pos < c->end) {
        uint8_t t = c->buf[c->pos++];
        if (t == 8) return;
        const char *k = bin_read_key(c);
        if (!k) return;
        if (t == 0) {
            bin_skip_table(c);
        } else if (t == 1) {
            const char *v = bin_read_cstr(c);
            if (!v) return;
            if (strcasecmp(k, "AppName") == 0) safe_copy(sc->name, sizeof(sc->name), v);
            else if (strcasecmp(k, "Exe") == 0) safe_copy(sc->exe, sizeof(sc->exe), v);
            else if (strcasecmp(k, "StartDir") == 0) safe_copy(sc->start_dir, sizeof(sc->start_dir), v);
            else if (strcasecmp(k, "LaunchOptions") == 0) safe_copy(sc->launch_opts, sizeof(sc->launch_opts), v);
            else if (strcasecmp(k, "icon") == 0) safe_copy(sc->icon, sizeof(sc->icon), v);
        } else if (t == 2) {
            if (c->pos + 4 > c->end) return;
            uint32_t v = rd_u32(c->buf + c->pos);
            c->pos += 4;
            if (strcasecmp(k, "appid") == 0) sc->appid = v;
        } else if (t == 3) {
            if (c->pos + 4 > c->end) return;
            c->pos += 4;
        } else if (t == 7 || t == 10) {
            if (c->pos + 8 > c->end) return;
            c->pos += 8;
        } else {
            return;
        }
    }
}

static void strip_outer_quotes(char *s) {
    size_t n = strlen(s);
    if (n >= 2 && s[0] == '"' && s[n - 1] == '"') {
        memmove(s, s + 1, n - 2);
        s[n - 2] = '\0';
    }
}

int vdf_parse_shortcuts(const char *path, SteamShortcut **out_arr, size_t *out_count) {
    *out_arr = NULL;
    *out_count = 0;
    if (!path) return -1;
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -1; }
    long fsz = ftell(f);
    if (fsz <= 0 || fsz > 16L * 1024L * 1024L) { fclose(f); return 0; }
    rewind(f);
    uint8_t *buf = malloc((size_t)fsz);
    if (!buf) { fclose(f); return -1; }
    size_t len = fread(buf, 1, (size_t)fsz, f);
    fclose(f);

    BinCur cur = { .buf = buf, .pos = 0, .end = len, .use_strtab = false };
    SteamShortcut *arr = NULL;
    size_t count = 0, cap = 0;

    while (cur.pos < cur.end) {
        uint8_t t = cur.buf[cur.pos++];
        if (t == 8) break;
        const char *k = bin_read_key(&cur);
        if (!k) break;
        if (t == 0 && strcasecmp(k, "shortcuts") == 0) {
            while (cur.pos < cur.end) {
                uint8_t st = cur.buf[cur.pos++];
                if (st == 8) break;
                const char *sk = bin_read_key(&cur);
                if (!sk) break;
                if (st == 0) {
                    SteamShortcut sc;
                    memset(&sc, 0, sizeof(sc));
                    parse_shortcut_entry(&cur, &sc);
                    strip_outer_quotes(sc.exe);
                    strip_outer_quotes(sc.start_dir);
                    if (sc.name[0] || sc.exe[0]) {
                        if (count == cap) {
                            size_t ncap = cap ? cap * 2 : 8;
                            SteamShortcut *na = realloc(arr, ncap * sizeof(*arr));
                            if (!na) break;
                            arr = na;
                            cap = ncap;
                        }
                        arr[count++] = sc;
                    }
                } else {
                    break;
                }
            }
        } else if (t == 0) {
            bin_skip_table(&cur);
        } else {
            break;
        }
    }

    free(buf);
    *out_arr = arr;
    *out_count = count;
    return (int)count;
}

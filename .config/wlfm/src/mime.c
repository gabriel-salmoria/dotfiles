#define _GNU_SOURCE
#include "mime.h"
#include <ctype.h>
#include <dirent.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GLOB_BUCKETS 4096

typedef struct GlobNode {
    char ext[32];
    char mime[96];
    int weight;
    struct GlobNode *next;
} GlobNode;

typedef struct DesktopEntry {
    DesktopApp app;
    char *mimes; /* semicolon-delimited MimeType= string */
    bool no_display;
} DesktopEntry;

struct MimeDB {
    GlobNode *buckets[GLOB_BUCKETS];
    DesktopEntry *apps;
    size_t app_count;
    size_t app_cap;
    bool apps_loaded;
};

static uint32_t hash_ci(const char *s) {
    uint32_t h = 2166136261u;
    while (*s) {
        h ^= (uint32_t)tolower((unsigned char)*s++);
        h *= 16777619u;
    }
    return h;
}

static void insert_glob(MimeDB *mdb, const char *ext, const char *mime, int weight) {
    if (!ext || !*ext || strlen(ext) >= 31) return;
    uint32_t b = hash_ci(ext) & (GLOB_BUCKETS - 1);
    for (GlobNode *n = mdb->buckets[b]; n; n = n->next) {
        if (strcasecmp(n->ext, ext) == 0) {
            if (weight > n->weight) {
                snprintf(n->mime, sizeof(n->mime), "%s", mime);
                n->weight = weight;
            }
            return;
        }
    }
    GlobNode *n = calloc(1, sizeof(*n));
    if (!n) return;
    snprintf(n->ext, sizeof(n->ext), "%s", ext);
    snprintf(n->mime, sizeof(n->mime), "%s", mime);
    n->weight = weight;
    n->next = mdb->buckets[b];
    mdb->buckets[b] = n;
}

static void load_globs2(MimeDB *mdb, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (line[0] == '#' || line[0] == '\n') continue;
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *c1 = strchr(line, ':');
        if (!c1) continue;
        char *c2 = strchr(c1 + 1, ':');
        if (!c2) continue;
        *c1 = '\0';
        *c2 = '\0';
        int weight = atoi(line);
        const char *mime = c1 + 1;
        char *pat = c2 + 1;
        char *c3 = strchr(pat, ':');
        if (c3) *c3 = '\0';
        if (pat[0] == '*' && pat[1] == '.' && !strchr(pat + 2, '*') && !strchr(pat + 2, '?') && !strchr(pat + 2, '[')) {
            insert_glob(mdb, pat + 2, mime, weight);
        }
    }
    fclose(f);
}

MimeDB *mime_create(void) {
    MimeDB *mdb = calloc(1, sizeof(*mdb));
    if (!mdb) return NULL;
    load_globs2(mdb, "/usr/share/mime/globs2");
    const char *home = getenv("HOME");
    if (home) {
        char user_globs[PATH_MAX];
        snprintf(user_globs, sizeof(user_globs), "%s/.local/share/mime/globs2", home);
        load_globs2(mdb, user_globs);
    }
    /* High-priority overrides for common formats */
    insert_glob(mdb, "zst", "application/zstd", 90);
    insert_glob(mdb, "md", "text/markdown", 90);
    insert_glob(mdb, "conf", "text/plain", 60);
    insert_glob(mdb, "ini", "text/plain", 60);
    insert_glob(mdb, "log", "text/plain", 60);
    return mdb;
}

void mime_destroy(MimeDB *mdb) {
    if (!mdb) return;
    for (int i = 0; i < GLOB_BUCKETS; i++) {
        GlobNode *n = mdb->buckets[i];
        while (n) {
            GlobNode *next = n->next;
            free(n);
            n = next;
        }
    }
    for (size_t i = 0; i < mdb->app_count; i++) free(mdb->apps[i].mimes);
    free(mdb->apps);
    free(mdb);
}

static const char *lookup_ext(MimeDB *mdb, const char *ext) {
    uint32_t b = hash_ci(ext) & (GLOB_BUCKETS - 1);
    for (GlobNode *n = mdb->buckets[b]; n; n = n->next) {
        if (strcasecmp(n->ext, ext) == 0) return n->mime;
    }
    return NULL;
}

static const char *sniff_magic(const char *path) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return NULL;
    unsigned char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) return "text/plain";
    if (n >= 4 && memcmp(buf, "\x7f""ELF", 4) == 0) return "application/x-executable";
    if (n >= 8 && memcmp(buf, "\x89PNG\r\n\x1a\n", 8) == 0) return "image/png";
    if (n >= 3 && buf[0] == 0xff && buf[1] == 0xd8 && buf[2] == 0xff) return "image/jpeg";
    if (n >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WEBP", 4) == 0) return "image/webp";
    if (n >= 5 && memcmp(buf, "%PDF-", 5) == 0) return "application/pdf";
    if (n >= 4 && memcmp(buf, "PK\x03\x04", 4) == 0) return "application/zip";
    if (n >= 2 && buf[0] == 0x1f && buf[1] == 0x8b) return "application/gzip";
    if (n >= 4 && buf[0] == 0x28 && buf[1] == 0xb5 && buf[2] == 0x2f && buf[3] == 0xfd) return "application/zstd";
    if (n >= 2 && buf[0] == '#' && buf[1] == '!') return "application/x-shellscript";

    int printable = 0;
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == 0) return "application/octet-stream";
        if (buf[i] == '\t' || buf[i] == '\n' || buf[i] == '\r' || buf[i] >= 0x20) printable++;
    }
    return (printable * 10 >= n * 9) ? "text/plain" : "application/octet-stream";
}

const char *mime_detect(MimeDB *mdb, const char *full_path, const char *basename, bool allow_sniff) {
    if (!mdb || !basename) return "application/octet-stream";
    /* Check compound extension first (e.g. tar.gz, tar.zst, tar.xz) */
    const char *dot1 = strrchr(basename, '.');
    if (dot1 && dot1 > basename && dot1[1] != '\0') {
        /* Look for preceding dot */
        const char *p = dot1 - 1;
        while (p > basename && *p != '.') p--;
        if (*p == '.' && p > basename) {
            const char *m2 = lookup_ext(mdb, p + 1);
            if (m2) return m2;
        }
        const char *m1 = lookup_ext(mdb, dot1 + 1);
        if (m1) return m1;
    }
    if (allow_sniff && full_path) {
        const char *sm = sniff_magic(full_path);
        if (sm) return sm;
    }
    return "application/octet-stream";
}

static bool has_desktop_id(MimeDB *mdb, const char *id) {
    for (size_t i = 0; i < mdb->app_count; i++) {
        if (strcmp(mdb->apps[i].app.desktop_id, id) == 0) return true;
    }
    return false;
}

static void parse_desktop_file(MimeDB *mdb, const char *filepath, const char *id) {
    if (has_desktop_id(mdb, id)) return;
    FILE *f = fopen(filepath, "r");
    if (!f) return;

    bool in_entry = false, hidden = false, no_display = false, terminal = false;
    char name[128] = {0}, exec[512] = {0}, mimes[2048] = {0};
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (line[0] == '[') {
            if (strcmp(line, "[Desktop Entry]") == 0) in_entry = true;
            else if (in_entry) break;
            continue;
        }
        if (!in_entry) continue;
        if (strncmp(line, "Hidden=true", 11) == 0) hidden = true;
        else if (strncmp(line, "NoDisplay=true", 14) == 0) no_display = true;
        else if (strncmp(line, "Terminal=true", 13) == 0) terminal = true;
        else if (strncmp(line, "Name=", 5) == 0 && !name[0]) snprintf(name, sizeof(name), "%.127s", line + 5);
        else if (strncmp(line, "Exec=", 5) == 0 && !exec[0]) snprintf(exec, sizeof(exec), "%.511s", line + 5);
        else if (strncmp(line, "MimeType=", 9) == 0) snprintf(mimes, sizeof(mimes), "%.2047s", line + 9);
    }
    fclose(f);
    if (hidden || !name[0] || !exec[0]) return;

    if (mdb->app_count == mdb->app_cap) {
        size_t ncap = mdb->app_cap ? mdb->app_cap * 2 : 64;
        DesktopEntry *na = realloc(mdb->apps, ncap * sizeof(*na));
        if (!na) return;
        mdb->apps = na;
        mdb->app_cap = ncap;
    }
    DesktopEntry *de = &mdb->apps[mdb->app_count++];
    memset(de, 0, sizeof(*de));
    snprintf(de->app.desktop_id, sizeof(de->app.desktop_id), "%.127s", id);
    snprintf(de->app.name, sizeof(de->app.name), "%s", name);
    snprintf(de->app.exec, sizeof(de->app.exec), "%s", exec);
    de->app.terminal = terminal;
    de->mimes = mimes[0] ? strdup(mimes) : NULL;
    de->no_display = no_display;
}

static void scan_desktop_dir(MimeDB *mdb, const char *dir_path) {
    DIR *d = opendir(dir_path);
    if (!d) return;
    struct dirent *ent;
    while ((ent = readdir(d)) != NULL) {
        size_t len = strlen(ent->d_name);
        if (len < 9 || strcmp(ent->d_name + len - 8, ".desktop") != 0) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%.3800s/%s", dir_path, ent->d_name);
        parse_desktop_file(mdb, full, ent->d_name);
    }
    closedir(d);
}

static void ensure_apps_loaded(MimeDB *mdb) {
    if (mdb->apps_loaded) return;
    mdb->apps_loaded = true;
    const char *home = getenv("HOME");
    if (home) {
        char udir[PATH_MAX];
        snprintf(udir, sizeof(udir), "%s/.local/share/applications", home);
        scan_desktop_dir(mdb, udir);
    }
    scan_desktop_dir(mdb, "/usr/local/share/applications");
    scan_desktop_dir(mdb, "/usr/share/applications");
}

static const DesktopApp *find_app_by_id(MimeDB *mdb, const char *id) {
    for (size_t i = 0; i < mdb->app_count; i++) {
        if (strcmp(mdb->apps[i].app.desktop_id, id) == 0) return &mdb->apps[i].app;
    }
    return NULL;
}

static bool mime_list_has(const char *mimes, const char *target) {
    if (!mimes || !target) return false;
    size_t tl = strlen(target);
    const char *p = mimes;
    while (*p) {
        const char *semi = strchr(p, ';');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        if (len == tl && strncmp(p, target, len) == 0) return true;
        if (!semi) break;
        p = semi + 1;
    }
    return false;
}

static void push_unique_app(DesktopApp *out, int *cnt, int max_apps, const DesktopApp *a) {
    if (!a || *cnt >= max_apps) return;
    for (int i = 0; i < *cnt; i++) {
        if (strcmp(out[i].desktop_id, a->desktop_id) == 0) return;
        if (strcasecmp(out[i].name, a->name) == 0 && strcmp(out[i].exec, a->exec) == 0) return;
    }
    out[(*cnt)++] = *a;
}

static void collect_mimeapps_section(MimeDB *mdb, const char *file, const char *section,
                                     const char *mime, DesktopApp *out, int *cnt, int max_apps) {
    FILE *f = fopen(file, "r");
    if (!f) return;
    char line[1024];
    bool in_sec = false;
    size_t ml = strlen(mime);
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (line[0] == '[') {
            in_sec = (strcmp(line, section) == 0);
            continue;
        }
        if (!in_sec) continue;
        if (strncmp(line, mime, ml) == 0 && line[ml] == '=') {
            char *p = line + ml + 1;
            while (*p) {
                char *semi = strchr(p, ';');
                if (semi) *semi = '\0';
                if (*p) push_unique_app(out, cnt, max_apps, find_app_by_id(mdb, p));
                if (!semi) break;
                p = semi + 1;
            }
        }
    }
    fclose(f);
}

int mime_apps_for_type(MimeDB *mdb, const char *mime, DesktopApp *out, int max_apps) {
    if (!mdb || !mime || !*mime || max_apps <= 0) return 0;
    ensure_apps_loaded(mdb);
    int cnt = 0;
    const char *home = getenv("HOME");
    char mlist[PATH_MAX] = {0};
    if (home) snprintf(mlist, sizeof(mlist), "%s/.config/mimeapps.list", home);

    /* 1. User Default Applications */
    if (mlist[0]) collect_mimeapps_section(mdb, mlist, "[Default Applications]", mime, out, &cnt, max_apps);
    /* 2. User Added Associations */
    if (mlist[0]) collect_mimeapps_section(mdb, mlist, "[Added Associations]", mime, out, &cnt, max_apps);
    /* 3. Exact MimeType matches from installed .desktop entries (prefer visible entries first) */
    for (size_t i = 0; i < mdb->app_count && cnt < max_apps; i++) {
        if (!mdb->apps[i].no_display && mime_list_has(mdb->apps[i].mimes, mime)) {
            push_unique_app(out, &cnt, max_apps, &mdb->apps[i].app);
        }
    }
    for (size_t i = 0; i < mdb->app_count && cnt < max_apps; i++) {
        if (mdb->apps[i].no_display && mime_list_has(mdb->apps[i].mimes, mime)) {
            push_unique_app(out, &cnt, max_apps, &mdb->apps[i].app);
        }
    }
    /* 4. Fallback text/plain for any text/... MIME */
    if (strncmp(mime, "text/", 5) == 0 && strcmp(mime, "text/plain") != 0) {
        if (mlist[0]) collect_mimeapps_section(mdb, mlist, "[Default Applications]", "text/plain", out, &cnt, max_apps);
        if (mlist[0]) collect_mimeapps_section(mdb, mlist, "[Added Associations]", "text/plain", out, &cnt, max_apps);
    }
    return cnt;
}

bool mime_default_app(MimeDB *mdb, const char *mime, DesktopApp *out) {
    if (!mdb || !mime || !*mime || !out) return false;
    DesktopApp tmp[1];
    if (mime_apps_for_type(mdb, mime, tmp, 1) > 0) {
        *out = tmp[0];
        return true;
    }
    return false;
}

static bool ci_substr(const char *hay, const char *needle) {
    if (!needle || !*needle) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

static int cmp_desktop_app(const void *a, const void *b) {
    const DesktopApp *da = a, *db = b;
    return strcasecmp(da->name, db->name);
}

int mime_all_apps(MimeDB *mdb, const char *query, DesktopApp *out, int max_apps) {
    if (!mdb || !out || max_apps <= 0) return 0;
    ensure_apps_loaded(mdb);
    int cnt = 0;
    for (size_t i = 0; i < mdb->app_count && cnt < max_apps; i++) {
        if (mdb->apps[i].no_display) continue;
        const DesktopApp *a = &mdb->apps[i].app;
        if (!query || !*query || ci_substr(a->name, query) || ci_substr(a->desktop_id, query) ||
            ci_substr(a->exec, query)) {
            push_unique_app(out, &cnt, max_apps, a);
        }
    }
    if (cnt > 1) qsort(out, (size_t)cnt, sizeof(DesktopApp), cmp_desktop_app);
    return cnt;
}

/* Updates ~/.config/mimeapps.list preserving any symlink (e.g. to dotfiles). */
bool mime_set_default(MimeDB *mdb, const char *mime, const char *desktop_id) {
    (void)mdb;
    if (!mime || !*mime || !desktop_id || !*desktop_id) return false;
    const char *home = getenv("HOME");
    if (!home) return false;

    char link_path[PATH_MAX], target_path[PATH_MAX];
    snprintf(link_path, sizeof(link_path), "%.3900s/.config/mimeapps.list", home);
    if (realpath(link_path, target_path) == NULL) {
        char cfg[PATH_MAX];
        snprintf(cfg, sizeof(cfg), "%.3900s/.config", home);
        mkdir(cfg, 0755);
        snprintf(target_path, sizeof(target_path), "%s", link_path);
    }

    char *lines[1024];
    int nlines = 0;
    FILE *f = fopen(target_path, "r");
    if (f) {
        char buf[1024];
        while (nlines < 1020 && fgets(buf, sizeof(buf), f)) {
            size_t l = strlen(buf);
            while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r')) buf[--l] = '\0';
            lines[nlines++] = strdup(buf);
        }
        fclose(f);
    }

    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%.3950s.tmp.%d", target_path, (int)getpid());
    FILE *out = fopen(tmp, "w");
    if (!out) {
        for (int i = 0; i < nlines; i++) free(lines[i]);
        return false;
    }

    size_t ml = strlen(mime);
    bool has_def_sec = false, wrote_def = false;
    bool has_add_sec = false, wrote_add = false;
    int sec = 0; /* 0=other, 1=Default, 2=Added */

    for (int i = 0; i < nlines; i++) {
        const char *ln = lines[i];
        if (ln[0] == '[') {
            if (sec == 1 && !wrote_def) {
                fprintf(out, "%s=%s\n", mime, desktop_id);
                wrote_def = true;
            } else if (sec == 2 && !wrote_add) {
                fprintf(out, "%s=%s;\n", mime, desktop_id);
                wrote_add = true;
            }
            if (strcmp(ln, "[Default Applications]") == 0) { sec = 1; has_def_sec = true; }
            else if (strcmp(ln, "[Added Associations]") == 0) { sec = 2; has_add_sec = true; }
            else sec = 0;
            fprintf(out, "%s\n", ln);
            continue;
        }
        if (sec == 1 && strncmp(ln, mime, ml) == 0 && ln[ml] == '=') {
            if (!wrote_def) {
                fprintf(out, "%s=%s\n", mime, desktop_id);
                wrote_def = true;
            }
            continue;
        }
        if (sec == 2 && strncmp(ln, mime, ml) == 0 && ln[ml] == '=') {
            if (!wrote_add) {
                const char *rest = ln + ml + 1;
                if (strstr(rest, desktop_id)) {
                    fprintf(out, "%s\n", ln);
                } else {
                    fprintf(out, "%s=%s;%s\n", mime, desktop_id, rest);
                }
                wrote_add = true;
            }
            continue;
        }
        fprintf(out, "%s\n", ln);
    }

    if (sec == 1 && !wrote_def) {
        fprintf(out, "%s=%s\n", mime, desktop_id);
        wrote_def = true;
    } else if (sec == 2 && !wrote_add) {
        fprintf(out, "%s=%s;\n", mime, desktop_id);
        wrote_add = true;
    }
    if (!has_def_sec) {
        fprintf(out, "\n[Default Applications]\n%s=%s\n", mime, desktop_id);
    }
    if (!has_add_sec) {
        fprintf(out, "\n[Added Associations]\n%s=%s;\n", mime, desktop_id);
    }

    fclose(out);
    for (int i = 0; i < nlines; i++) free(lines[i]);
    if (rename(tmp, target_path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static void spawn_argv(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
}

bool mime_launch_app(const DesktopApp *app, const char **paths, int count) {
    if (!app || !app->exec[0]) return false;

    char *argv[128];
    char storage[2048];
    size_t spos = 0;
    int argc = 0;

    if (app->terminal) {
        argv[argc++] = "foot";
        argv[argc++] = "-e";
    }

    bool inserted_files = false;
    const char *p = app->exec;
    while (*p && argc < 110) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        char tok[512];
        size_t ti = 0;
        bool in_sq = false, in_dq = false;
        while (*p && (in_sq || in_dq || !isspace((unsigned char)*p))) {
            if (*p == '\'' && !in_dq) { in_sq = !in_sq; p++; continue; }
            if (*p == '"' && !in_sq)  { in_dq = !in_dq; p++; continue; }
            if (*p == '\\' && !in_sq && p[1]) p++;
            if (ti + 1 < sizeof(tok)) tok[ti++] = *p;
            p++;
        }
        tok[ti] = '\0';

        if (strcmp(tok, "%f") == 0 || strcmp(tok, "%u") == 0) {
            if (count > 0 && argc < 120) argv[argc++] = (char *)paths[0];
            inserted_files = true;
            continue;
        }
        if (strcmp(tok, "%F") == 0 || strcmp(tok, "%U") == 0) {
            for (int i = 0; i < count && argc < 120; i++) argv[argc++] = (char *)paths[i];
            inserted_files = true;
            continue;
        }
        if (tok[0] == '%' && tok[1] != '\0' && tok[2] == '\0') {
            /* Strip deprecated/icon/caption field codes (%i, %c, %k, etc.) */
            continue;
        }
        size_t tl = strlen(tok) + 1;
        if (spos + tl < sizeof(storage)) {
            memcpy(storage + spos, tok, tl);
            argv[argc++] = storage + spos;
            spos += tl;
        }
    }
    if (!inserted_files) {
        for (int i = 0; i < count && argc < 126; i++) argv[argc++] = (char *)paths[i];
    }
    argv[argc] = NULL;
    if (argc == 0) return false;

    spawn_argv(argv);
    return true;
}

bool mime_open_file(MimeDB *mdb, const char *path, const char *mime) {
    if (!path || !*path) return false;
    const char *m = mime;
    if (!m || !*m || strcmp(m, "application/octet-stream") == 0) {
        const char *base = strrchr(path, '/');
        m = mime_detect(mdb, path, base ? base + 1 : path, true);
    }
    DesktopApp apps[4];
    int n = mime_apps_for_type(mdb, m, apps, 4);
    if (n > 0) {
        const char *plist[1] = { path };
        return mime_launch_app(&apps[0], plist, 1);
    }
    char *argv[] = { "xdg-open", (char *)path, NULL };
    spawn_argv(argv);
    return true;
}

void mime_open_terminal(const char *dir_path) {
    const char *dir = (dir_path && *dir_path) ? dir_path : getenv("HOME");
    if (!dir) dir = "/";
    char *argv[] = { "foot", "-D", (char *)dir, NULL };
    spawn_argv(argv);
}

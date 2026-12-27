#define _GNU_SOURCE
#include "icons.h"
#include <dirent.h>
#include <errno.h>
#include <librsvg/rsvg.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define ICON_MAX_ENTRIES 256
#define ICON_CACHE_MAGIC 0x574C4649u /* WLFI */

typedef struct {
    char key[160];
    int px;
    cairo_surface_t *surf;
} IconEntry;

struct IconCache {
    char cache_dir[PATH_MAX];
    IconEntry entries[ICON_MAX_ENTRIES];
    int count;
};

static uint64_t fnv1a_str(const char *s) {
    uint64_t h = 14695981039346656037ULL;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ULL;
    }
    return h;
}

static void mkdir_p(const char *path) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

IconCache *icons_create(void) {
    IconCache *ic = calloc(1, sizeof(*ic));
    if (!ic) return NULL;
    const char *home = getenv("HOME");
    if (home) {
        snprintf(ic->cache_dir, sizeof(ic->cache_dir), "%s/.cache/wlfm/icons", home);
        mkdir_p(ic->cache_dir);
    }
    return ic;
}

void icons_destroy(IconCache *ic) {
    if (!ic) return;
    for (int i = 0; i < ic->count; i++) {
        if (ic->entries[i].surf) cairo_surface_destroy(ic->entries[i].surf);
    }
    free(ic);
}

static bool find_svg_in_theme(const char *theme_root, const char *name, char *out, size_t out_sz) {
    static const char *subdirs[] = {
        "scalable/places",
        "scalable/mimetypes",
        "scalable/apps",
        "scalable/devices",
        "scalable/status",
        "32/places",
        "32/devices",
        "32/status",
        "places/64",
        "places/48",
        "places/32",
        "mimetypes/64",
        "mimetypes/48",
        "mimetypes/32",
        "devices/64",
        "status/64",
    };
    const char *prefixes[] = { "", "default-", "pink-" };
    for (size_t p = 0; p < 3; p++) {
        for (size_t i = 0; i < sizeof(subdirs) / sizeof(subdirs[0]); i++) {
            snprintf(out, out_sz, "%s/%s/%s%s.svg", theme_root, subdirs[i], prefixes[p], name);
            if (access(out, R_OK) == 0) return true;
        }
    }
    return false;
}

static bool resolve_icon_svg(const char *name, char *out, size_t out_sz) {
    static const char *themes[] = {
        "/usr/share/icons/Tela-circle-pink-dark",
        "/usr/share/icons/Tela-circle-pink",
        "/usr/share/icons/breeze-dark",
        "/usr/share/icons/breeze",
        "/usr/share/icons/Adwaita",
    };

    /* Exact match across themes */
    for (size_t t = 0; t < sizeof(themes) / sizeof(themes[0]); t++) {
        if (find_svg_in_theme(themes[t], name, out, out_sz)) return true;
    }

    /* MIME fallback: "text-x-csrc" -> "text-x-generic", "image-png" -> "image-x-generic" */
    const char *dash = strchr(name, '-');
    if (dash) {
        char gen[128];
        size_t prefix = (size_t)(dash - name);
        if (prefix < 40) {
            snprintf(gen, sizeof(gen), "%.*s-x-generic", (int)prefix, name);
            for (size_t t = 0; t < sizeof(themes) / sizeof(themes[0]); t++) {
                if (find_svg_in_theme(themes[t], gen, out, out_sz)) return true;
            }
        }
    }

    /* Final generic file fallback */
    const char *fallbacks[] = { "text-x-generic", "application-octet-stream", "unknown", "folder" };
    for (size_t f = 0; f < sizeof(fallbacks) / sizeof(fallbacks[0]); f++) {
        for (size_t t = 0; t < sizeof(themes) / sizeof(themes[0]); t++) {
            if (find_svg_in_theme(themes[t], fallbacks[f], out, out_sz)) return true;
        }
    }
    return false;
}

static cairo_surface_t *load_cached_raw(const char *cache_path, int px) {
    FILE *f = fopen(cache_path, "rb");
    if (!f) return NULL;
    uint32_t hdr[3];
    if (fread(hdr, sizeof(uint32_t), 3, f) != 3 || hdr[0] != ICON_CACHE_MAGIC ||
        (int)hdr[1] != px || (int)hdr[2] != px) {
        fclose(f);
        return NULL;
    }
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        fclose(f);
        return NULL;
    }
    int stride = cairo_image_surface_get_stride(surf);
    unsigned char *data = cairo_image_surface_get_data(surf);
    bool ok = (fread(data, 1, (size_t)stride * (size_t)px, f) == (size_t)stride * (size_t)px);
    fclose(f);
    if (!ok) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_surface_mark_dirty(surf);
    return surf;
}

static void save_cached_raw(const char *cache_path, cairo_surface_t *surf, int px) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%.3950s.tmp.%d", cache_path, (int)getpid());
    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    cairo_surface_flush(surf);
    uint32_t hdr[3] = { ICON_CACHE_MAGIC, (uint32_t)px, (uint32_t)px };
    int stride = cairo_image_surface_get_stride(surf);
    unsigned char *data = cairo_image_surface_get_data(surf);
    bool ok = (fwrite(hdr, sizeof(uint32_t), 3, f) == 3 &&
               fwrite(data, 1, (size_t)stride * (size_t)px, f) == (size_t)stride * (size_t)px);
    fclose(f);
    if (ok) rename(tmp, cache_path);
    else unlink(tmp);
}

static cairo_surface_t *rasterize_svg(const char *svg_path, int px) {
    GError *err = NULL;
    RsvgHandle *handle = rsvg_handle_new_from_file(svg_path, &err);
    if (!handle) {
        if (err) g_error_free(err);
        return NULL;
    }
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, px, px);
    cairo_t *cr = cairo_create(surf);
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    RsvgRectangle vp = { 0.0, 0.0, (double)px, (double)px };
    gboolean ok = rsvg_handle_render_document(handle, cr, &vp, &err);
    if (err) g_error_free(err);
    cairo_destroy(cr);
    g_object_unref(handle);
    if (!ok) {
        cairo_surface_destroy(surf);
        return NULL;
    }
    cairo_surface_mark_dirty(surf);
    return surf;
}

cairo_surface_t *icons_get(IconCache *ic, const char *icon_name, int px) {
    if (!ic || !icon_name || !*icon_name || px <= 0) return NULL;
    for (int i = 0; i < ic->count; i++) {
        if (ic->entries[i].px == px && strcmp(ic->entries[i].key, icon_name) == 0) {
            return ic->entries[i].surf;
        }
    }

    char cache_path[PATH_MAX] = {0};
    cairo_surface_t *surf = NULL;
    if (ic->cache_dir[0]) {
        uint64_t h = fnv1a_str(icon_name);
        int n = snprintf(cache_path, sizeof(cache_path), "%.3900s/%016llx_%d_v2.raw",
                         ic->cache_dir, (unsigned long long)h, px);
        if (n > 0 && (size_t)n < sizeof(cache_path)) {
            surf = load_cached_raw(cache_path, px);
        } else {
            cache_path[0] = '\0';
        }
    }

    if (!surf) {
        char svg_path[PATH_MAX];
        if (resolve_icon_svg(icon_name, svg_path, sizeof(svg_path))) {
            surf = rasterize_svg(svg_path, px);
            if (surf && cache_path[0]) save_cached_raw(cache_path, surf, px);
        }
    }

    if (!surf) return NULL;

    if (ic->count < ICON_MAX_ENTRIES) {
        IconEntry *e = &ic->entries[ic->count++];
        snprintf(e->key, sizeof(e->key), "%s", icon_name);
        e->px = px;
        e->surf = surf;
        return e->surf;
    }
    /* Evict oldest entry when full */
    if (ic->entries[0].surf) cairo_surface_destroy(ic->entries[0].surf);
    memmove(&ic->entries[0], &ic->entries[1], sizeof(IconEntry) * (ICON_MAX_ENTRIES - 1));
    IconEntry *e = &ic->entries[ICON_MAX_ENTRIES - 1];
    snprintf(e->key, sizeof(e->key), "%s", icon_name);
    e->px = px;
    e->surf = surf;
    return e->surf;
}

const char *icons_name_for_dir(const char *full_path, const char *basename) {
    const char *home = getenv("HOME");
    if (home && full_path) {
        size_t hl = strlen(home);
        if (strncmp(full_path, home, hl) == 0 && full_path[hl] == '/') {
            const char *sub = full_path + hl + 1;
            if (strcmp(sub, "Desktop") == 0)   return "user-desktop";
            if (strcmp(sub, "Documents") == 0) return "folder-documents";
            if (strcmp(sub, "Downloads") == 0) return "folder-download";
            if (strcmp(sub, "Music") == 0)     return "folder-music";
            if (strcmp(sub, "Pictures") == 0)  return "folder-pictures";
            if (strcmp(sub, "Videos") == 0)    return "folder-video";
            if (strcmp(sub, "Public") == 0)    return "folder-publicshare";
            if (strcmp(sub, "Templates") == 0) return "folder-templates";
            if (strcmp(sub, "Games") == 0)     return "folder-games";
            if (strcmp(sub, "Projects") == 0)  return "folder-build";
        }
    }
    if (basename) {
        if (strcmp(basename, ".git") == 0) return "folder-git";
    }
    return "folder";
}

const char *icons_name_for_mime(const char *mime, const char *basename, bool is_exec) {
    static char buf[128];
    if (mime && *mime) {
        if (strcmp(mime, "application/pdf") == 0) return "application-pdf";
        if (strcmp(mime, "application/zip") == 0 || strcmp(mime, "application/x-tar") == 0 ||
            strcmp(mime, "application/gzip") == 0 || strcmp(mime, "application/zstd") == 0 ||
            strcmp(mime, "application/x-xz") == 0 || strcmp(mime, "application/x-bzip2") == 0 ||
            strcmp(mime, "application/x-7z-compressed") == 0 ||
            strcmp(mime, "application/vnd.rar") == 0 || strcmp(mime, "application/x-rar") == 0 ||
            strcmp(mime, "application/x-cd-image") == 0 || strstr(mime, "compressed-tar") != NULL) {
            return "application-archive";
        }
        if (strncmp(mime, "image/", 6) == 0) return "image-x-generic";
        if (strncmp(mime, "video/", 6) == 0) return "video-x-generic";
        if (strncmp(mime, "audio/", 6) == 0) return "audio-x-generic";
        if (strcmp(mime, "text/x-csrc") == 0 || strcmp(mime, "text/x-chdr") == 0) return "text-x-csrc";
        if (strcmp(mime, "text/x-python") == 0) return "text-x-python";
        if (strcmp(mime, "application/x-shellscript") == 0) return "application-x-shellscript";
        if (strcmp(mime, "application/json") == 0) return "application-json";
        if (strcmp(mime, "text/markdown") == 0) return "text-markdown";
        if (strcmp(mime, "text/html") == 0) return "text-html";
        if (strncmp(mime, "text/", 5) == 0) return "text-x-generic";

        /* Convert '/' -> '-' */
        size_t i = 0;
        for (; mime[i] && i + 1 < sizeof(buf); i++) {
            buf[i] = (mime[i] == '/') ? '-' : mime[i];
        }
        buf[i] = '\0';
        return buf;
    }
    (void)basename;
    if (is_exec) return "application-x-executable";
    return "text-x-generic";
}

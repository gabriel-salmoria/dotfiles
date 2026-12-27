#define _GNU_SOURCE
#include "places.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static VecGlyph glyph_for_icon(const char *icon, const char *path) {
    if (icon) {
        if (strstr(icon, "home")) return GLYPH_HOME;
        if (strstr(icon, "desktop")) return GLYPH_DESKTOP;
        if (strstr(icon, "document")) return GLYPH_DOCUMENTS;
        if (strstr(icon, "download")) return GLYPH_DOWNLOADS;
        if (strstr(icon, "music")) return GLYPH_MUSIC;
        if (strstr(icon, "picture")) return GLYPH_PICTURES;
        if (strstr(icon, "video")) return GLYPH_VIDEOS;
        if (strstr(icon, "game")) return GLYPH_GAMES;
        if (strstr(icon, "trash")) return GLYPH_TRASH;
    }
    if (path) {
        const char *b = strrchr(path, '/');
        b = b ? b + 1 : path;
        if (strcasecmp(b, "Desktop") == 0) return GLYPH_DESKTOP;
        if (strcasecmp(b, "Documents") == 0) return GLYPH_DOCUMENTS;
        if (strcasecmp(b, "Downloads") == 0) return GLYPH_DOWNLOADS;
        if (strcasecmp(b, "Music") == 0) return GLYPH_MUSIC;
        if (strcasecmp(b, "Pictures") == 0) return GLYPH_PICTURES;
        if (strcasecmp(b, "Videos") == 0) return GLYPH_VIDEOS;
        if (strcasecmp(b, "Games") == 0) return GLYPH_GAMES;
    }
    return GLYPH_FOLDER;
}

static void percent_decode(const char *src, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
            char hex[3] = { src[i + 1], src[i + 2], '\0' };
            dst[j++] = (char)strtol(hex, NULL, 16);
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static void xml_unescape(char *s) {
    char *r = s, *w = s;
    while (*r) {
        if (strncmp(r, "&amp;", 5) == 0)  { *w++ = '&';  r += 5; }
        else if (strncmp(r, "&lt;", 4) == 0)   { *w++ = '<';  r += 4; }
        else if (strncmp(r, "&gt;", 4) == 0)   { *w++ = '>';  r += 4; }
        else if (strncmp(r, "&quot;", 6) == 0) { *w++ = '"';  r += 6; }
        else if (strncmp(r, "&apos;", 6) == 0) { *w++ = '\''; r += 6; }
        else *w++ = *r++;
    }
    *w = '\0';
}

static void push_place(PlaceList *pl, const char *title, const char *path,
                       VecGlyph g, bool is_trash, bool user_bm) {
    if (pl->count >= MAX_PLACES) return;
    for (int i = 0; i < pl->count; i++) {
        if (is_trash && pl->items[i].is_trash) return;
        if (!is_trash && !pl->items[i].is_trash && strcmp(pl->items[i].path, path) == 0) return;
    }
    PlaceItem *it = &pl->items[pl->count++];
    memset(it, 0, sizeof(*it));
    snprintf(it->title, sizeof(it->title), "%s", title);
    snprintf(it->path, sizeof(it->path), "%s", path);
    it->glyph = g;
    it->is_trash = is_trash;
    it->is_user_bookmark = user_bm;
}

static void load_defaults(PlaceList *pl) {
    const char *home = getenv("HOME");
    if (!home) home = "/";
    push_place(pl, "Home", home, GLYPH_HOME, false, false);
    const struct { const char *name; VecGlyph g; } dirs[] = {
        { "Desktop",   GLYPH_DESKTOP },
        { "Documents", GLYPH_DOCUMENTS },
        { "Downloads", GLYPH_DOWNLOADS },
        { "Music",     GLYPH_MUSIC },
        { "Pictures",  GLYPH_PICTURES },
        { "Videos",    GLYPH_VIDEOS },
        { "Games",     GLYPH_GAMES },
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        char p[PATH_MAX];
        snprintf(p, sizeof(p), "%.3900s/%s", home, dirs[i].name);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            push_place(pl, dirs[i].name, p, dirs[i].g, false, false);
        }
    }
    push_place(pl, "Trash", "trash:/", GLYPH_TRASH, true, false);
}

void places_load(PlaceList *pl) {
    memset(pl, 0, sizeof(*pl));
    const char *home = getenv("HOME");
    if (!home) {
        load_defaults(pl);
        return;
    }
    char xbel[PATH_MAX];
    snprintf(xbel, sizeof(xbel), "%s/.local/share/user-places.xbel", home);
    FILE *f = fopen(xbel, "r");
    if (!f) {
        load_defaults(pl);
        return;
    }

    fseek(f, 0, SEEK_END);
    long fsz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (fsz <= 0 || fsz > 1024 * 1024) {
        fclose(f);
        load_defaults(pl);
        return;
    }
    char *buf = malloc((size_t)fsz + 1);
    if (!buf) {
        fclose(f);
        load_defaults(pl);
        return;
    }
    size_t nr = fread(buf, 1, (size_t)fsz, f);
    buf[nr] = '\0';
    fclose(f);

    const char *p = buf;
    while ((p = strstr(p, "<bookmark ")) != NULL) {
        const char *end = strstr(p, "</bookmark>");
        if (!end) break;

        char href[PATH_MAX] = {0}, title[128] = {0}, icon[128] = {0};
        bool is_hidden = false, is_sys = false;

        const char *ha = strstr(p, "href=\"");
        if (ha && ha < end) {
            ha += 6;
            const char *hq = strchr(ha, '"');
            if (hq && hq < end) {
                size_t l = (size_t)(hq - ha);
                if (l >= sizeof(href)) l = sizeof(href) - 1;
                memcpy(href, ha, l);
                href[l] = '\0';
                xml_unescape(href);
            }
        }
        const char *ts = strstr(p, "<title>");
        if (ts && ts < end) {
            ts += 7;
            const char *te = strstr(ts, "</title>");
            if (te && te < end) {
                size_t l = (size_t)(te - ts);
                if (l >= sizeof(title)) l = sizeof(title) - 1;
                memcpy(title, ts, l);
                title[l] = '\0';
                xml_unescape(title);
            }
        }
        const char *ic = strstr(p, "name=\"");
        if (ic && ic < end) {
            ic += 6;
            const char *iq = strchr(ic, '"');
            if (iq && iq < end) {
                size_t l = (size_t)(iq - ic);
                if (l >= sizeof(icon)) l = sizeof(icon) - 1;
                memcpy(icon, ic, l);
                icon[l] = '\0';
            }
        }
        const char *hd = strstr(p, "<IsHidden>true</IsHidden>");
        if (hd && hd < end) is_hidden = true;
        const char *sy = strstr(p, "<isSystemItem>true</isSystemItem>");
        if (sy && sy < end) is_sys = true;

        if (!is_hidden && href[0]) {
            if (strcmp(href, "trash:/") == 0) {
                push_place(pl, title[0] ? title : "Trash", "trash:/", GLYPH_TRASH, true, false);
            } else if (strncmp(href, "file://", 7) == 0) {
                char decoded[PATH_MAX];
                percent_decode(href + 7, decoded, sizeof(decoded));
                struct stat st;
                if (stat(decoded, &st) == 0 && S_ISDIR(st.st_mode)) {
                    const char *lbl = title[0] ? title : (strrchr(decoded, '/') ? strrchr(decoded, '/') + 1 : decoded);
                    push_place(pl, lbl, decoded, glyph_for_icon(icon, decoded), false, !is_sys);
                }
            }
        }
        p = end + 11;
    }

    free(buf);
    if (pl->count == 0) {
        load_defaults(pl);
    } else {
        /* Guarantee Trash is present */
        bool has_trash = false;
        for (int i = 0; i < pl->count; i++) if (pl->items[i].is_trash) has_trash = true;
        if (!has_trash) push_place(pl, "Trash", "trash:/", GLYPH_TRASH, true, false);
    }
}

static void fputs_xml_escaped(FILE *f, const char *s) {
    for (; *s; s++) {
        if (*s == '&') fputs("&amp;", f);
        else if (*s == '<') fputs("&lt;", f);
        else if (*s == '>') fputs("&gt;", f);
        else if (*s == '"') fputs("&quot;", f);
        else if (*s == '\'') fputs("&apos;", f);
        else fputc(*s, f);
    }
}

static void fputs_uri_escaped(FILE *f, const char *path) {
    static const char hex[] = "0123456789ABCDEF";
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        unsigned char c = *p;
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            fputc((int)c, f);
        } else {
            fputc('%', f);
            fputc(hex[(c >> 4) & 0xf], f);
            fputc(hex[c & 0xf], f);
        }
    }
}

static bool places_save_xbel(const PlaceList *pl) {
    const char *home = getenv("HOME");
    if (!home) return false;
    char dir[PATH_MAX], path[PATH_MAX], tmp[PATH_MAX];
    snprintf(dir, sizeof(dir), "%.3800s/.local", home);
    mkdir(dir, 0755);
    snprintf(dir, sizeof(dir), "%.3800s/.local/share", home);
    mkdir(dir, 0755);
    snprintf(path, sizeof(path), "%.3900s/user-places.xbel", dir);
    snprintf(tmp, sizeof(tmp), "%.3950s.tmp.%d", path, (int)getpid());

    FILE *f = fopen(tmp, "w");
    if (!f) return false;
    fprintf(f, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<!DOCTYPE xbel>\n"
               "<xbel xmlns:bookmark=\"http://www.freedesktop.org/standards/desktop-bookmarks\" "
               "xmlns:kdepriv=\"http://www.kde.org/kdepriv\">\n");
    for (int i = 0; i < pl->count; i++) {
        const PlaceItem *it = &pl->items[i];
        const char *ic = "inode-directory";
        if (it->glyph == GLYPH_HOME) ic = "user-home";
        else if (it->glyph == GLYPH_DESKTOP) ic = "user-desktop";
        else if (it->glyph == GLYPH_DOCUMENTS) ic = "folder-documents";
        else if (it->glyph == GLYPH_DOWNLOADS) ic = "folder-downloads";
        else if (it->glyph == GLYPH_MUSIC) ic = "folder-music";
        else if (it->glyph == GLYPH_PICTURES) ic = "folder-pictures";
        else if (it->glyph == GLYPH_VIDEOS) ic = "folder-videos";
        else if (it->glyph == GLYPH_GAMES) ic = "folder-games";
        else if (it->is_trash) ic = "user-trash";

        if (it->is_trash) {
            fputs(" <bookmark href=\"trash:/\">\n", f);
        } else {
            fputs(" <bookmark href=\"file://", f);
            fputs_uri_escaped(f, it->path);
            fputs("\">\n", f);
        }
        fputs("  <title>", f);
        fputs_xml_escaped(f, it->title);
        fprintf(f, "</title>\n  <info>\n   <metadata owner=\"http://freedesktop.org\">\n"
                   "    <bookmark:icon name=\"%s\"/>\n   </metadata>\n", ic);
        if (!it->is_user_bookmark) {
            fprintf(f, "   <metadata owner=\"http://www.kde.org\">\n    <isSystemItem>true</isSystemItem>\n   </metadata>\n");
        }
        fprintf(f, "  </info>\n </bookmark>\n");
    }
    fprintf(f, "</xbel>\n");
    fclose(f);
    return rename(tmp, path) == 0;
}

bool places_add_bookmark(PlaceList *pl, const char *dir_path) {
    if (!dir_path || !*dir_path) return false;
    struct stat st;
    if (stat(dir_path, &st) != 0 || !S_ISDIR(st.st_mode)) return false;
    for (int i = 0; i < pl->count; i++) {
        if (!pl->items[i].is_trash && strcmp(pl->items[i].path, dir_path) == 0) return false;
    }
    const char *base = strrchr(dir_path, '/');
    const char *title = (base && base[1]) ? base + 1 : dir_path;
    /* Insert before Trash if present */
    int ins = pl->count;
    if (ins > 0 && pl->items[ins - 1].is_trash) ins--;
    if (pl->count >= MAX_PLACES) return false;
    if (ins < pl->count) {
        memmove(&pl->items[ins + 1], &pl->items[ins], (size_t)(pl->count - ins) * sizeof(PlaceItem));
    }
    PlaceItem *it = &pl->items[ins];
    memset(it, 0, sizeof(*it));
    snprintf(it->title, sizeof(it->title), "%s", title);
    snprintf(it->path, sizeof(it->path), "%s", dir_path);
    it->glyph = glyph_for_icon(NULL, dir_path);
    it->is_user_bookmark = true;
    pl->count++;
    places_save_xbel(pl);
    return true;
}

bool places_remove_bookmark(PlaceList *pl, int idx) {
    if (idx < 0 || idx >= pl->count) return false;
    if (pl->items[idx].is_trash || !pl->items[idx].is_user_bookmark) return false;
    memmove(&pl->items[idx], &pl->items[idx + 1], (size_t)(pl->count - idx - 1) * sizeof(PlaceItem));
    pl->count--;
    places_save_xbel(pl);
    return true;
}

#define _GNU_SOURCE
#include "arc.h"
#include "icons.h"
#include "mime.h"
#include <archive.h>
#include <archive_entry.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    char path[PATH_MAX]; /* normalized, no leading/trailing '/' */
    off_t size;
    time_t mtime;
    mode_t mode;
    bool is_dir;
    bool is_encrypted;
} ArcNode;

struct ArcArchive {
    char path[PATH_MAX];
    char fmt_tag[24];
    bool writable;
    ArcNode *nodes;
    size_t count;
    size_t cap;
    size_t real_file_count;
    uint64_t total_bytes;
};

static bool has_ext_ci(const char *s, const char *ext) {
    if (!s || !ext) return false;
    size_t sl = strlen(s), el = strlen(ext);
    return sl > el && strcasecmp(s + sl - el, ext) == 0;
}

bool arc_is_archive_path(const char *path, const char *mime) {
    if (path && (has_ext_ci(path, ".zip") || has_ext_ci(path, ".tar") ||
                 has_ext_ci(path, ".tar.gz") || has_ext_ci(path, ".tgz") ||
                 has_ext_ci(path, ".tar.zst") || has_ext_ci(path, ".tzst") ||
                 has_ext_ci(path, ".tar.xz") || has_ext_ci(path, ".txz") ||
                 has_ext_ci(path, ".tar.bz2") || has_ext_ci(path, ".tbz2") ||
                 has_ext_ci(path, ".7z") || has_ext_ci(path, ".rar") ||
                 has_ext_ci(path, ".iso"))) {
        return true;
    }
    if (mime && (strcmp(mime, "application/zip") == 0 ||
                 strcmp(mime, "application/x-tar") == 0 ||
                 strcmp(mime, "application/x-7z-compressed") == 0 ||
                 strcmp(mime, "application/vnd.rar") == 0 ||
                 strstr(mime, "compressed-tar") != NULL)) {
        return true;
    }
    return false;
}

bool arc_is_writable_path(const char *path) {
    if (!path) return false;
    return has_ext_ci(path, ".zip") || has_ext_ci(path, ".tar") ||
           has_ext_ci(path, ".tar.gz") || has_ext_ci(path, ".tgz") ||
           has_ext_ci(path, ".tar.zst") || has_ext_ci(path, ".tzst") ||
           has_ext_ci(path, ".tar.xz") || has_ext_ci(path, ".txz") ||
           has_ext_ci(path, ".tar.bz2") || has_ext_ci(path, ".tbz2") ||
           has_ext_ci(path, ".7z");
}

static void detect_fmt_tag(const char *path, char *out, size_t out_sz) {
    if (has_ext_ci(path, ".tar.zst") || has_ext_ci(path, ".tzst")) snprintf(out, out_sz, "TAR.ZST");
    else if (has_ext_ci(path, ".tar.gz") || has_ext_ci(path, ".tgz")) snprintf(out, out_sz, "TAR.GZ");
    else if (has_ext_ci(path, ".tar.xz") || has_ext_ci(path, ".txz")) snprintf(out, out_sz, "TAR.XZ");
    else if (has_ext_ci(path, ".tar.bz2") || has_ext_ci(path, ".tbz2")) snprintf(out, out_sz, "TAR.BZ2");
    else if (has_ext_ci(path, ".tar")) snprintf(out, out_sz, "TAR");
    else if (has_ext_ci(path, ".zip")) snprintf(out, out_sz, "ZIP");
    else if (has_ext_ci(path, ".7z")) snprintf(out, out_sz, "7Z");
    else if (has_ext_ci(path, ".rar")) snprintf(out, out_sz, "RAR");
    else if (has_ext_ci(path, ".iso")) snprintf(out, out_sz, "ISO");
    else snprintf(out, out_sz, "ARCHIVE");
}

static bool configure_writer_for_path(struct archive *w, const char *path) {
    if (has_ext_ci(path, ".zip")) {
        return archive_write_set_format_zip(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".7z")) {
        return archive_write_set_format_7zip(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".tar.zst") || has_ext_ci(path, ".tzst")) {
        archive_write_add_filter_zstd(w);
        return archive_write_set_format_pax_restricted(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".tar.gz") || has_ext_ci(path, ".tgz")) {
        archive_write_add_filter_gzip(w);
        return archive_write_set_format_pax_restricted(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".tar.xz") || has_ext_ci(path, ".txz")) {
        archive_write_add_filter_xz(w);
        return archive_write_set_format_pax_restricted(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".tar.bz2") || has_ext_ci(path, ".tbz2")) {
        archive_write_add_filter_bzip2(w);
        return archive_write_set_format_pax_restricted(w) == ARCHIVE_OK;
    }
    if (has_ext_ci(path, ".tar")) {
        return archive_write_set_format_pax_restricted(w) == ARCHIVE_OK;
    }
    return false;
}

static bool normalize_member_path(const char *raw, char *out, size_t out_sz) {
    if (!raw || !*raw) return false;
    while (*raw == '/' || (raw[0] == '.' && raw[1] == '/')) {
        raw += (*raw == '/') ? 1 : 2;
    }
    size_t l = strlen(raw);
    while (l > 0 && raw[l - 1] == '/') l--;
    if (l == 0 || l >= out_sz) return false;
    memcpy(out, raw, l);
    out[l] = '\0';
    if (strcmp(out, ".") == 0 || strcmp(out, "..") == 0 || strstr(out, "/../") ||
        strncmp(out, "../", 3) == 0 || (l >= 3 && strcmp(out + l - 3, "/..") == 0)) {
        return false;
    }
    return true;
}

static bool arc_has_node(const ArcArchive *arc, const char *path) {
    for (size_t i = 0; i < arc->count; i++) {
        if (strcmp(arc->nodes[i].path, path) == 0) return true;
    }
    return false;
}

static bool arc_push_node(ArcArchive *arc, const ArcNode *n) {
    if (arc->count == arc->cap) {
        size_t nc = arc->cap ? arc->cap * 2 : 128;
        ArcNode *nn = realloc(arc->nodes, nc * sizeof(ArcNode));
        if (!nn) return false;
        arc->nodes = nn;
        arc->cap = nc;
    }
    arc->nodes[arc->count++] = *n;
    return true;
}

static void arc_ensure_parent_dirs(ArcArchive *arc, const char *path, time_t mtime) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = strchr(tmp, '/'); p; p = strchr(p + 1, '/')) {
        *p = '\0';
        if (!arc_has_node(arc, tmp)) {
            ArcNode dn;
            memset(&dn, 0, sizeof(dn));
            snprintf(dn.path, sizeof(dn.path), "%s", tmp);
            dn.is_dir = true;
            dn.mode = S_IFDIR | 0755;
            dn.mtime = mtime;
            arc_push_node(arc, &dn);
        }
        *p = '/';
    }
}

ArcArchive *arc_open(const char *arc_path, const char *passphrase,
                     bool *needs_pass, char *err, size_t err_sz) {
    if (needs_pass) *needs_pass = false;
    if (!arc_path || !*arc_path) return NULL;

    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (passphrase && *passphrase) archive_read_add_passphrase(a, passphrase);

    if (archive_read_open_filename(a, arc_path, 65536) != ARCHIVE_OK) {
        if (err && err_sz) snprintf(err, err_sz, "Archive open: %.180s",
                                    archive_error_string(a) ? archive_error_string(a) : "failed");
        archive_read_free(a);
        return NULL;
    }

    ArcArchive *arc = calloc(1, sizeof(*arc));
    if (!arc) { archive_read_free(a); return NULL; }
    snprintf(arc->path, sizeof(arc->path), "%.4095s", arc_path);
    detect_fmt_tag(arc_path, arc->fmt_tag, sizeof(arc->fmt_tag));
    arc->writable = arc_is_writable_path(arc_path);

    struct archive_entry *entry;
    int r;
    while ((r = archive_read_next_header(a, &entry)) == ARCHIVE_OK) {
        const char *raw = archive_entry_pathname(entry);
        char norm[PATH_MAX];
        if (!normalize_member_path(raw, norm, sizeof(norm))) {
            archive_read_data_skip(a);
            continue;
        }
        mode_t mode = archive_entry_mode(entry);
        bool is_dir = S_ISDIR(mode) || (raw && raw[strlen(raw) - 1] == '/');
        time_t mt = archive_entry_mtime(entry);
        off_t sz = (off_t)archive_entry_size(entry);
        bool enc = (archive_entry_is_encrypted(entry) != 0);

        arc_ensure_parent_dirs(arc, norm, mt);

        if (!arc_has_node(arc, norm)) {
            ArcNode n;
            memset(&n, 0, sizeof(n));
            snprintf(n.path, sizeof(n.path), "%s", norm);
            n.size = is_dir ? 0 : sz;
            n.mtime = mt;
            n.mode = mode ? mode : (is_dir ? (S_IFDIR | 0755) : (S_IFREG | 0644));
            n.is_dir = is_dir;
            n.is_encrypted = enc;
            arc_push_node(arc, &n);
            if (!is_dir) {
                arc->real_file_count++;
                if (sz > 0) arc->total_bytes += (uint64_t)sz;
            }
        }
        archive_read_data_skip(a);
    }

    if (r != ARCHIVE_EOF) {
        const char *es = archive_error_string(a);
        if (es && (strstr(es, "Passphrase") || strstr(es, "passphrase") || strstr(es, "encrypted"))) {
            if (needs_pass) *needs_pass = true;
        }
        if (arc->count == 0) {
            if (err && err_sz) snprintf(err, err_sz, "Archive read: %.180s", es ? es : "error");
            archive_read_free(a);
            arc_close(arc);
            return NULL;
        }
    }

    archive_read_free(a);
    return arc;
}

void arc_close(ArcArchive *arc) {
    if (!arc) return;
    free(arc->nodes);
    free(arc);
}

const char *arc_path(const ArcArchive *arc) { return arc ? arc->path : ""; }
const char *arc_format_tag(const ArcArchive *arc) { return arc ? arc->fmt_tag : "ARCHIVE"; }
bool arc_is_writable(const ArcArchive *arc) { return arc && arc->writable; }
size_t arc_total_entries(const ArcArchive *arc) { return arc ? arc->real_file_count : 0; }
uint64_t arc_total_bytes(const ArcArchive *arc) { return arc ? arc->total_bytes : 0; }

void arc_populate_dirlist(const ArcArchive *arc, const char *subpath, DirList *dl, MimeDB *mdb) {
    dirlist_clear_entries(dl);
    if (!arc) return;
    snprintf(dl->path, sizeof(dl->path), "%s", arc->path);
    dl->is_trash = false;
    dl->is_search = false;

    const char *sub = subpath ? subpath : "";
    while (*sub == '/') sub++;
    size_t slen = strlen(sub);
    while (slen > 0 && sub[slen - 1] == '/') slen--;

    for (size_t i = 0; i < arc->count; i++) {
        const ArcNode *n = &arc->nodes[i];
        const char *rel = NULL;
        if (slen == 0) {
            if (strchr(n->path, '/') == NULL) rel = n->path;
        } else {
            if (strncmp(n->path, sub, slen) == 0 && n->path[slen] == '/' &&
                strchr(n->path + slen + 1, '/') == NULL) {
                rel = n->path + slen + 1;
            }
        }
        if (!rel || !*rel) continue;

        FileEntry e;
        memset(&e, 0, sizeof(e));
        e.dir_items = -1;
        e.is_archive_entry = true;
        snprintf(e.name, sizeof(e.name), "%.255s", rel);
        snprintf(e.full_path, sizeof(e.full_path), "%s", n->path);
        e.size = n->size;
        e.mtime = n->mtime;
        e.mode = n->mode;
        e.is_dir = n->is_dir;
        e.is_hidden = (rel[0] == '.');
        e.is_exec = (!n->is_dir && (n->mode & S_IXUSR) != 0);

        if (e.is_dir) {
            snprintf(e.mime, sizeof(e.mime), "inode/directory");
            snprintf(e.icon_name, sizeof(e.icon_name), "folder");
        } else {
            const char *m = mime_detect(mdb, NULL, e.name, false);
            snprintf(e.mime, sizeof(e.mime), "%s", m ? m : "application/octet-stream");
            snprintf(e.icon_name, sizeof(e.icon_name), "%s", icons_name_for_mime(e.mime, e.name, e.is_exec));
        }
        dirlist_push(dl, &e);
    }
    dirlist_rebuild_view(dl);
}

static void mkdir_p(const char *path, mode_t mode) {
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, mode);
            *p = '/';
        }
    }
    mkdir(tmp, mode);
}

static void preview_root_dir(char *out, size_t out_sz) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    snprintf(out, out_sz, "%.3900s/wlfm-preview-%d", rt, (int)getpid());
}

bool arc_extract_member_preview(const char *arc_path, const char *member_path,
                                const char *passphrase, char *out_tmp_path, size_t out_sz,
                                bool *needs_pass, char *err, size_t err_sz) {
    if (needs_pass) *needs_pass = false;
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (passphrase && *passphrase) archive_read_add_passphrase(a, passphrase);
    if (archive_read_open_filename(a, arc_path, 65536) != ARCHIVE_OK) {
        if (err && err_sz) snprintf(err, err_sz, "Archive open failed");
        archive_read_free(a);
        return false;
    }

    char proot[PATH_MAX];
    preview_root_dir(proot, sizeof(proot));
    mkdir_p(proot, 0700);

    bool ok = false;
    struct archive_entry *entry;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        char norm[PATH_MAX];
        if (!normalize_member_path(archive_entry_pathname(entry), norm, sizeof(norm)) ||
            strcmp(norm, member_path) != 0) {
            archive_read_data_skip(a);
            continue;
        }
        const char *base = strrchr(norm, '/');
        base = base ? base + 1 : norm;
        char dst[PATH_MAX];
        snprintf(dst, sizeof(dst), "%.3800s/%.255s", proot, base);

        int fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
        if (fd < 0) {
            if (err && err_sz) snprintf(err, err_sz, "Preview write failed");
            break;
        }
        const void *buff;
        size_t sz;
        la_int64_t off;
        int rr;
        ok = true;
        while ((rr = archive_read_data_block(a, &buff, &sz, &off)) == ARCHIVE_OK) {
            const char *p = buff;
            size_t rem = sz;
            while (rem > 0) {
                ssize_t w = write(fd, p, rem);
                if (w <= 0) { ok = false; break; }
                p += w;
                rem -= (size_t)w;
            }
            if (!ok) break;
        }
        close(fd);
        if (rr != ARCHIVE_EOF) {
            ok = false;
            unlink(dst);
            const char *es = archive_error_string(a);
            if (es && (strstr(es, "Passphrase") || strstr(es, "passphrase") || strstr(es, "encrypted"))) {
                if (needs_pass) *needs_pass = true;
            }
            if (err && err_sz) snprintf(err, err_sz, "%.180s", es ? es : "Extract failed");
        } else if (ok) {
            snprintf(out_tmp_path, out_sz, "%s", dst);
        }
        break;
    }
    archive_read_free(a);
    return ok;
}

static bool member_matches_list(const char *norm, char **members, int cnt, const char **strip_pfx) {
    if (strip_pfx) *strip_pfx = NULL;
    if (cnt <= 0) return true;
    for (int i = 0; i < cnt; i++) {
        size_t ml = strlen(members[i]);
        if (strcmp(norm, members[i]) == 0 ||
            (strncmp(norm, members[i], ml) == 0 && norm[ml] == '/')) {
            if (strip_pfx) {
                const char *sl = strrchr(members[i], '/');
                *strip_pfx = sl ? members[i] : NULL;
            }
            return true;
        }
    }
    return false;
}

bool arc_extract_selected(const char *arc_path, char **members, int member_count,
                          const char *dest_dir, const char *passphrase,
                          const bool *cancel, int *done_out, char *err, size_t err_sz) {
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (passphrase && *passphrase) archive_read_add_passphrase(a, passphrase);

    struct archive *ext = archive_write_disk_new();
    archive_write_disk_set_options(ext, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_PERM |
                                        ARCHIVE_EXTRACT_SECURE_NODOTDOT | ARCHIVE_EXTRACT_SECURE_SYMLINKS);
    archive_write_disk_set_standard_lookup(ext);

    if (archive_read_open_filename(a, arc_path, 65536) != ARCHIVE_OK) {
        if (err && err_sz) snprintf(err, err_sz, "Archive open: %.180s",
                                    archive_error_string(a) ? archive_error_string(a) : "failed");
        archive_read_free(a);
        archive_write_free(ext);
        return false;
    }

    bool ok = true;
    int done = 0;
    struct archive_entry *entry;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        if (cancel && *cancel) { ok = false; break; }
        char norm[PATH_MAX];
        if (!normalize_member_path(archive_entry_pathname(entry), norm, sizeof(norm))) {
            archive_read_data_skip(a);
            continue;
        }
        const char *pfx = NULL;
        if (!member_matches_list(norm, members, member_count, &pfx)) {
            archive_read_data_skip(a);
            continue;
        }

        const char *rel = norm;
        if (pfx) {
            const char *sl = strrchr(pfx, '/');
            if (sl) {
                size_t pl = (size_t)(sl - pfx) + 1;
                if (strncmp(norm, pfx, pl) == 0) rel = norm + pl;
            }
        }
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%.2000s/%.2000s", dest_dir, rel);
        archive_entry_set_pathname(entry, full);

        if (archive_write_header(ext, entry) == ARCHIVE_OK && archive_entry_size(entry) > 0) {
            const void *buff;
            size_t sz;
            la_int64_t off;
            int rr;
            while ((rr = archive_read_data_block(a, &buff, &sz, &off)) == ARCHIVE_OK) {
                if (archive_write_data_block(ext, buff, sz, off) != ARCHIVE_OK) {
                    if (err && err_sz) snprintf(err, err_sz, "Write error during extraction");
                    ok = false;
                    break;
                }
            }
            if (rr != ARCHIVE_EOF && ok) {
                if (err && err_sz) snprintf(err, err_sz, "%.180s",
                                            archive_error_string(a) ? archive_error_string(a) : "Read error");
                ok = false;
            }
        }
        archive_write_finish_entry(ext);
        done++;
        if (done_out) *done_out = done;
        if (!ok) break;
    }

    archive_read_free(a);
    archive_write_free(ext);
    return ok;
}

static bool write_host_path(struct archive *w, const char *host_path, const char *arc_rel,
                            const bool *cancel) {
    if (cancel && *cancel) return false;
    struct stat st;
    if (lstat(host_path, &st) != 0) return false;

    struct archive_entry *entry = archive_entry_new();
    archive_entry_set_pathname(entry, arc_rel);
    archive_entry_copy_stat(entry, &st);
    if (S_ISLNK(st.st_mode)) {
        char tgt[PATH_MAX];
        ssize_t n = readlink(host_path, tgt, sizeof(tgt) - 1);
        if (n >= 0) { tgt[n] = '\0'; archive_entry_set_symlink(entry, tgt); }
        archive_write_header(w, entry);
        archive_entry_free(entry);
        return true;
    }
    archive_write_header(w, entry);
    if (S_ISREG(st.st_mode)) {
        int fd = open(host_path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[65536];
            ssize_t n;
            while ((n = read(fd, buf, sizeof(buf))) > 0) {
                if (cancel && *cancel) { close(fd); archive_entry_free(entry); return false; }
                archive_write_data(w, buf, (size_t)n);
            }
            close(fd);
        }
    }
    archive_entry_free(entry);

    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(host_path);
        if (!d) return true;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char ch[PATH_MAX], cr[PATH_MAX];
            snprintf(ch, sizeof(ch), "%.3800s/%s", host_path, de->d_name);
            snprintf(cr, sizeof(cr), "%.3800s/%s", arc_rel, de->d_name);
            if (!write_host_path(w, ch, cr, cancel)) { closedir(d); return false; }
        }
        closedir(d);
    }
    return true;
}

static bool stream_rewrite_archive(const char *arc_path, char **skip_members, int skip_count,
                                   const char *add_subpath, char **add_hosts, int add_count,
                                   const char *passphrase, const bool *cancel,
                                   char *err, size_t err_sz) {
    if (!arc_is_writable_path(arc_path)) {
        if (err && err_sz) snprintf(err, err_sz, "Archive format is read-only");
        return false;
    }

    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%.3950s.wlfm.%d.tmp", arc_path, (int)getpid());

    struct archive *r = archive_read_new();
    archive_read_support_filter_all(r);
    archive_read_support_format_all(r);
    if (passphrase && *passphrase) archive_read_add_passphrase(r, passphrase);

    struct archive *w = archive_write_new();
    if (!configure_writer_for_path(w, arc_path) ||
        archive_read_open_filename(r, arc_path, 65536) != ARCHIVE_OK ||
        archive_write_open_filename(w, tmp) != ARCHIVE_OK) {
        if (err && err_sz) snprintf(err, err_sz, "Failed opening archive for update");
        archive_read_free(r);
        archive_write_free(w);
        unlink(tmp);
        return false;
    }

    /* Stream kept entries from original archive */
    bool ok = true;
    struct archive_entry *entry;
    while (archive_read_next_header(r, &entry) == ARCHIVE_OK) {
        if (cancel && *cancel) { ok = false; break; }
        char norm[PATH_MAX];
        if (normalize_member_path(archive_entry_pathname(entry), norm, sizeof(norm)) &&
            skip_count > 0 && member_matches_list(norm, skip_members, skip_count, NULL)) {
            archive_read_data_skip(r);
            continue;
        }
        if (archive_write_header(w, entry) != ARCHIVE_OK) {
            if (err && err_sz) snprintf(err, err_sz, "Archive write header failed");
            ok = false;
            break;
        }
        if (archive_entry_size(entry) > 0) {
            const void *buff;
            size_t sz;
            la_int64_t off;
            while (archive_read_data_block(r, &buff, &sz, &off) == ARCHIVE_OK) {
                if (archive_write_data(w, buff, sz) < 0) { ok = false; break; }
            }
        }
        if (!ok) break;
    }

    /* Append newly added host files/folders */
    if (ok && add_count > 0) {
        const char *sub = add_subpath ? add_subpath : "";
        while (*sub == '/') sub++;
        size_t sl = strlen(sub);
        while (sl > 0 && sub[sl - 1] == '/') sl--;

        for (int i = 0; i < add_count && ok; i++) {
            const char *base = strrchr(add_hosts[i], '/');
            base = (base && base[1]) ? base + 1 : add_hosts[i];
            char rel[PATH_MAX];
            if (sl > 0) snprintf(rel, sizeof(rel), "%.*s/%s", (int)sl, sub, base);
            else snprintf(rel, sizeof(rel), "%s", base);
            ok = write_host_path(w, add_hosts[i], rel, cancel);
        }
    }

    archive_read_free(r);
    if (archive_write_close(w) != ARCHIVE_OK) ok = false;
    archive_write_free(w);

    if (ok) {
        if (rename(tmp, arc_path) != 0) {
            if (err && err_sz) snprintf(err, err_sz, "Atomic replace failed: %s", strerror(errno));
            unlink(tmp);
            return false;
        }
        return true;
    }
    unlink(tmp);
    return false;
}

bool arc_modify_add(const char *arc_path, const char *target_subpath,
                    char **host_paths, int host_count, const char *passphrase,
                    const bool *cancel, char *err, size_t err_sz) {
    return stream_rewrite_archive(arc_path, NULL, 0, target_subpath, host_paths, host_count,
                                  passphrase, cancel, err, err_sz);
}

bool arc_modify_delete(const char *arc_path, char **members, int member_count,
                       const char *passphrase, const bool *cancel, char *err, size_t err_sz) {
    return stream_rewrite_archive(arc_path, members, member_count, NULL, NULL, 0,
                                  passphrase, cancel, err, err_sz);
}

void arc_cleanup_previews(void) {
    char proot[PATH_MAX];
    preview_root_dir(proot, sizeof(proot));
    DIR *d = opendir(proot);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char f[PATH_MAX];
        snprintf(f, sizeof(f), "%.3800s/%s", proot, de->d_name);
        unlink(f);
    }
    closedir(d);
    rmdir(proot);
}

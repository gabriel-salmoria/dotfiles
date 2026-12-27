#define _GNU_SOURCE
#include "trash.h"
#include "icons.h"
#include "mime.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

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

static bool unlink_recursive_fd(int dirfd, const char *name) {
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dirfd, name, 0) == 0 || errno == ENOENT;

    int cfd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (cfd < 0) return false;
    DIR *d = fdopendir(cfd);
    if (!d) {
        close(cfd);
        return false;
    }
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!unlink_recursive_fd(cfd, de->d_name)) ok = false;
    }
    closedir(d);
    if (unlinkat(dirfd, name, AT_REMOVEDIR) != 0 && errno != ENOENT) ok = false;
    return ok;
}

static bool unlink_recursive(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlink(path) == 0 || errno == ENOENT;
    int fd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return false;
    DIR *d = fdopendir(fd);
    if (!d) { close(fd); return false; }
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!unlink_recursive_fd(fd, de->d_name)) ok = false;
    }
    closedir(d);
    if (rmdir(path) != 0 && errno != ENOENT) ok = false;
    return ok;
}

static void percent_encode_path(const char *src, char *dst, size_t dst_sz) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 4 < dst_sz; i++) {
        unsigned char c = (unsigned char)src[i];
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            dst[j++] = (char)c;
        } else {
            dst[j++] = '%';
            dst[j++] = hex[(c >> 4) & 0xf];
            dst[j++] = hex[c & 0xf];
        }
    }
    dst[j] = '\0';
}

static void percent_decode_path(const char *src, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '%' && isxdigit((unsigned char)src[i + 1]) && isxdigit((unsigned char)src[i + 2])) {
            char h[3] = { src[i + 1], src[i + 2], '\0' };
            dst[j++] = (char)strtol(h, NULL, 16);
            i += 2;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

static void get_home_trash_root(char *out, size_t out_sz) {
    const char *xdg = getenv("XDG_DATA_HOME");
    if (xdg && xdg[0] == '/') {
        snprintf(out, out_sz, "%.3900s/Trash", xdg);
    } else {
        const char *home = getenv("HOME");
        if (!home) home = "/";
        snprintf(out, out_sz, "%.3900s/.local/share/Trash", home);
    }
}

void trash_home_files_dir(char *out, size_t out_sz) {
    char root[PATH_MAX];
    get_home_trash_root(root, sizeof(root));
    snprintf(out, out_sz, "%.3900s/files", root);
}

/* Finds mountpoint containing path by walking up until st_dev changes. */
static bool find_mount_root(const char *path, char *mount_out, size_t out_sz) {
    struct stat st;
    if (lstat(path, &st) != 0) return false;
    dev_t dev = st.st_dev;

    char cur[PATH_MAX];
    snprintf(cur, sizeof(cur), "%s", path);
    if (!S_ISDIR(st.st_mode)) {
        char *sl = strrchr(cur, '/');
        if (sl == cur) cur[1] = '\0';
        else if (sl) *sl = '\0';
    }

    for (;;) {
        if (strcmp(cur, "/") == 0) {
            snprintf(mount_out, out_sz, "/");
            return true;
        }
        char parent[PATH_MAX];
        snprintf(parent, sizeof(parent), "%s", cur);
        char *sl = strrchr(parent, '/');
        if (!sl) break;
        if (sl == parent) parent[1] = '\0';
        else *sl = '\0';

        struct stat pst;
        if (stat(parent, &pst) != 0 || pst.st_dev != dev) {
            snprintf(mount_out, out_sz, "%s", cur);
            return true;
        }
        snprintf(cur, sizeof(cur), "%s", parent);
    }
    snprintf(mount_out, out_sz, "/");
    return true;
}

static bool select_trash_dir(const char *src_path, char *trash_root, size_t root_sz,
                             char *stored_path, size_t stored_sz) {
    char home_trash[PATH_MAX];
    get_home_trash_root(home_trash, sizeof(home_trash));
    mkdir_p(home_trash, 0700);

    struct stat src_st, home_st;
    if (lstat(src_path, &src_st) != 0) return false;
    if (stat(home_trash, &home_st) == 0 && src_st.st_dev == home_st.st_dev) {
        snprintf(trash_root, root_sz, "%s", home_trash);
        snprintf(stored_path, stored_sz, "%s", src_path);
        return true;
    }

    /* Cross-device (e.g. USB flash drive): FreeDesktop Trash Spec top-dir rules */
    char mnt[PATH_MAX];
    if (!find_mount_root(src_path, mnt, sizeof(mnt))) return false;
    uid_t uid = getuid();

    /* Try <mount>/.Trash/$UID if sticky bit set and not symlink */
    char shared_trash[PATH_MAX];
    snprintf(shared_trash, sizeof(shared_trash), "%.3900s/.Trash", mnt);
    struct stat tst;
    if (lstat(shared_trash, &tst) == 0 && S_ISDIR(tst.st_mode) && !S_ISLNK(tst.st_mode) &&
        (tst.st_mode & S_ISVTX)) {
        snprintf(trash_root, root_sz, "%.3900s/%u", shared_trash, (unsigned)uid);
    } else {
        snprintf(trash_root, root_sz, "%.3900s/.Trash-%u", mnt, (unsigned)uid);
    }

    char files_d[PATH_MAX], info_d[PATH_MAX];
    snprintf(files_d, sizeof(files_d), "%.3900s/files", trash_root);
    snprintf(info_d, sizeof(info_d), "%.3900s/info", trash_root);
    mkdir_p(files_d, 0700);
    mkdir_p(info_d, 0700);

    if (access(files_d, W_OK) == 0 && access(info_d, W_OK) == 0) {
        /* Per spec: relative path from topdir */
        size_t ml = strlen(mnt);
        const char *rel = src_path;
        if (strncmp(src_path, mnt, ml) == 0) {
            rel = src_path + ml;
            while (*rel == '/') rel++;
        }
        snprintf(stored_path, stored_sz, "%s", rel);
        return true;
    }
    return false;
}

bool trash_move(const char *path, char *out_trash_info, size_t info_sz,
                char *err, size_t err_sz) {
    if (!path || !*path) return false;

    char abs_path[PATH_MAX];
    snprintf(abs_path, sizeof(abs_path), "%s", path);
    size_t al = strlen(abs_path);
    while (al > 1 && abs_path[al - 1] == '/') abs_path[--al] = '\0';

    char trash_root[PATH_MAX], stored_path[PATH_MAX];
    if (!select_trash_dir(abs_path, trash_root, sizeof(trash_root), stored_path, sizeof(stored_path))) {
        if (err && err_sz) snprintf(err, err_sz, "Cannot create Trash on this filesystem");
        return false;
    }

    char files_dir[PATH_MAX], info_dir[PATH_MAX];
    snprintf(files_dir, sizeof(files_dir), "%.3900s/files", trash_root);
    snprintf(info_dir, sizeof(info_dir), "%.3900s/info", trash_root);
    mkdir_p(files_dir, 0700);
    mkdir_p(info_dir, 0700);

    const char *base = strrchr(abs_path, '/');
    base = (base && base[1]) ? base + 1 : abs_path;

    /* Split stem & extension for collision suffixes */
    char stem[NAME_MAX + 1], ext[128] = {0};
    const char *dot = strrchr(base, '.');
    if (dot && dot > base && strlen(dot) < sizeof(ext)) {
        size_t sl = (size_t)(dot - base);
        if (sl >= sizeof(stem)) sl = sizeof(stem) - 1;
        memcpy(stem, base, sl);
        stem[sl] = '\0';
        snprintf(ext, sizeof(ext), "%s", dot);
    } else {
        snprintf(stem, sizeof(stem), "%.255s", base);
    }

    char cand_name[NAME_MAX + 1];
    char info_path[PATH_MAX], dst_path[PATH_MAX];
    int info_fd = -1;

    for (int idx = 0; idx < 10000; idx++) {
        if (idx == 0) snprintf(cand_name, sizeof(cand_name), "%.255s", base);
        else snprintf(cand_name, sizeof(cand_name), "%.180s.%d%.60s", stem, idx, ext);

        snprintf(info_path, sizeof(info_path), "%.3800s/%s.trashinfo", info_dir, cand_name);
        snprintf(dst_path, sizeof(dst_path), "%.3800s/%s", files_dir, cand_name);

        info_fd = open(info_path, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
        if (info_fd >= 0) {
            struct stat dummy;
            if (lstat(dst_path, &dummy) != 0) break;
            close(info_fd);
            unlink(info_path);
            info_fd = -1;
        } else if (errno != EEXIST) {
            if (err && err_sz) snprintf(err, err_sz, "Trash info error: %s", strerror(errno));
            return false;
        }
    }
    if (info_fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "Too many Trash name collisions");
        return false;
    }

    char enc_path[PATH_MAX * 3];
    percent_encode_path(stored_path, enc_path, sizeof(enc_path));

    time_t now = time(NULL);
    struct tm tm_now;
    localtime_r(&now, &tm_now);
    char dt[32];
    strftime(dt, sizeof(dt), "%Y-%m-%dT%H:%M:%S", &tm_now);

    char content[PATH_MAX * 3 + 128];
    int clen = snprintf(content, sizeof(content),
                        "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc_path, dt);
    bool wrote = (clen > 0 && write(info_fd, content, (size_t)clen) == clen);
    close(info_fd);
    if (!wrote) {
        unlink(info_path);
        if (err && err_sz) snprintf(err, err_sz, "Failed writing .trashinfo");
        return false;
    }

    if (rename(abs_path, dst_path) != 0) {
        int e = errno;
        unlink(info_path);
        if (err && err_sz) snprintf(err, err_sz, "Cannot move to Trash: %s", strerror(e));
        return false;
    }

    if (out_trash_info && info_sz) snprintf(out_trash_info, info_sz, "%s", info_path);
    return true;
}

static bool parse_trashinfo(const char *info_path, const char *mount_prefix,
                            char *orig_out, size_t orig_sz, char *date_out, size_t date_sz) {
    FILE *f = fopen(info_path, "r");
    if (!f) return false;
    orig_out[0] = '\0';
    date_out[0] = '\0';

    char line[PATH_MAX * 3];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = '\0';
        if (strncmp(line, "Path=", 5) == 0) {
            char dec[PATH_MAX];
            percent_decode_path(line + 5, dec, sizeof(dec));
            if (dec[0] == '/') {
                snprintf(orig_out, orig_sz, "%s", dec);
            } else if (mount_prefix && mount_prefix[0]) {
                if (strcmp(mount_prefix, "/") == 0) snprintf(orig_out, orig_sz, "/%.4000s", dec);
                else snprintf(orig_out, orig_sz, "%.2000s/%.2000s", mount_prefix, dec);
            } else {
                snprintf(orig_out, orig_sz, "%.4000s", dec);
            }
        } else if (strncmp(line, "DeletionDate=", 13) == 0) {
            snprintf(date_out, date_sz, "%.31s", line + 13);
        }
    }
    fclose(f);
    return orig_out[0] != '\0';
}

static void collect_trash_root(DirList *dl, MimeDB *mdb, const char *trash_root, const char *mount_prefix) {
    char info_dir[PATH_MAX], files_dir[PATH_MAX];
    snprintf(info_dir, sizeof(info_dir), "%.3900s/info", trash_root);
    snprintf(files_dir, sizeof(files_dir), "%.3900s/files", trash_root);

    DIR *d = opendir(info_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if (len <= 10 || strcmp(de->d_name + len - 10, ".trashinfo") != 0) continue;

        char item_name[NAME_MAX + 1];
        size_t nl = len - 10;
        if (nl >= sizeof(item_name)) nl = sizeof(item_name) - 1;
        memcpy(item_name, de->d_name, nl);
        item_name[nl] = '\0';

        char info_path[PATH_MAX], file_path[PATH_MAX];
        snprintf(info_path, sizeof(info_path), "%.3800s/%s", info_dir, de->d_name);
        snprintf(file_path, sizeof(file_path), "%.3800s/%s", files_dir, item_name);

        struct stat st;
        if (lstat(file_path, &st) != 0) continue;

        FileEntry e;
        memset(&e, 0, sizeof(e));
        e.dir_items = -1;
        e.is_trash_entry = true;
        snprintf(e.full_path, sizeof(e.full_path), "%s", file_path);
        snprintf(e.trash_info_path, sizeof(e.trash_info_path), "%s", info_path);

        parse_trashinfo(info_path, mount_prefix, e.orig_path, sizeof(e.orig_path),
                        e.del_date, sizeof(e.del_date));
        const char *disp = strrchr(e.orig_path, '/');
        snprintf(e.name, sizeof(e.name), "%s", (disp && disp[1]) ? disp + 1 : item_name);

        e.mode = st.st_mode;
        e.size = st.st_size;
        e.mtime = st.st_mtim.tv_sec;
        e.mtime_nsec = st.st_mtim.tv_nsec;
        e.is_symlink = S_ISLNK(st.st_mode);
        e.is_dir = S_ISDIR(st.st_mode);
        if (e.is_dir) {
            snprintf(e.mime, sizeof(e.mime), "inode/directory");
            snprintf(e.icon_name, sizeof(e.icon_name), "folder");
        } else {
            const char *m = mime_detect(mdb, e.full_path, e.name, false);
            snprintf(e.mime, sizeof(e.mime), "%s", m ? m : "application/octet-stream");
            snprintf(e.icon_name, sizeof(e.icon_name), "%s", icons_name_for_mime(e.mime, e.name, false));
        }

        /* Parse deletion date into mtime for clean sorting */
        if (e.del_date[0]) {
            struct tm tm_d = {0};
            if (strptime(e.del_date, "%Y-%m-%dT%H:%M:%S", &tm_d)) {
                tm_d.tm_isdst = -1;
                e.mtime = mktime(&tm_d);
            }
        }
        dirlist_push(dl, &e);
    }
    closedir(d);
}

static void scan_mounted_media_trashes(void (*cb)(const char *trash_root, const char *mount_prefix, void *ud), void *ud) {
    const char *user = getenv("USER");
    if (!user || !*user) return;
    char media_dir[PATH_MAX];
    snprintf(media_dir, sizeof(media_dir), "/run/media/%s", user);
    DIR *d = opendir(media_dir);
    if (!d) return;
    uid_t uid = getuid();
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char mnt[PATH_MAX], tr[PATH_MAX];
        snprintf(mnt, sizeof(mnt), "%.3800s/%s", media_dir, de->d_name);
        snprintf(tr, sizeof(tr), "%.3900s/.Trash-%u", mnt, (unsigned)uid);
        struct stat st;
        if (stat(tr, &st) == 0 && S_ISDIR(st.st_mode)) cb(tr, mnt, ud);
        snprintf(tr, sizeof(tr), "%.3900s/.Trash/%u", mnt, (unsigned)uid);
        if (stat(tr, &st) == 0 && S_ISDIR(st.st_mode)) cb(tr, mnt, ud);
    }
    closedir(d);
}

typedef struct { DirList *dl; MimeDB *mdb; } ListCtx;
static void list_media_cb(const char *tr, const char *mnt, void *ud) {
    ListCtx *ctx = ud;
    collect_trash_root(ctx->dl, ctx->mdb, tr, mnt);
}

bool trash_list(DirList *dl, MimeDB *mdb) {
    dirlist_clear_entries(dl);
    snprintf(dl->path, sizeof(dl->path), "trash:/");
    dl->is_trash = true;
    dl->is_search = false;

    char home_trash[PATH_MAX];
    get_home_trash_root(home_trash, sizeof(home_trash));
    collect_trash_root(dl, mdb, home_trash, "/");

    ListCtx ctx = { dl, mdb };
    scan_mounted_media_trashes(list_media_cb, &ctx);

    dirlist_rebuild_view(dl);
    return true;
}

static bool derive_paths_from_info(const char *info_path, char *file_out, size_t file_sz,
                                   char *mount_out, size_t mnt_sz) {
    const char *marker = strstr(info_path, "/info/");
    if (!marker) return false;
    size_t root_len = (size_t)(marker - info_path);
    const char *fname = marker + 6;
    size_t flen = strlen(fname);
    if (flen <= 10 || strcmp(fname + flen - 10, ".trashinfo") != 0) return false;

    snprintf(file_out, file_sz, "%.*s/files/%.*s", (int)root_len, info_path, (int)(flen - 10), fname);

    /* Derive mount prefix for .Trash-$UID roots */
    char root[PATH_MAX];
    if (root_len >= sizeof(root)) root_len = sizeof(root) - 1;
    memcpy(root, info_path, root_len);
    root[root_len] = '\0';

    const char *tr = strstr(root, "/.Trash");
    if (tr) {
        size_t ml = (size_t)(tr - root);
        if (ml == 0) snprintf(mount_out, mnt_sz, "/");
        else snprintf(mount_out, mnt_sz, "%.*s", (int)ml, root);
    } else {
        snprintf(mount_out, mnt_sz, "/");
    }
    return true;
}

bool trash_restore_by_info(const char *trash_info_path, char *out_restored, size_t out_sz,
                           char *err, size_t err_sz) {
    char file_path[PATH_MAX], mnt[PATH_MAX];
    if (!derive_paths_from_info(trash_info_path, file_path, sizeof(file_path), mnt, sizeof(mnt))) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid trashinfo path");
        return false;
    }

    char orig[PATH_MAX], dt[32];
    if (!parse_trashinfo(trash_info_path, mnt, orig, sizeof(orig), dt, sizeof(dt))) {
        if (err && err_sz) snprintf(err, err_sz, "Cannot parse .trashinfo");
        return false;
    }

    /* Ensure parent dir exists */
    char parent[PATH_MAX];
    snprintf(parent, sizeof(parent), "%s", orig);
    char *sl = strrchr(parent, '/');
    if (sl && sl > parent) {
        *sl = '\0';
        mkdir_p(parent, 0755);
    }

    /* Avoid clobbering an existing file at original path */
    char dst[PATH_MAX];
    snprintf(dst, sizeof(dst), "%s", orig);
    struct stat st;
    if (lstat(dst, &st) == 0) {
        char stem[PATH_MAX], ext[128] = {0};
        const char *base = strrchr(orig, '/');
        const char *dot = base ? strrchr(base + 1, '.') : strrchr(orig, '.');
        if (dot && (!base || dot > base + 1) && strlen(dot) < sizeof(ext)) {
            size_t slen = (size_t)(dot - orig);
            if (slen >= sizeof(stem)) slen = sizeof(stem) - 1;
            memcpy(stem, orig, slen);
            stem[slen] = '\0';
            snprintf(ext, sizeof(ext), "%s", dot);
        } else {
            snprintf(stem, sizeof(stem), "%s", orig);
        }
        for (int i = 1; i < 1000; i++) {
            snprintf(dst, sizeof(dst), "%.3900s (restored %d)%s", stem, i, ext);
            if (lstat(dst, &st) != 0) break;
        }
    }

    if (rename(file_path, dst) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Restore failed: %s", strerror(errno));
        return false;
    }
    unlink(trash_info_path);
    if (out_restored && out_sz) snprintf(out_restored, out_sz, "%s", dst);
    return true;
}

bool trash_delete_item(const char *trash_info_path, char *err, size_t err_sz) {
    char file_path[PATH_MAX], mnt[PATH_MAX];
    if (!derive_paths_from_info(trash_info_path, file_path, sizeof(file_path), mnt, sizeof(mnt))) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid trashinfo path");
        return false;
    }
    if (!unlink_recursive(file_path)) {
        if (err && err_sz) snprintf(err, err_sz, "Delete failed: %s", strerror(errno));
        return false;
    }
    unlink(trash_info_path);
    return true;
}

static void empty_trash_root(const char *trash_root, const char *mnt, void *ud) {
    (void)mnt;
    bool *all_ok = ud;
    const char *subs[2] = { "files", "info" };
    for (int s = 0; s < 2; s++) {
        char dpath[PATH_MAX];
        snprintf(dpath, sizeof(dpath), "%.3900s/%s", trash_root, subs[s]);
        int fd = open(dpath, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (fd < 0) continue;
        DIR *d = fdopendir(fd);
        if (!d) { close(fd); continue; }
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            if (!unlink_recursive_fd(fd, de->d_name)) *all_ok = false;
        }
        closedir(d);
    }
    char dsizes[PATH_MAX];
    snprintf(dsizes, sizeof(dsizes), "%.3900s/directorysizes", trash_root);
    unlink(dsizes);
}

bool trash_empty_all(char *err, size_t err_sz) {
    bool ok = true;
    char home_trash[PATH_MAX];
    get_home_trash_root(home_trash, sizeof(home_trash));
    empty_trash_root(home_trash, "/", &ok);
    scan_mounted_media_trashes(empty_trash_root, &ok);
    if (!ok && err && err_sz) snprintf(err, err_sz, "Some Trash items could not be removed");
    return ok;
}

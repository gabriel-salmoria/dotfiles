#define _GNU_SOURCE
#include "fs.h"
#include "icons.h"
#include "mime.h"
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

void dirlist_init(DirList *dl) {
    memset(dl, 0, sizeof(*dl));
    dl->sort_mode = SORT_NAME;
    dl->sort_asc = true;
    dl->dirs_first = true;
    dl->show_hidden = false;
}

void dirlist_clear_entries(DirList *dl) {
    dl->all_count = 0;
    dl->vis_count = 0;
}

void dirlist_free(DirList *dl) {
    free(dl->all);
    free(dl->vis);
    memset(dl, 0, sizeof(*dl));
}

bool dirlist_push(DirList *dl, const FileEntry *e) {
    if (dl->all_count == dl->all_cap) {
        size_t ncap = dl->all_cap ? dl->all_cap * 2 : 128;
        FileEntry *na = realloc(dl->all, ncap * sizeof(FileEntry));
        if (!na) return false;
        dl->all = na;
        dl->all_cap = ncap;
    }
    dl->all[dl->all_count++] = *e;
    return true;
}

static bool str_icontains(const char *hay, const char *needle) {
    if (!needle || !*needle) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return true;
    }
    return false;
}

/* Case-insensitive natural numeric compare (file2 < file10) */
static int natcmp_ci(const char *a, const char *b) {
    while (*a && *b) {
        if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
            const char *za = a, *zb = b;
            while (*a == '0') a++;
            while (*b == '0') b++;
            const char *na = a, *nb = b;
            while (isdigit((unsigned char)*na)) na++;
            while (isdigit((unsigned char)*nb)) nb++;
            size_t la = (size_t)(na - a), lb = (size_t)(nb - b);
            if (la != lb) return (la < lb) ? -1 : 1;
            int cmp = memcmp(a, b, la);
            if (cmp != 0) return cmp;
            /* Tie-break by leading zero count */
            size_t lza = (size_t)(a - za), lzb = (size_t)(b - zb);
            if (lza != lzb) return (lza < lzb) ? -1 : 1;
            a = na;
            b = nb;
        } else {
            int ca = tolower((unsigned char)*a);
            int cb = tolower((unsigned char)*b);
            if (ca != cb) return (ca < cb) ? -1 : 1;
            a++;
            b++;
        }
    }
    if (*a) return 1;
    if (*b) return -1;
    return 0;
}

static const DirList *g_sort_dl = NULL;

static int cmp_vis_idx(const void *pa, const void *pb) {
    const DirList *dl = g_sort_dl;
    const FileEntry *a = &dl->all[*(const size_t *)pa];
    const FileEntry *b = &dl->all[*(const size_t *)pb];

    if (dl->dirs_first && a->is_dir != b->is_dir) {
        return a->is_dir ? -1 : 1;
    }

    int r = 0;
    switch (dl->sort_mode) {
    case SORT_NAME:
        r = natcmp_ci(a->name, b->name);
        break;
    case SORT_MODIFIED:
        if (a->mtime != b->mtime) r = (a->mtime < b->mtime) ? -1 : 1;
        else if (a->mtime_nsec != b->mtime_nsec) r = (a->mtime_nsec < b->mtime_nsec) ? -1 : 1;
        else r = natcmp_ci(a->name, b->name);
        break;
    case SORT_SIZE:
        if (a->size != b->size) r = (a->size < b->size) ? -1 : 1;
        else r = natcmp_ci(a->name, b->name);
        break;
    case SORT_TYPE:
        r = strcasecmp(a->mime, b->mime);
        if (r == 0) r = natcmp_ci(a->name, b->name);
        break;
    }
    return dl->sort_asc ? r : -r;
}

void dirlist_rebuild_view(DirList *dl) {
    if (dl->vis_cap < dl->all_count) {
        size_t ncap = dl->all_count ? dl->all_count : 64;
        size_t *nv = realloc(dl->vis, ncap * sizeof(size_t));
        if (!nv) return;
        dl->vis = nv;
        dl->vis_cap = ncap;
    }
    dl->vis_count = 0;
    for (size_t i = 0; i < dl->all_count; i++) {
        const FileEntry *e = &dl->all[i];
        if (!dl->show_hidden && e->is_hidden && !dl->is_trash) continue;
        if (dl->filter[0] && !str_icontains(e->name, dl->filter)) continue;
        dl->vis[dl->vis_count++] = i;
    }
    if (dl->vis_count > 1) {
        g_sort_dl = dl;
        qsort(dl->vis, dl->vis_count, sizeof(size_t), cmp_vis_idx);
        g_sort_dl = NULL;
    }
}

bool fs_load_dir(DirList *dl, const char *path, MimeDB *mdb, char *err, size_t err_sz) {
    char norm[PATH_MAX];
    if (!path || !*path) path = "/";
    if (realpath(path, norm) == NULL) {
        snprintf(norm, sizeof(norm), "%s", path);
    }

    DIR *dir = opendir(norm);
    if (!dir) {
        if (err && err_sz) snprintf(err, err_sz, "Cannot open %s: %s", norm, strerror(errno));
        return false;
    }

    dirlist_clear_entries(dl);
    snprintf(dl->path, sizeof(dl->path), "%s", norm);
    dl->is_trash = false;
    dl->is_search = false;

    int dfd = dirfd(dir);
    struct dirent *de;
    bool root_slash = (strcmp(norm, "/") == 0);

    while ((de = readdir(dir)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;

        FileEntry e;
        memset(&e, 0, sizeof(e));
        e.dir_items = -1;
        snprintf(e.name, sizeof(e.name), "%s", de->d_name);
        if (root_slash) {
            snprintf(e.full_path, sizeof(e.full_path), "/%s", de->d_name);
        } else {
            snprintf(e.full_path, sizeof(e.full_path), "%.3800s/%s", norm, de->d_name);
        }
        e.is_hidden = (de->d_name[0] == '.');

        struct stat lst;
        if (fstatat(dfd, de->d_name, &lst, AT_SYMLINK_NOFOLLOW) != 0) continue;

        struct stat st = lst;
        if (S_ISLNK(lst.st_mode)) {
            e.is_symlink = true;
            if (fstatat(dfd, de->d_name, &st, 0) != 0) {
                e.is_broken_link = true;
                st = lst;
            }
        }

        e.mode = st.st_mode;
        e.size = st.st_size;
        e.mtime = st.st_mtim.tv_sec;
        e.mtime_nsec = st.st_mtim.tv_nsec;
        e.is_dir = S_ISDIR(st.st_mode);
        e.is_exec = (!e.is_dir && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0);

        if (e.is_dir) {
            snprintf(e.mime, sizeof(e.mime), "inode/directory");
            snprintf(e.icon_name, sizeof(e.icon_name), "%s", icons_name_for_dir(e.full_path, e.name));
        } else {
            const char *m = mime_detect(mdb, e.full_path, e.name, false);
            snprintf(e.mime, sizeof(e.mime), "%s", m ? m : "application/octet-stream");
            snprintf(e.icon_name, sizeof(e.icon_name), "%s",
                     icons_name_for_mime(e.mime, e.name, e.is_exec));
            /* Handle tiny FreeDesktop [Desktop Entry] Type=Link files (e.g. ~/Trash) */
            if (S_ISREG(st.st_mode) && st.st_size > 15 && st.st_size < 1024 &&
                (strcmp(e.mime, "application/octet-stream") == 0 || strcmp(e.mime, "application/x-desktop") == 0)) {
                int lfd = openat(dfd, de->d_name, O_RDONLY | O_CLOEXEC);
                if (lfd >= 0) {
                    char lbuf[1024];
                    ssize_t lr = read(lfd, lbuf, sizeof(lbuf) - 1);
                    close(lfd);
                    if (lr > 15) {
                        lbuf[lr] = '\0';
                        if (strncmp(lbuf, "[Desktop Entry]", 15) == 0 && strstr(lbuf, "Type=Link")) {
                            char *ic = strstr(lbuf, "\nIcon=");
                            if (ic) {
                                ic += 6;
                                char *nl = strpbrk(ic, "\r\n");
                                size_t il = nl ? (size_t)(nl - ic) : strlen(ic);
                                if (il > 0 && il < sizeof(e.icon_name)) {
                                    memcpy(e.icon_name, ic, il);
                                    e.icon_name[il] = '\0';
                                }
                            }
                            char *url = strstr(lbuf, "\nURL");
                            if (url) {
                                char *eq = strchr(url, '=');
                                if (eq) {
                                    eq++;
                                    char *nl = strpbrk(eq, "\r\n");
                                    size_t ul = nl ? (size_t)(nl - eq) : strlen(eq);
                                    if (ul > 0 && ul < sizeof(e.link_url)) {
                                        memcpy(e.link_url, eq, ul);
                                        e.link_url[ul] = '\0';
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        if (!dirlist_push(dl, &e)) break;
    }

    closedir(dir);
    dirlist_rebuild_view(dl);
    return true;
}

bool fs_run_recursive_search(DirList *dl, const char *root_path, const char *query, MimeDB *mdb) {
    if (!root_path || !query || !*query) return false;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return false;

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pfd[0]);
        close(pfd[1]);
        const char *argv[12];
        int k = 0;
        argv[k++] = "fd";
        argv[k++] = "--max-results";
        argv[k++] = "500";
        argv[k++] = "--color=never";
        if (dl->show_hidden) argv[k++] = "--hidden";
        argv[k++] = "--";
        argv[k++] = query;
        argv[k++] = root_path;
        argv[k] = NULL;
        execvp("fd", (char *const *)argv);
        _exit(127);
    }
    close(pfd[1]);

    FILE *f = fdopen(pfd[0], "r");
    if (!f) {
        close(pfd[0]);
        waitpid(pid, NULL, 0);
        return false;
    }

    dirlist_clear_entries(dl);
    snprintf(dl->path, sizeof(dl->path), "%s", root_path);
    dl->is_trash = false;
    dl->is_search = true;

    char line[PATH_MAX + 16];
    size_t rlen = strlen(root_path);
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r' || line[len - 1] == '/')) {
            line[--len] = '\0';
        }
        if (len == 0) continue;

        struct stat st;
        if (lstat(line, &st) != 0) continue;

        FileEntry e;
        memset(&e, 0, sizeof(e));
        e.dir_items = -1;
        snprintf(e.full_path, sizeof(e.full_path), "%.4095s", line);
        const char *rel = line;
        if (strncmp(line, root_path, rlen) == 0 && line[rlen] == '/') rel = line + rlen + 1;
        snprintf(e.name, sizeof(e.name), "%.255s", rel);

        e.is_symlink = S_ISLNK(st.st_mode);
        if (e.is_symlink) {
            struct stat tst;
            if (stat(line, &tst) == 0) st = tst;
            else e.is_broken_link = true;
        }
        e.mode = st.st_mode;
        e.size = st.st_size;
        e.mtime = st.st_mtim.tv_sec;
        e.mtime_nsec = st.st_mtim.tv_nsec;
        e.is_dir = S_ISDIR(st.st_mode);
        e.is_exec = (!e.is_dir && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH)) != 0);
        e.is_hidden = false;

        if (e.is_dir) {
            snprintf(e.mime, sizeof(e.mime), "inode/directory");
            const char *base = strrchr(e.full_path, '/');
            snprintf(e.icon_name, sizeof(e.icon_name), "%s",
                     icons_name_for_dir(e.full_path, base ? base + 1 : e.name));
        } else {
            const char *base = strrchr(e.full_path, '/');
            const char *m = mime_detect(mdb, e.full_path, base ? base + 1 : e.name, false);
            snprintf(e.mime, sizeof(e.mime), "%s", m ? m : "application/octet-stream");
            snprintf(e.icon_name, sizeof(e.icon_name), "%s",
                     icons_name_for_mime(e.mime, e.name, e.is_exec));
        }
        dirlist_push(dl, &e);
    }

    fclose(f);
    waitpid(pid, NULL, 0);
    dirlist_rebuild_view(dl);
    return true;
}

void fs_format_size(off_t bytes, char *out, size_t out_sz) {
    if (bytes < 0) {
        snprintf(out, out_sz, "\xe2\x80\x94");
        return;
    }
    if (bytes < 1024) {
        snprintf(out, out_sz, "%lld B", (long long)bytes);
        return;
    }
    static const char *units[] = { "KiB", "MiB", "GiB", "TiB" };
    double v = (double)bytes / 1024.0;
    int u = 0;
    while (v >= 1024.0 && u < 3) {
        v /= 1024.0;
        u++;
    }
    if (v >= 100.0) snprintf(out, out_sz, "%.0f %s", v, units[u]);
    else snprintf(out, out_sz, "%.1f %s", v, units[u]);
}

void fs_format_time(time_t t, char *out, size_t out_sz) {
    if (t <= 0) {
        snprintf(out, out_sz, "\xe2\x80\x94");
        return;
    }
    time_t now = time(NULL);
    struct tm tm_now, tm_val;
    localtime_r(&now, &tm_now);
    localtime_r(&t, &tm_val);

    if (tm_val.tm_year == tm_now.tm_year && tm_val.tm_yday == tm_now.tm_yday) {
        strftime(out, out_sz, "Today %H:%M", &tm_val);
    } else if (tm_val.tm_year == tm_now.tm_year) {
        strftime(out, out_sz, "%b %d %H:%M", &tm_val);
    } else {
        strftime(out, out_sz, "%Y-%m-%d", &tm_val);
    }
}

void fs_format_time_full(time_t t, char *out, size_t out_sz) {
    if (t <= 0) {
        snprintf(out, out_sz, "\xe2\x80\x94");
        return;
    }
    struct tm tm_val;
    localtime_r(&t, &tm_val);
    strftime(out, out_sz, "%b %d, %Y  %H:%M", &tm_val);
}

bool fs_stat_times(const char *path, time_t *btime_out, time_t *mtime_out,
                   time_t *atime_out, uint64_t *disk_bytes_out) {
    if (btime_out) *btime_out = 0;
    if (mtime_out) *mtime_out = 0;
    if (atime_out) *atime_out = 0;
    if (disk_bytes_out) *disk_bytes_out = 0;
    if (!path || !*path) return false;

    struct statx stx;
    memset(&stx, 0, sizeof(stx));
    if (statx(AT_FDCWD, path, AT_SYMLINK_NOFOLLOW,
              STATX_BTIME | STATX_MTIME | STATX_ATIME | STATX_BLOCKS, &stx) == 0) {
        if (btime_out && (stx.stx_mask & STATX_BTIME)) *btime_out = (time_t)stx.stx_btime.tv_sec;
        if (mtime_out && (stx.stx_mask & STATX_MTIME)) *mtime_out = (time_t)stx.stx_mtime.tv_sec;
        if (atime_out && (stx.stx_mask & STATX_ATIME)) *atime_out = (time_t)stx.stx_atime.tv_sec;
        if (disk_bytes_out && (stx.stx_mask & STATX_BLOCKS)) *disk_bytes_out = (uint64_t)stx.stx_blocks * 512ULL;
        return true;
    }
    struct stat st;
    if (lstat(path, &st) == 0) {
        if (mtime_out) *mtime_out = st.st_mtim.tv_sec;
        if (atime_out) *atime_out = st.st_atim.tv_sec;
        if (disk_bytes_out) *disk_bytes_out = (uint64_t)st.st_blocks * 512ULL;
        return true;
    }
    return false;
}

static void unescape_mount_str(const char *src, char *dst, size_t dst_sz) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
        if (src[i] == '\\' && src[i + 1] >= '0' && src[i + 1] <= '7' &&
            src[i + 2] >= '0' && src[i + 2] <= '7' &&
            src[i + 3] >= '0' && src[i + 3] <= '7') {
            int val = (src[i + 1] - '0') * 64 + (src[i + 2] - '0') * 8 + (src[i + 3] - '0');
            dst[j++] = (char)val;
            i += 3;
        } else {
            dst[j++] = src[i];
        }
    }
    dst[j] = '\0';
}

bool fs_volume_info(const char *path, FsVolumeInfo *out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!path || !*path) return false;

    char real[PATH_MAX];
    if (!realpath(path, real)) {
        snprintf(real, sizeof(real), "%.4095s", path);
    }

    struct statvfs sv;
    if (statvfs(real, &sv) != 0 || sv.f_blocks == 0) return false;
    uint64_t fr = sv.f_frsize ? (uint64_t)sv.f_frsize : (uint64_t)sv.f_bsize;
    out->total_bytes = (uint64_t)sv.f_blocks * fr;
    out->free_bytes = (uint64_t)sv.f_bavail * fr;
    out->used_bytes = (out->total_bytes > out->free_bytes) ? (out->total_bytes - out->free_bytes) : 0;
    out->used_frac = (out->total_bytes > 0) ? (double)out->used_bytes / (double)out->total_bytes : 0.0;
    if (out->used_frac < 0.0) out->used_frac = 0.0;
    if (out->used_frac > 1.0) out->used_frac = 1.0;

    /* Longest-prefix lookup in /proc/self/mountinfo */
    FILE *f = fopen("/proc/self/mountinfo", "r");
    size_t best_len = 0;
    if (f) {
        char line[2048];
        while (fgets(line, sizeof(line), f)) {
            char *sep = strstr(line, " - ");
            if (!sep) continue;
            *sep = '\0';
            const char *after = sep + 3;

            /* Field 5 before " - " is mount point */
            char *tok = line;
            char *mp_raw = NULL;
            for (int fld = 0; fld < 5; fld++) {
                char *sp = strchr(tok, ' ');
                if (!sp) { mp_raw = NULL; break; }
                if (fld == 4) { *sp = '\0'; mp_raw = tok; break; }
                tok = sp + 1;
            }
            if (!mp_raw) continue;

            char mp[PATH_MAX];
            unescape_mount_str(mp_raw, mp, sizeof(mp));
            size_t mpl = strlen(mp);
            bool match = (mpl == 1 && mp[0] == '/') ||
                         (strncmp(real, mp, mpl) == 0 && (real[mpl] == '/' || real[mpl] == '\0'));
            if (!match || mpl < best_len) continue;

            char fst[64] = {0}, dev[256] = {0};
            if (sscanf(after, "%63s %255s", fst, dev) == 2) {
                best_len = mpl;
                snprintf(out->fstype, sizeof(out->fstype), "%.31s", fst);
                snprintf(out->mount_point, sizeof(out->mount_point), "%s", mp);
                unescape_mount_str(dev, out->device, sizeof(out->device));
            }
        }
        fclose(f);
    }
    if (!out->mount_point[0]) snprintf(out->mount_point, sizeof(out->mount_point), "/");
    out->valid = true;
    return true;
}

void fs_format_perms(mode_t m, char *out, size_t out_sz) {
    char p[11];
    p[0] = S_ISDIR(m) ? 'd' : (S_ISLNK(m) ? 'l' : '-');
    p[1] = (m & S_IRUSR) ? 'r' : '-';
    p[2] = (m & S_IWUSR) ? 'w' : '-';
    p[3] = (m & S_IXUSR) ? 'x' : '-';
    p[4] = (m & S_IRGRP) ? 'r' : '-';
    p[5] = (m & S_IWGRP) ? 'w' : '-';
    p[6] = (m & S_IXGRP) ? 'x' : '-';
    p[7] = (m & S_IROTH) ? 'r' : '-';
    p[8] = (m & S_IWOTH) ? 'w' : '-';
    p[9] = (m & S_IXOTH) ? 'x' : '-';
    p[10] = '\0';
    snprintf(out, out_sz, "%s (%04o)", p, (unsigned)(m & 07777));
}

bool fs_watch_init(FsWatcher *w) {
    memset(w, 0, sizeof(*w));
    w->wd = -1;
    w->inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    return w->inotify_fd >= 0;
}

void fs_watch_clear(FsWatcher *w) {
    if (w->inotify_fd >= 0 && w->wd >= 0) {
        inotify_rm_watch(w->inotify_fd, w->wd);
        w->wd = -1;
        w->watched_path[0] = '\0';
    }
}

void fs_watch_set(FsWatcher *w, const char *path) {
    if (w->inotify_fd < 0 || !path || !*path) return;
    if (w->wd >= 0 && strcmp(w->watched_path, path) == 0) return;
    fs_watch_clear(w);
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                    IN_ATTRIB | IN_CLOSE_WRITE | IN_DELETE_SELF | IN_MOVE_SELF;
    w->wd = inotify_add_watch(w->inotify_fd, path, mask);
    if (w->wd >= 0) {
        snprintf(w->watched_path, sizeof(w->watched_path), "%s", path);
    }
}

bool fs_watch_drain(FsWatcher *w) {
    if (w->inotify_fd < 0) return false;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool changed = false;
    for (;;) {
        ssize_t n = read(w->inotify_fd, buf, sizeof(buf));
        if (n <= 0) break;
        changed = true;
    }
    return changed;
}

void fs_watch_destroy(FsWatcher *w) {
    fs_watch_clear(w);
    if (w->inotify_fd >= 0) close(w->inotify_fd);
    w->inotify_fd = -1;
}

#define _GNU_SOURCE
#include "ops.h"
#include "arc.h"
#include "trash.h"
#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define MAX_UNDO 32

typedef enum {
    UNDO_RENAME = 1,
    UNDO_MOVE,
    UNDO_TRASH,
} UndoKind;

typedef struct {
    UndoKind kind;
    int count;
    char **a; /* old_path or trash_info_path */
    char **b; /* new_path */
} UndoBatch;

struct OpsManager {
    pthread_t thr;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int evfd;
    bool quit;

    /* Active job spec */
    bool has_job;
    OpKind kind;
    char **srcs;
    int src_count;
    char dst_dir[PATH_MAX];
    char arc_path[PATH_MAX];
    char arc_subpath[PATH_MAX];
    char arc_pass[256];

    bool cancel;
    ConflictChoice conflict_choice;
    bool conflict_apply_all;

    OpProgress prog;

    UndoBatch undo[MAX_UNDO];
    int undo_count;

    /* Independent cancellable async directory-stats worker (Properties modal) */
    pthread_t stats_thr;
    bool stats_thr_valid;
    pthread_mutex_t stats_mu;
    _Atomic bool stats_cancel;
    DirStatsProgress stats_prog;
};

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void notify_ui(OpsManager *om) {
    uint64_t one = 1;
    ssize_t r = write(om->evfd, &one, sizeof(one));
    (void)r;
}

static void undo_batch_free(UndoBatch *u) {
    for (int i = 0; i < u->count; i++) {
        free(u->a[i]);
        free(u->b[i]);
    }
    free(u->a);
    free(u->b);
    memset(u, 0, sizeof(*u));
}

static void undo_push_batch_locked(OpsManager *om, UndoBatch *batch) {
    if (!batch || batch->count <= 0) return;
    if (om->undo_count == MAX_UNDO) {
        undo_batch_free(&om->undo[0]);
        memmove(&om->undo[0], &om->undo[1], sizeof(UndoBatch) * (MAX_UNDO - 1));
        om->undo_count--;
    }
    om->undo[om->undo_count++] = *batch;
    memset(batch, 0, sizeof(*batch));
}

static void undo_batch_add(UndoBatch *u, UndoKind k, const char *a, const char *b) {
    u->kind = k;
    int nc = u->count + 1;
    char **na = realloc(u->a, (size_t)nc * sizeof(char *));
    char **nb = realloc(u->b, (size_t)nc * sizeof(char *));
    if (!na || !nb) return;
    u->a = na;
    u->b = nb;
    u->a[u->count] = strdup(a ? a : "");
    u->b[u->count] = strdup(b ? b : "");
    u->count = nc;
}

static void undo_push_single_locked(OpsManager *om, UndoKind k, const char *a, const char *b) {
    UndoBatch u = {0};
    undo_batch_add(&u, k, a, b);
    undo_push_batch_locked(om, &u);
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

static void make_unique_path(const char *dst, char *out, size_t out_sz) {
    struct stat st;
    if (lstat(dst, &st) != 0) {
        snprintf(out, out_sz, "%s", dst);
        return;
    }
    const char *slash = strrchr(dst, '/');
    const char *base = slash ? slash + 1 : dst;
    const char *dot = strrchr(base, '.');
    char stem[PATH_MAX], ext[128] = {0};
    if (dot && dot > base && strlen(dot) < sizeof(ext)) {
        size_t sl = (size_t)(dot - dst);
        if (sl >= sizeof(stem)) sl = sizeof(stem) - 1;
        memcpy(stem, dst, sl);
        stem[sl] = '\0';
        snprintf(ext, sizeof(ext), "%s", dot);
    } else {
        snprintf(stem, sizeof(stem), "%s", dst);
    }
    for (int i = 2; i < 10000; i++) {
        snprintf(out, out_sz, "%.3900s (%d)%s", stem, i, ext);
        if (lstat(out, &st) != 0) return;
    }
    snprintf(out, out_sz, "%.3900s.copy", dst);
}

static uint64_t calc_tree_bytes(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) return 0;
    if (!S_ISDIR(st.st_mode)) return S_ISREG(st.st_mode) ? (uint64_t)st.st_size : 0;
    DIR *d = opendir(path);
    if (!d) return 0;
    uint64_t total = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%.3800s/%s", path, de->d_name);
        total += calc_tree_bytes(child);
    }
    closedir(d);
    return total;
}

static bool unlink_rec_fd(int dirfd, const char *name, const bool *cancel) {
    if (cancel && *cancel) return false;
    struct stat st;
    if (fstatat(dirfd, name, &st, AT_SYMLINK_NOFOLLOW) != 0) return errno == ENOENT;
    if (!S_ISDIR(st.st_mode)) return unlinkat(dirfd, name, 0) == 0 || errno == ENOENT;

    int cfd = openat(dirfd, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (cfd < 0) return false;
    DIR *d = fdopendir(cfd);
    if (!d) { close(cfd); return false; }
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
        if (!unlink_rec_fd(cfd, de->d_name, cancel)) ok = false;
    }
    closedir(d);
    if (unlinkat(dirfd, name, AT_REMOVEDIR) != 0 && errno != ENOENT) ok = false;
    return ok;
}

static bool unlink_rec(const char *path, const bool *cancel) {
    if (cancel && *cancel) return false;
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
        if (!unlink_rec_fd(fd, de->d_name, cancel)) ok = false;
    }
    closedir(d);
    if (rmdir(path) != 0 && errno != ENOENT) ok = false;
    return ok;
}

static ConflictChoice ask_conflict(OpsManager *om, const char *src, const char *dst) {
    pthread_mutex_lock(&om->mu);
    if (om->cancel) {
        pthread_mutex_unlock(&om->mu);
        return CONFLICT_CANCEL;
    }
    if (om->conflict_apply_all && om->conflict_choice != CONFLICT_PENDING) {
        ConflictChoice c = om->conflict_choice;
        pthread_mutex_unlock(&om->mu);
        return c;
    }
    om->prog.waiting_conflict = true;
    snprintf(om->prog.conflict_src, sizeof(om->prog.conflict_src), "%s", src);
    snprintf(om->prog.conflict_dst, sizeof(om->prog.conflict_dst), "%s", dst);
    om->conflict_choice = CONFLICT_PENDING;
    notify_ui(om);

    while (om->conflict_choice == CONFLICT_PENDING && !om->cancel && !om->quit) {
        pthread_cond_wait(&om->cv, &om->mu);
    }
    om->prog.waiting_conflict = false;
    ConflictChoice c = om->cancel ? CONFLICT_CANCEL : om->conflict_choice;
    if (!om->conflict_apply_all) om->conflict_choice = CONFLICT_PENDING;
    pthread_mutex_unlock(&om->mu);
    return c;
}

static bool copy_file_data(OpsManager *om, const char *src, const char *dst,
                           const struct stat *st, double t0, char *err, size_t err_sz) {
    int in_fd = open(src, O_RDONLY | O_CLOEXEC);
    if (in_fd < 0) {
        snprintf(err, err_sz, "Read %.120s: %.80s", src, strerror(errno));
        return false;
    }
    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, st->st_mode & 0777);
    if (out_fd < 0) {
        int e = errno;
        close(in_fd);
        snprintf(err, err_sz, "Write %.120s: %.80s", dst, strerror(e));
        return false;
    }

    const size_t chunk = 256 * 1024;
    char *buf = NULL;
    bool use_cfr = true;
    double last_notify = now_sec();
    bool ok = true;

    for (;;) {
        pthread_mutex_lock(&om->mu);
        bool cancelled = om->cancel || om->quit;
        pthread_mutex_unlock(&om->mu);
        if (cancelled) { ok = false; break; }

        ssize_t n = 0;
        if (use_cfr) {
            n = copy_file_range(in_fd, NULL, out_fd, NULL, chunk, 0);
            if (n < 0 && (errno == EXDEV || errno == EINVAL || errno == ENOSYS || errno == EOPNOTSUPP)) {
                use_cfr = false;
                continue;
            }
            if (n < 0) {
                snprintf(err, err_sz, "Copy failed: %s", strerror(errno));
                ok = false;
                break;
            }
            if (n == 0) break;
        } else {
            if (!buf) {
                buf = malloc(chunk);
                if (!buf) { ok = false; break; }
            }
            n = read(in_fd, buf, chunk);
            if (n < 0) {
                if (errno == EINTR) continue;
                snprintf(err, err_sz, "Read error: %s", strerror(errno));
                ok = false;
                break;
            }
            if (n == 0) break;
            ssize_t off = 0;
            while (off < n) {
                ssize_t w = write(out_fd, buf + off, (size_t)(n - off));
                if (w < 0) {
                    if (errno == EINTR) continue;
                    snprintf(err, err_sz, "Write error: %s", strerror(errno));
                    ok = false;
                    break;
                }
                off += w;
            }
            if (!ok) break;
        }

        double now = now_sec();
        pthread_mutex_lock(&om->mu);
        om->prog.bytes_done += (uint64_t)n;
        double dt = now - t0;
        if (dt > 0.05) om->prog.speed_bps = (double)om->prog.bytes_done / dt;
        pthread_mutex_unlock(&om->mu);
        if (now - last_notify >= 0.04) {
            last_notify = now;
            notify_ui(om);
        }
    }

    free(buf);
    if (ok) {
        struct timespec times[2] = { st->st_atim, st->st_mtim };
        futimens(out_fd, times);
    }
    close(out_fd);
    close(in_fd);
    if (!ok) unlink(dst);
    return ok;
}

static bool copy_entry_rec(OpsManager *om, const char *src, const char *dst,
                           double t0, char *err, size_t err_sz) {
    struct stat st;
    if (lstat(src, &st) != 0) {
        snprintf(err, err_sz, "Stat %s: %s", src, strerror(errno));
        return false;
    }

    /* Prevent copying a directory inside itself */
    size_t slen = strlen(src);
    if (S_ISDIR(st.st_mode) && strncmp(dst, src, slen) == 0 && (dst[slen] == '/' || dst[slen] == '\0')) {
        snprintf(err, err_sz, "Cannot copy directory into itself");
        return false;
    }

    char target[PATH_MAX];
    snprintf(target, sizeof(target), "%s", dst);

    struct stat dst_st;
    if (lstat(target, &dst_st) == 0) {
        if (strcmp(src, target) == 0) {
            /* Pasting into the same folder auto-duplicates cleanly (file (2).ext) */
            make_unique_path(target, target, sizeof(target));
        } else if (!(S_ISDIR(st.st_mode) && S_ISDIR(dst_st.st_mode))) {
            ConflictChoice ch = ask_conflict(om, src, target);
            if (ch == CONFLICT_SKIP) return true;
            if (ch == CONFLICT_CANCEL) return false;
            if (ch == CONFLICT_RENAME) make_unique_path(target, target, sizeof(target));
            else if (ch == CONFLICT_OVERWRITE) unlink_rec(target, NULL);
        }
    }

    if (S_ISLNK(st.st_mode)) {
        char link_tgt[PATH_MAX];
        ssize_t n = readlink(src, link_tgt, sizeof(link_tgt) - 1);
        if (n < 0) return false;
        link_tgt[n] = '\0';
        unlink(target);
        return symlink(link_tgt, target) == 0;
    }

    if (S_ISREG(st.st_mode)) {
        return copy_file_data(om, src, target, &st, t0, err, err_sz);
    }

    if (S_ISDIR(st.st_mode)) {
        if (mkdir(target, st.st_mode & 0777) != 0 && errno != EEXIST) {
            snprintf(err, err_sz, "Mkdir %.120s: %.80s", target, strerror(errno));
            return false;
        }
        DIR *d = opendir(src);
        if (!d) return false;
        bool ok = true;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char cs[PATH_MAX], cd[PATH_MAX];
            snprintf(cs, sizeof(cs), "%.3800s/%s", src, de->d_name);
            snprintf(cd, sizeof(cd), "%.3800s/%s", target, de->d_name);
            if (!copy_entry_rec(om, cs, cd, t0, err, err_sz)) { ok = false; break; }
        }
        closedir(d);
        return ok;
    }
    return true;
}

/* Safe archive extraction with automatic tar-bomb single-root folder wrap & '..' guard */
static bool extract_archive(OpsManager *om, const char *arc_path, const char *dst_dir,
                            char *err, size_t err_sz) {
    /* First pass: inspect top-level names to prevent tar-bombing */
    struct archive *a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    if (archive_read_open_filename(a, arc_path, 65536) != ARCHIVE_OK) {
        snprintf(err, err_sz, "Archive open: %s", archive_error_string(a));
        archive_read_free(a);
        return false;
    }

    char first_root[256] = {0};
    bool single_root = true;
    int entry_count = 0;
    struct archive_entry *entry;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        const char *p = archive_entry_pathname(entry);
        if (!p) continue;
        while (*p == '/' || (p[0] == '.' && p[1] == '/')) p += (*p == '/') ? 1 : 2;
        if (!*p) continue;
        const char *sl = strchr(p, '/');
        char root[256];
        size_t rl = sl ? (size_t)(sl - p) : strlen(p);
        if (rl >= sizeof(root)) rl = sizeof(root) - 1;
        memcpy(root, p, rl);
        root[rl] = '\0';
        if (!first_root[0]) snprintf(first_root, sizeof(first_root), "%s", root);
        else if (strcmp(first_root, root) != 0) single_root = false;
        entry_count++;
        archive_read_data_skip(a);
    }
    archive_read_free(a);

    char out_root[PATH_MAX];
    if (!single_root && entry_count > 1) {
        const char *base = strrchr(arc_path, '/');
        base = base ? base + 1 : arc_path;
        char stem[256];
        snprintf(stem, sizeof(stem), "%s", base);
        char *d = strrchr(stem, '.');
        if (d && d > stem) {
            *d = '\0';
            char *d2 = strrchr(stem, '.');
            if (d2 && strcmp(d2, ".tar") == 0) *d2 = '\0';
        }
        char cand[PATH_MAX];
        snprintf(cand, sizeof(cand), "%.3800s/%s", dst_dir, stem[0] ? stem : "extracted");
        make_unique_path(cand, out_root, sizeof(out_root));
        mkdir_p(out_root, 0755);
    } else {
        snprintf(out_root, sizeof(out_root), "%s", dst_dir);
    }

    /* Second pass: extract safely */
    a = archive_read_new();
    archive_read_support_filter_all(a);
    archive_read_support_format_all(a);
    struct archive *ext = archive_write_disk_new();
    archive_write_disk_set_options(ext, ARCHIVE_EXTRACT_TIME | ARCHIVE_EXTRACT_PERM |
                                        ARCHIVE_EXTRACT_SECURE_NODOTDOT | ARCHIVE_EXTRACT_SECURE_SYMLINKS);
    archive_write_disk_set_standard_lookup(ext);

    if (archive_read_open_filename(a, arc_path, 65536) != ARCHIVE_OK) {
        snprintf(err, err_sz, "Archive open: %s", archive_error_string(a));
        archive_read_free(a);
        archive_write_free(ext);
        return false;
    }

    bool ok = true;
    int done = 0;
    while (archive_read_next_header(a, &entry) == ARCHIVE_OK) {
        pthread_mutex_lock(&om->mu);
        bool cancelled = om->cancel || om->quit;
        pthread_mutex_unlock(&om->mu);
        if (cancelled) { ok = false; break; }

        const char *p = archive_entry_pathname(entry);
        if (!p) continue;
        while (*p == '/') p++;
        if (strstr(p, "..") != NULL) continue; /* extra traversal defense */

        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%.2000s/%.2000s", out_root, p);
        archive_entry_set_pathname(entry, full);

        if (archive_write_header(ext, entry) == ARCHIVE_OK && archive_entry_size(entry) > 0) {
            const void *buff;
            size_t sz;
            la_int64_t off;
            while (archive_read_data_block(a, &buff, &sz, &off) == ARCHIVE_OK) {
                if (archive_write_data_block(ext, buff, sz, off) != ARCHIVE_OK) {
                    snprintf(err, err_sz, "Extract write error");
                    ok = false;
                    break;
                }
            }
        }
        archive_write_finish_entry(ext);
        done++;
        if ((done & 7) == 0) {
            pthread_mutex_lock(&om->mu);
            om->prog.items_done = done;
            om->prog.items_total = entry_count;
            pthread_mutex_unlock(&om->mu);
            notify_ui(om);
        }
        if (!ok) break;
    }

    archive_read_free(a);
    archive_write_free(ext);
    return ok;
}

static void add_path_to_archive(struct archive *a, const char *full_path, const char *rel_name) {
    struct stat st;
    if (lstat(full_path, &st) != 0) return;

    struct archive_entry *entry = archive_entry_new();
    archive_entry_set_pathname(entry, rel_name);
    archive_entry_copy_stat(entry, &st);

    if (S_ISLNK(st.st_mode)) {
        char tgt[PATH_MAX];
        ssize_t n = readlink(full_path, tgt, sizeof(tgt) - 1);
        if (n >= 0) {
            tgt[n] = '\0';
            archive_entry_set_symlink(entry, tgt);
        }
        archive_write_header(a, entry);
        archive_entry_free(entry);
        return;
    }

    archive_write_header(a, entry);
    if (S_ISREG(st.st_mode)) {
        int fd = open(full_path, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            char buf[65536];
            ssize_t n;
            while ((n = read(fd, buf, sizeof(buf))) > 0) {
                archive_write_data(a, buf, (size_t)n);
            }
            close(fd);
        }
    }
    archive_entry_free(entry);

    if (S_ISDIR(st.st_mode)) {
        DIR *d = opendir(full_path);
        if (!d) return;
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char cp[PATH_MAX], cr[PATH_MAX];
            snprintf(cp, sizeof(cp), "%.3800s/%s", full_path, de->d_name);
            snprintf(cr, sizeof(cr), "%.3800s/%s", rel_name, de->d_name);
            add_path_to_archive(a, cp, cr);
        }
        closedir(d);
    }
}

static bool compress_archive(OpsManager *om, bool is_zip, char **srcs, int cnt,
                             const char *dst_dir, char *err, size_t err_sz) {
    if (cnt <= 0) return false;
    const char *base = strrchr(srcs[0], '/');
    base = (base && base[1]) ? base + 1 : "archive";
    char cand[PATH_MAX], out[PATH_MAX];
    snprintf(cand, sizeof(cand), "%.3800s/%s%s", dst_dir,
             (cnt == 1) ? base : "archive", is_zip ? ".zip" : ".tar.zst");
    make_unique_path(cand, out, sizeof(out));

    struct archive *a = archive_write_new();
    if (is_zip) {
        archive_write_set_format_zip(a);
    } else {
        archive_write_add_filter_zstd(a);
        archive_write_set_format_pax_restricted(a);
    }
    if (archive_write_open_filename(a, out) != ARCHIVE_OK) {
        snprintf(err, err_sz, "Archive create: %s", archive_error_string(a));
        archive_write_free(a);
        return false;
    }

    for (int i = 0; i < cnt; i++) {
        pthread_mutex_lock(&om->mu);
        bool cancelled = om->cancel || om->quit;
        om->prog.items_done = i;
        pthread_mutex_unlock(&om->mu);
        notify_ui(om);
        if (cancelled) {
            archive_write_free(a);
            unlink(out);
            return false;
        }
        const char *b = strrchr(srcs[i], '/');
        b = (b && b[1]) ? b + 1 : srcs[i];
        add_path_to_archive(a, srcs[i], b);
    }
    archive_write_close(a);
    archive_write_free(a);
    return true;
}

static void *ops_thread_main(void *arg) {
    OpsManager *om = arg;
    for (;;) {
        pthread_mutex_lock(&om->mu);
        while (!om->has_job && !om->quit) pthread_cond_wait(&om->cv, &om->mu);
        if (om->quit) {
            pthread_mutex_unlock(&om->mu);
            break;
        }
        OpKind kind = om->kind;
        char **srcs = om->srcs;
        int cnt = om->src_count;
        char dst_dir[PATH_MAX], arc_path[PATH_MAX], arc_sub[PATH_MAX], arc_pass[256];
        snprintf(dst_dir, sizeof(dst_dir), "%s", om->dst_dir);
        snprintf(arc_path, sizeof(arc_path), "%s", om->arc_path);
        snprintf(arc_sub, sizeof(arc_sub), "%s", om->arc_subpath);
        snprintf(arc_pass, sizeof(arc_pass), "%s", om->arc_pass);
        om->srcs = NULL;
        om->src_count = 0;
        om->has_job = false;
        om->cancel = false;
        om->conflict_apply_all = false;
        om->conflict_choice = CONFLICT_PENDING;

        memset(&om->prog, 0, sizeof(om->prog));
        om->prog.active = true;
        om->prog.kind = kind;
        om->prog.items_total = cnt;
        const char *verb = "Working";
        switch (kind) {
        case OP_COPY:            verb = "Copying"; break;
        case OP_MOVE:            verb = "Moving"; break;
        case OP_TRASH:           verb = "Moving to Trash"; break;
        case OP_DELETE_PERM:     verb = "Deleting"; break;
        case OP_RESTORE_TRASH:   verb = "Restoring"; break;
        case OP_EMPTY_TRASH:     verb = "Emptying Trash"; break;
        case OP_EXTRACT:         verb = "Extracting"; break;
        case OP_COMPRESS_ZIP:    verb = "Compressing (.zip)"; break;
        case OP_COMPRESS_TARZST: verb = "Compressing (.tar.zst)"; break;
        case OP_ARC_EXTRACT_SEL: verb = "Extracting from archive"; break;
        case OP_ARC_ADD:         verb = "Adding to archive"; break;
        case OP_ARC_DELETE:      verb = "Removing from archive"; break;
        default: break;
        }
        snprintf(om->prog.label, sizeof(om->prog.label), "%s", verb);
        pthread_mutex_unlock(&om->mu);
        notify_ui(om);

        double t0 = now_sec();
        char err[256] = {0};
        bool ok = true;
        UndoBatch batch = {0};

        if (kind == OP_COPY || kind == OP_MOVE) {
            uint64_t total = 0;
            for (int i = 0; i < cnt; i++) total += calc_tree_bytes(srcs[i]);
            pthread_mutex_lock(&om->mu);
            om->prog.bytes_total = total;
            pthread_mutex_unlock(&om->mu);
            notify_ui(om);
        }

        if (kind == OP_EMPTY_TRASH) {
            ok = trash_empty_all(err, sizeof(err));
        } else if (kind == OP_COMPRESS_ZIP || kind == OP_COMPRESS_TARZST) {
            ok = compress_archive(om, kind == OP_COMPRESS_ZIP, srcs, cnt, dst_dir, err, sizeof(err));
        } else if (kind == OP_ARC_EXTRACT_SEL) {
            int done = 0;
            ok = arc_extract_selected(arc_path, srcs, cnt, dst_dir, arc_pass, &om->cancel, &done, err, sizeof(err));
        } else if (kind == OP_ARC_ADD) {
            ok = arc_modify_add(arc_path, arc_sub, srcs, cnt, arc_pass, &om->cancel, err, sizeof(err));
        } else if (kind == OP_ARC_DELETE) {
            ok = arc_modify_delete(arc_path, srcs, cnt, arc_pass, &om->cancel, err, sizeof(err));
        } else {
            for (int i = 0; i < cnt && ok; i++) {
                pthread_mutex_lock(&om->mu);
                bool cancelled = om->cancel || om->quit;
                om->prog.items_done = i;
                pthread_mutex_unlock(&om->mu);
                notify_ui(om);
                if (cancelled) { ok = false; break; }

                const char *s = srcs[i];
                const char *base = strrchr(s, '/');
                base = (base && base[1]) ? base + 1 : s;
                char dst[PATH_MAX];
                if (strcmp(dst_dir, "/") == 0) snprintf(dst, sizeof(dst), "/%s", base);
                else snprintf(dst, sizeof(dst), "%.3800s/%s", dst_dir, base);

                if (kind == OP_COPY) {
                    ok = copy_entry_rec(om, s, dst, t0, err, sizeof(err));
                } else if (kind == OP_MOVE) {
                    if (strcmp(s, dst) == 0) continue;
                    char target[PATH_MAX];
                    snprintf(target, sizeof(target), "%s", dst);
                    struct stat dst_st;
                    if (lstat(target, &dst_st) == 0) {
                        ConflictChoice ch = ask_conflict(om, s, target);
                        if (ch == CONFLICT_SKIP) continue;
                        if (ch == CONFLICT_CANCEL) { ok = false; break; }
                        if (ch == CONFLICT_RENAME) make_unique_path(target, target, sizeof(target));
                        else if (ch == CONFLICT_OVERWRITE) unlink_rec(target, NULL);
                    }
                    if (rename(s, target) == 0) {
                        undo_batch_add(&batch, UNDO_MOVE, s, target);
                    } else if (errno == EXDEV) {
                        if (copy_entry_rec(om, s, target, t0, err, sizeof(err))) {
                            unlink_rec(s, &om->cancel);
                        } else {
                            ok = false;
                        }
                    } else {
                        snprintf(err, sizeof(err), "Move failed: %s", strerror(errno));
                        ok = false;
                    }
                } else if (kind == OP_TRASH) {
                    char tinfo[PATH_MAX] = {0};
                    if (trash_move(s, tinfo, sizeof(tinfo), err, sizeof(err))) {
                        undo_batch_add(&batch, UNDO_TRASH, tinfo, s);
                    } else {
                        ok = false;
                    }
                } else if (kind == OP_DELETE_PERM) {
                    if (!unlink_rec(s, &om->cancel)) {
                        snprintf(err, sizeof(err), "Delete failed: %s", strerror(errno));
                        ok = false;
                    }
                } else if (kind == OP_RESTORE_TRASH) {
                    ok = trash_restore_by_info(s, NULL, 0, err, sizeof(err));
                } else if (kind == OP_EXTRACT) {
                    ok = extract_archive(om, s, dst_dir, err, sizeof(err));
                }
            }
        }

        for (int i = 0; i < cnt; i++) free(srcs[i]);
        free(srcs);

        pthread_mutex_lock(&om->mu);
        if (batch.count > 0) undo_push_batch_locked(om, &batch);
        else undo_batch_free(&batch);
        om->prog.active = false;
        om->prog.finished = true;
        om->prog.items_done = om->prog.items_total;
        om->prog.had_error = (!ok && !om->cancel);
        if (om->cancel) snprintf(om->prog.status_msg, sizeof(om->prog.status_msg), "Cancelled");
        else if (!ok) snprintf(om->prog.status_msg, sizeof(om->prog.status_msg), "%s", err[0] ? err : "Operation failed");
        else om->prog.status_msg[0] = '\0';
        pthread_mutex_unlock(&om->mu);
        notify_ui(om);
    }
    return NULL;
}

OpsManager *ops_create(void) {
    OpsManager *om = calloc(1, sizeof(*om));
    if (!om) return NULL;
    om->evfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (om->evfd < 0) { free(om); return NULL; }
    pthread_mutex_init(&om->mu, NULL);
    pthread_cond_init(&om->cv, NULL);
    pthread_mutex_init(&om->stats_mu, NULL);
    atomic_init(&om->stats_cancel, false);
    if (pthread_create(&om->thr, NULL, ops_thread_main, om) != 0) {
        close(om->evfd);
        pthread_mutex_destroy(&om->mu);
        pthread_cond_destroy(&om->cv);
        pthread_mutex_destroy(&om->stats_mu);
        free(om);
        return NULL;
    }
    return om;
}

void ops_destroy(OpsManager *om) {
    if (!om) return;
    ops_dir_stats_cancel(om);
    pthread_mutex_lock(&om->mu);
    om->quit = true;
    om->cancel = true;
    pthread_cond_broadcast(&om->cv);
    pthread_mutex_unlock(&om->mu);
    pthread_join(om->thr, NULL);
    for (int i = 0; i < om->src_count; i++) free(om->srcs[i]);
    free(om->srcs);
    for (int i = 0; i < om->undo_count; i++) undo_batch_free(&om->undo[i]);
    close(om->evfd);
    pthread_mutex_destroy(&om->mu);
    pthread_cond_destroy(&om->cv);
    pthread_mutex_destroy(&om->stats_mu);
    free(om);
}

int ops_get_eventfd(const OpsManager *om) { return om ? om->evfd : -1; }

void ops_drain_eventfd(OpsManager *om) {
    if (!om || om->evfd < 0) return;
    uint64_t v;
    while (read(om->evfd, &v, sizeof(v)) > 0) {}
}

bool ops_start(OpsManager *om, OpKind kind, char **src_paths, int src_count, const char *dst_dir) {
    if (!om) return false;
    pthread_mutex_lock(&om->mu);
    if (om->prog.active || om->has_job) {
        pthread_mutex_unlock(&om->mu);
        return false;
    }
    char **dup = NULL;
    if (src_count > 0) {
        dup = calloc((size_t)src_count, sizeof(char *));
        if (!dup) { pthread_mutex_unlock(&om->mu); return false; }
        for (int i = 0; i < src_count; i++) dup[i] = strdup(src_paths[i]);
    }
    om->kind = kind;
    om->srcs = dup;
    om->src_count = src_count;
    snprintf(om->dst_dir, sizeof(om->dst_dir), "%s", dst_dir ? dst_dir : "");
    om->arc_path[0] = '\0';
    om->arc_subpath[0] = '\0';
    om->arc_pass[0] = '\0';
    om->has_job = true;
    om->prog.finished = false;
    pthread_cond_signal(&om->cv);
    pthread_mutex_unlock(&om->mu);
    return true;
}

bool ops_start_arc(OpsManager *om, OpKind kind, const char *arc_path, const char *arc_subpath,
                   const char *passphrase, char **items, int count, const char *dst_dir) {
    if (!om || !arc_path) return false;
    pthread_mutex_lock(&om->mu);
    if (om->prog.active || om->has_job) {
        pthread_mutex_unlock(&om->mu);
        return false;
    }
    char **dup = NULL;
    if (count > 0) {
        dup = calloc((size_t)count, sizeof(char *));
        if (!dup) { pthread_mutex_unlock(&om->mu); return false; }
        for (int i = 0; i < count; i++) dup[i] = strdup(items[i]);
    }
    om->kind = kind;
    om->srcs = dup;
    om->src_count = count;
    snprintf(om->dst_dir, sizeof(om->dst_dir), "%s", dst_dir ? dst_dir : "");
    snprintf(om->arc_path, sizeof(om->arc_path), "%s", arc_path);
    snprintf(om->arc_subpath, sizeof(om->arc_subpath), "%s", arc_subpath ? arc_subpath : "");
    snprintf(om->arc_pass, sizeof(om->arc_pass), "%.255s", passphrase ? passphrase : "");
    om->has_job = true;
    om->prog.finished = false;
    pthread_cond_signal(&om->cv);
    pthread_mutex_unlock(&om->mu);
    return true;
}

void ops_cancel(OpsManager *om) {
    if (!om) return;
    pthread_mutex_lock(&om->mu);
    om->cancel = true;
    pthread_cond_broadcast(&om->cv);
    pthread_mutex_unlock(&om->mu);
}

void ops_resolve_conflict(OpsManager *om, ConflictChoice choice, bool apply_all) {
    if (!om) return;
    pthread_mutex_lock(&om->mu);
    om->conflict_choice = choice;
    om->conflict_apply_all = apply_all;
    pthread_cond_broadcast(&om->cv);
    pthread_mutex_unlock(&om->mu);
}

void ops_get_progress(OpsManager *om, OpProgress *out) {
    if (!om || !out) return;
    pthread_mutex_lock(&om->mu);
    *out = om->prog;
    pthread_mutex_unlock(&om->mu);
}

void ops_clear_finished(OpsManager *om) {
    if (!om) return;
    pthread_mutex_lock(&om->mu);
    om->prog.finished = false;
    om->prog.had_error = false;
    om->prog.status_msg[0] = '\0';
    pthread_mutex_unlock(&om->mu);
}

bool ops_rename_sync(OpsManager *om, const char *old_path, const char *new_name,
                     char *out_new_path, size_t out_sz, char *err, size_t err_sz) {
    if (!old_path || !new_name || !*new_name || strchr(new_name, '/') != NULL) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid name");
        return false;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", old_path);
    char *sl = strrchr(dir, '/');
    char dst[PATH_MAX];
    if (!sl) snprintf(dst, sizeof(dst), "%s", new_name);
    else if (sl == dir) snprintf(dst, sizeof(dst), "/%s", new_name);
    else { *sl = '\0'; snprintf(dst, sizeof(dst), "%.3800s/%s", dir, new_name); }

    if (strcmp(old_path, dst) == 0) {
        if (out_new_path && out_sz) snprintf(out_new_path, out_sz, "%s", dst);
        return true;
    }
    struct stat st;
    if (lstat(dst, &st) == 0) {
        if (err && err_sz) snprintf(err, err_sz, "Target already exists");
        return false;
    }
    if (rename(old_path, dst) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Rename failed: %s", strerror(errno));
        return false;
    }
    if (om) {
        pthread_mutex_lock(&om->mu);
        undo_push_single_locked(om, UNDO_RENAME, old_path, dst);
        pthread_mutex_unlock(&om->mu);
    }
    if (out_new_path && out_sz) snprintf(out_new_path, out_sz, "%s", dst);
    return true;
}

bool ops_mkdir_sync(const char *parent_dir, const char *name,
                    char *out_path, size_t out_sz, char *err, size_t err_sz) {
    if (!parent_dir || !name || !*name || strchr(name, '/') != NULL) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid folder name");
        return false;
    }
    char dst[PATH_MAX];
    if (strcmp(parent_dir, "/") == 0) snprintf(dst, sizeof(dst), "/%s", name);
    else snprintf(dst, sizeof(dst), "%.3800s/%s", parent_dir, name);

    if (mkdir(dst, 0755) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Create folder failed: %s", strerror(errno));
        return false;
    }
    if (out_path && out_sz) snprintf(out_path, out_sz, "%s", dst);
    return true;
}

bool ops_mkfile_sync(const char *parent_dir, const char *name,
                     char *out_path, size_t out_sz, char *err, size_t err_sz) {
    if (!parent_dir || !name || !*name || strchr(name, '/') != NULL) {
        if (err && err_sz) snprintf(err, err_sz, "Invalid file name");
        return false;
    }
    char dst[PATH_MAX];
    if (strcmp(parent_dir, "/") == 0) snprintf(dst, sizeof(dst), "/%s", name);
    else snprintf(dst, sizeof(dst), "%.3800s/%s", parent_dir, name);

    int fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
    if (fd < 0) {
        if (err && err_sz) snprintf(err, err_sz, "Create file failed: %s", strerror(errno));
        return false;
    }
    close(fd);
    if (out_path && out_sz) snprintf(out_path, out_sz, "%s", dst);
    return true;
}

bool ops_toggle_exec_sync(const char *path, bool make_exec, char *err, size_t err_sz) {
    struct stat st;
    if (stat(path, &st) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "Stat failed: %s", strerror(errno));
        return false;
    }
    mode_t nm = make_exec ? (st.st_mode | S_IXUSR) : (st.st_mode & ~(mode_t)(S_IXUSR | S_IXGRP | S_IXOTH));
    if (chmod(path, nm & 07777) != 0) {
        if (err && err_sz) snprintf(err, err_sz, "chmod failed: %s", strerror(errno));
        return false;
    }
    return true;
}

bool ops_can_undo(OpsManager *om) {
    if (!om) return false;
    pthread_mutex_lock(&om->mu);
    bool r = om->undo_count > 0;
    pthread_mutex_unlock(&om->mu);
    return r;
}

bool ops_undo(OpsManager *om, char *msg, size_t msg_sz) {
    if (!om) return false;
    pthread_mutex_lock(&om->mu);
    if (om->undo_count == 0) {
        pthread_mutex_unlock(&om->mu);
        return false;
    }
    UndoBatch u = om->undo[--om->undo_count];
    pthread_mutex_unlock(&om->mu);

    char err[256] = {0};
    int ok_cnt = 0;
    for (int i = u.count - 1; i >= 0; i--) {
        if (u.kind == UNDO_RENAME || u.kind == UNDO_MOVE) {
            if (rename(u.b[i], u.a[i]) == 0) ok_cnt++;
            else if (!err[0]) snprintf(err, sizeof(err), "Undo failed: %s", strerror(errno));
        } else if (u.kind == UNDO_TRASH) {
            if (trash_restore_by_info(u.a[i], NULL, 0, err, sizeof(err))) ok_cnt++;
        }
    }

    bool all_ok = (ok_cnt == u.count && ok_cnt > 0);
    if (msg && msg_sz) {
        if (ok_cnt > 0) {
            if (u.kind == UNDO_RENAME) snprintf(msg, msg_sz, "Undid rename");
            else if (u.kind == UNDO_MOVE)
                snprintf(msg, msg_sz, "Undid move of %d item%s", ok_cnt, ok_cnt == 1 ? "" : "s");
            else
                snprintf(msg, msg_sz, "Restored %d item%s from Trash", ok_cnt, ok_cnt == 1 ? "" : "s");
        } else {
            snprintf(msg, msg_sz, "%s", err[0] ? err : "Undo failed");
        }
    }
    undo_batch_free(&u);
    return all_ok;
}

typedef struct {
    OpsManager *om;
    uint64_t bytes;
    uint64_t disk_bytes;
    int files;
    int dirs;
    uint64_t tick;
    double last_pub_sec;
} StatsWalkCtx;

static void stats_maybe_publish(StatsWalkCtx *ctx) {
    if (!ctx->om) return;
    if ((++ctx->tick & 63ULL) != 0) return;
    double now = now_sec();
    if (now - ctx->last_pub_sec < 0.065) return;
    ctx->last_pub_sec = now;
    pthread_mutex_lock(&ctx->om->stats_mu);
    ctx->om->stats_prog.bytes = ctx->bytes;
    ctx->om->stats_prog.disk_bytes = ctx->disk_bytes;
    ctx->om->stats_prog.files = ctx->files;
    ctx->om->stats_prog.dirs = ctx->dirs;
    pthread_mutex_unlock(&ctx->om->stats_mu);
    notify_ui(ctx->om);
}

static void stats_rec(const char *path, dev_t root_dev, StatsWalkCtx *ctx, int depth) {
    if (depth > 32) return;
    if (ctx->om && atomic_load_explicit(&ctx->om->stats_cancel, memory_order_relaxed)) return;

    struct stat st;
    if (lstat(path, &st) != 0) return;
    if (st.st_dev != root_dev) return; /* never cross mountpoints (/proc, /sys, USBs) */

    ctx->disk_bytes += (uint64_t)st.st_blocks * 512ULL;
    if (S_ISREG(st.st_mode)) {
        ctx->bytes += (uint64_t)st.st_size;
        ctx->files++;
        stats_maybe_publish(ctx);
    } else if (S_ISDIR(st.st_mode)) {
        if (depth > 0) ctx->dirs++;
        stats_maybe_publish(ctx);
        DIR *d = opendir(path);
        if (!d) return;
        struct dirent *de;
        bool is_root = (strcmp(path, "/") == 0);
        while ((de = readdir(d)) != NULL) {
            if (ctx->om && atomic_load_explicit(&ctx->om->stats_cancel, memory_order_relaxed)) break;
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            char c[PATH_MAX];
            if (is_root) snprintf(c, sizeof(c), "/%.255s", de->d_name);
            else snprintf(c, sizeof(c), "%.3800s/%s", path, de->d_name);
            stats_rec(c, root_dev, ctx, depth + 1);
        }
        closedir(d);
    }
}

void ops_dir_stats(const char *path, uint64_t *bytes_out, uint64_t *disk_bytes_out,
                   int *files_out, int *dirs_out) {
    StatsWalkCtx ctx = {0};
    struct stat rst;
    if (path && lstat(path, &rst) == 0) {
        stats_rec(path, rst.st_dev, &ctx, 0);
    }
    if (bytes_out) *bytes_out = ctx.bytes;
    if (disk_bytes_out) *disk_bytes_out = ctx.disk_bytes;
    if (files_out) *files_out = ctx.files;
    if (dirs_out) *dirs_out = ctx.dirs;
}

typedef struct {
    OpsManager *om;
    char **paths;
    int count;
} DirStatsJob;

static void *stats_worker_main(void *arg) {
    DirStatsJob *job = arg;
    OpsManager *om = job->om;
    StatsWalkCtx ctx = { .om = om, .last_pub_sec = now_sec() };

    for (int i = 0; i < job->count; i++) {
        if (atomic_load_explicit(&om->stats_cancel, memory_order_relaxed)) break;
        struct stat rst;
        if (lstat(job->paths[i], &rst) != 0) continue;
        stats_rec(job->paths[i], rst.st_dev, &ctx, 0);
    }

    bool cancelled = atomic_load_explicit(&om->stats_cancel, memory_order_relaxed);
    pthread_mutex_lock(&om->stats_mu);
    om->stats_prog.bytes = ctx.bytes;
    om->stats_prog.disk_bytes = ctx.disk_bytes;
    om->stats_prog.files = ctx.files;
    om->stats_prog.dirs = ctx.dirs;
    om->stats_prog.running = false;
    om->stats_prog.finished = !cancelled;
    pthread_mutex_unlock(&om->stats_mu);
    if (!cancelled) notify_ui(om);

    for (int i = 0; i < job->count; i++) free(job->paths[i]);
    free(job->paths);
    free(job);
    return NULL;
}

void ops_dir_stats_cancel(OpsManager *om) {
    if (!om) return;
    atomic_store_explicit(&om->stats_cancel, true, memory_order_relaxed);
    if (om->stats_thr_valid) {
        pthread_join(om->stats_thr, NULL);
        om->stats_thr_valid = false;
    }
    pthread_mutex_lock(&om->stats_mu);
    om->stats_prog.running = false;
    pthread_mutex_unlock(&om->stats_mu);
}

bool ops_dir_stats_start(OpsManager *om, char **paths, int count) {
    if (!om || !paths || count <= 0) return false;
    ops_dir_stats_cancel(om);

    DirStatsJob *job = calloc(1, sizeof(*job));
    if (!job) return false;
    job->om = om;
    job->paths = calloc((size_t)count, sizeof(char *));
    if (!job->paths) { free(job); return false; }
    for (int i = 0; i < count; i++) {
        job->paths[i] = strdup(paths[i] ? paths[i] : "");
        if (!job->paths[i]) {
            for (int j = 0; j < i; j++) free(job->paths[j]);
            free(job->paths);
            free(job);
            return false;
        }
    }
    job->count = count;

    atomic_store_explicit(&om->stats_cancel, false, memory_order_relaxed);
    pthread_mutex_lock(&om->stats_mu);
    memset(&om->stats_prog, 0, sizeof(om->stats_prog));
    om->stats_prog.running = true;
    pthread_mutex_unlock(&om->stats_mu);

    if (pthread_create(&om->stats_thr, NULL, stats_worker_main, job) != 0) {
        pthread_mutex_lock(&om->stats_mu);
        om->stats_prog.running = false;
        pthread_mutex_unlock(&om->stats_mu);
        for (int i = 0; i < count; i++) free(job->paths[i]);
        free(job->paths);
        free(job);
        return false;
    }
    om->stats_thr_valid = true;
    return true;
}

bool ops_dir_stats_get(OpsManager *om, DirStatsProgress *out) {
    if (!om || !out) return false;
    pthread_mutex_lock(&om->stats_mu);
    *out = om->stats_prog;
    pthread_mutex_unlock(&om->stats_mu);
    return true;
}

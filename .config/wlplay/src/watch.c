#define _GNU_SOURCE
#include "watch.h"
#include "steam.h"
#include "tray.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/inotify.h>
#include <sys/signalfd.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/timerfd.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>
#include <yyjson.h>

static int pidfd_open_wrap(pid_t pid) {
    return (int)syscall(SYS_pidfd_open, pid, 0U);
}

static pid_t read_steam_pid(const SteamState *st) {
    char p[PATH_MAX + 16];
    snprintf(p, sizeof(p), "%s/steam.pid", st->steam_root);
    FILE *f = fopen(p, "r");
    if (f) {
        long pid = -1;
        if (fscanf(f, "%ld", &pid) != 1 || pid <= 1) pid = -1;
        fclose(f);
        if (pid > 1 && kill((pid_t)pid, 0) == 0) return (pid_t)pid;
    }
    const char *home = getenv("HOME");
    if (home && *home) {
        snprintf(p, sizeof(p), "%s/.steam/steam.pid", home);
        f = fopen(p, "r");
        if (f) {
            long pid = -1;
            if (fscanf(f, "%ld", &pid) != 1 || pid <= 1) pid = -1;
            fclose(f);
            if (pid > 1 && kill((pid_t)pid, 0) == 0) return (pid_t)pid;
        }
    }
    return -1;
}

static bool steam_gui_window_open(void) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        close(pfd[1]);
        execlp("mmsg", "mmsg", "get", "all-clients", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); return false; }

    char buf[32768];
    size_t len = 0;
    ssize_t r;
    while (len + 1 < sizeof(buf) && (r = read(pfd[0], buf + len, sizeof(buf) - 1 - len)) > 0)
        len += (size_t)r;
    buf[len] = '\0';
    close(pfd[0]);
    int wst = 0;
    waitpid(pid, &wst, 0);

    bool found = false;
    yyjson_doc *doc = yyjson_read(buf, len, 0);
    if (doc) {
        yyjson_val *cls = yyjson_obj_get(yyjson_doc_get_root(doc), "clients");
        if (yyjson_is_arr(cls)) {
            size_t idx, max;
            yyjson_val *cl;
            yyjson_arr_foreach(cls, idx, max, cl) {
                const char *aid = yyjson_get_str(yyjson_obj_get(cl, "appid"));
                const char *title = yyjson_get_str(yyjson_obj_get(cl, "title"));
                yyjson_val *vis = yyjson_obj_get(cl, "is_visible");
                yyjson_val *min = yyjson_obj_get(cl, "is_minimized");
                bool visible = (vis && yyjson_is_bool(vis) && yyjson_get_bool(vis));
                bool minimized = (min && yyjson_is_bool(min) && yyjson_get_bool(min));
                if (aid && (strcasecmp(aid, "steam") == 0 || strcasecmp(aid, "steamwebhelper") == 0)) {
                    /* Only treat Steam as user-opened if actively visible on current tag (not stashed silently on tag 9) */
                    if (title && *title && visible && !minimized) { found = true; break; }
                }
            }
        }
        yyjson_doc_free(doc);
    }
    return found;
}

static bool run_xprop_capture(char *const argv[], char *out, size_t out_cap) {
    if (!out || out_cap == 0) return false;
    out[0] = '\0';
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return false;
    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); dup2(dn, STDERR_FILENO); if (dn > 2) close(dn); }
        close(pfd[1]);
        const char *disp = getenv("DISPLAY");
        if (!disp || !*disp) setenv("DISPLAY", ":0", 1);
        execv("/usr/bin/xprop", argv);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); return false; }

    size_t len = 0;
    ssize_t r;
    while (len + 1 < out_cap && (r = read(pfd[0], out + len, out_cap - 1 - len)) > 0)
        len += (size_t)r;
    out[len] = '\0';
    close(pfd[0]);
    int wst = 0;
    waitpid(pid, &wst, 0);
    return WIFEXITED(wst) && WEXITSTATUS(wst) == 0 && len > 0;
}

/* Check XWayland _NET_CLIENT_LIST for any mapped Steam notification toast
 * (WM_NAME = "notificationtoasts_*") so we never SIGSTOP steamwebhelper mid-toast. */
static bool steam_toast_window_open(void) {
    if (access("/usr/bin/xprop", X_OK) != 0) return false;
    char list_buf[8192];
    char *list_argv[] = { "xprop", "-root", "_NET_CLIENT_LIST", NULL };
    if (!run_xprop_capture(list_argv, list_buf, sizeof(list_buf))) return false;

    const char *p = list_buf;
    int checked = 0;
    while (checked < 32 && (p = strstr(p, "0x")) != NULL) {
        char wid[32];
        size_t w = 0;
        while (p[w] && (isxdigit((unsigned char)p[w]) || p[w] == 'x' || p[w] == 'X') && w + 1 < sizeof(wid)) {
            wid[w] = p[w];
            w++;
        }
        wid[w] = '\0';
        p += (w > 0 ? w : 2);
        if (w <= 2) continue;
        checked++;

        char win_buf[2048];
        char *win_argv[] = { "xprop", "-id", wid, "WM_NAME", "_NET_WM_NAME", NULL };
        if (run_xprop_capture(win_argv, win_buf, sizeof(win_buf))) {
            if (strstr(win_buf, "notificationtoasts_") != NULL) return true;
        }
    }
    return false;
}

/* ---------- Automatic GameMode D-Bus Registration for Steam Silent Games ---------- */

typedef struct {
    pid_t pids[16];
    size_t count;
    bool has_leaf;
} GamemodeReg;

static bool gm_dbus_call(const char *method, pid_t target_pid) {
    if (target_pid <= 1) return false;
    sd_bus *bus = NULL;
    if (sd_bus_open_user(&bus) < 0 || !bus) return false;
    sd_bus_message *reply = NULL;
    int r = sd_bus_call_method(
        bus,
        "com.feralinteractive.GameMode",
        "/com/feralinteractive/GameMode",
        "com.feralinteractive.GameMode",
        method,
        NULL,
        &reply,
        "ii",
        (int32_t)target_pid,
        (int32_t)getpid());
    int32_t res = -1;
    if (r >= 0 && reply) {
        (void)sd_bus_message_read(reply, "i", &res);
    }
    if (reply) sd_bus_message_unref(reply);
    sd_bus_flush_close_unref(bus);
    return (r >= 0 && res == 0);
}

static bool is_wrapper_comm(const char *comm) {
    static const char *const wrappers[] = {
        "steam", "steamwebhelper", "steam-launch-wr", "reaper",
        "srt-bwrap", "pv-adverb", "pressure-vessel", "steam-runtime-l",
        "steam-runtime-s", "sh", "bash", "python", "python3",
        "wineserver", "services.exe", "winedevice.exe", "plugplay.exe",
        "svchost.exe", "rpcss.exe", "explorer.exe", "tabtip.exe", "conhost.exe",
    };
    for (size_t i = 0; i < sizeof(wrappers) / sizeof(wrappers[0]); i++) {
        if (strcmp(comm, wrappers[i]) == 0) return true;
    }
    return false;
}

static bool game_wants_gamemode(const SteamState *st, uint32_t appid) {
    if (!st || !st->has_gamemode) return false;
    for (size_t i = 0; i < st->game_count; i++) {
        if (st->games[i].appid == appid) return st->games[i].use_gamemode;
    }
    return st->config.default_gamemode;
}

static void gm_register_pid(GamemodeReg *gm, pid_t pid) {
    if (!gm || pid <= 1 || gm->count >= 16) return;
    for (size_t i = 0; i < gm->count; i++) {
        if (gm->pids[i] == pid) return;
    }
    if (gm_dbus_call("RegisterGameByPID", pid)) {
        gm->pids[gm->count++] = pid;
    }
}

static void gm_sync_game(GamemodeReg *gm, const SteamState *st, uint32_t appid) {
    if (!gm || !st || appid == 0 || !game_wants_gamemode(st, appid)) return;
    pid_t tracked[128];
    size_t n = steam_read_tracked_pids_from_log(st, appid, tracked, 128);
    if (n == 0) return;

    /* Prefer actual game binary PIDs (so gamemoded renices the game itself);
     * register up to 4 leaf PIDs, falling back to first tracked wrapper at t=0
     * so CPU performance + Vega 8 high clocks kick in immediately during load. */
    int leaves_added = 0;
    for (size_t i = 0; i < n && leaves_added < 4; i++) {
        char cp[64], comm[64] = {0};
        snprintf(cp, sizeof(cp), "/proc/%d/comm", (int)tracked[i]);
        FILE *f = fopen(cp, "r");
        if (!f) continue;
        bool got = (fgets(comm, sizeof(comm), f) != NULL);
        fclose(f);
        if (!got) continue;
        size_t l = strlen(comm);
        while (l > 0 && (comm[l - 1] == '\n' || comm[l - 1] == '\r')) comm[--l] = '\0';
        if (comm[0] && !is_wrapper_comm(comm)) {
            gm_register_pid(gm, tracked[i]);
            gm->has_leaf = true;
            leaves_added++;
        }
    }
    if (gm->count == 0) {
        gm_register_pid(gm, tracked[0]);
    }
}

static void gm_unregister_all(GamemodeReg *gm) {
    if (!gm) return;
    for (size_t i = 0; i < gm->count; i++) {
        (void)gm_dbus_call("UnregisterGameByPID", gm->pids[i]);
    }
    gm->count = 0;
    gm->has_leaf = false;
}

static long file_size_now(const char *path) {
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fclose(f);
    return sz > 0 ? sz : 0;
}

static bool cloud_log_has_complete_since(const char *path, long offset, uint32_t appid) {
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    if (sz <= offset) { fclose(f); return false; }
    if (offset > 0) fseek(f, offset, SEEK_SET);
    size_t rlen = (size_t)(sz - offset);
    if (rlen > 131072) rlen = 131072;
    char *buf = malloc(rlen + 1);
    if (!buf) { fclose(f); return false; }
    size_t rn = fread(buf, 1, rlen, f);
    fclose(f);
    buf[rn] = '\0';

    char pat1[64], pat2[64];
    snprintf(pat1, sizeof(pat1), "[AppID %u] AutoCloud complete", appid);
    snprintf(pat2, sizeof(pat2), "/%u/remotecache.vdf", appid);
    bool done = (strstr(buf, pat1) != NULL || strstr(buf, pat2) != NULL);
    free(buf);
    return done;
}

static void arm_oneshot_timer_ms(int tfd, int ms) {
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    if (ms > 0) {
        its.it_value.tv_sec = ms / 1000;
        its.it_value.tv_nsec = (long)(ms % 1000) * 1000000L;
    }
    timerfd_settime(tfd, 0, &its, NULL);
}

/* ---------- Delegated Cgroup v2 Game Isolation & Steam RAM Reclaim ---------- */

typedef struct {
    pid_t pid;
    pid_t ppid;
    char comm[64];
    bool is_game;
    bool is_steam_core;
} CgProc;

static bool read_proc_stat_info(pid_t pid, pid_t *ppid_out, char *comm_out, size_t comm_cap) {
    char sp[64];
    snprintf(sp, sizeof(sp), "/proc/%d/stat", (int)pid);
    FILE *f = fopen(sp, "r");
    if (!f) return false;
    char buf[512] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return false;
    buf[n] = '\0';

    char *lp = strchr(buf, '(');
    char *rp = strrchr(buf, ')');
    if (!lp || !rp || rp <= lp) return false;
    size_t clen = (size_t)(rp - lp - 1);
    if (clen >= comm_cap) clen = comm_cap - 1;
    memcpy(comm_out, lp + 1, clen);
    comm_out[clen] = '\0';

    char state = 0;
    long ppid = 0;
    if (sscanf(rp + 2, "%c %ld", &state, &ppid) != 2) return false;
    *ppid_out = (pid_t)ppid;
    return true;
}

static bool proc_cmdline_matches_game(pid_t pid, uint32_t appid) {
    char cp[64];
    snprintf(cp, sizeof(cp), "/proc/%d/cmdline", (int)pid);
    int fd = open(cp, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[1024] = {0};
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    for (ssize_t i = 0; i < n; i++) {
        if (buf[i] == '\0') buf[i] = ' ';
    }
    buf[n] = '\0';

    if (strstr(buf, "steam-launch-wrapper") != NULL ||
        strstr(buf, "SteamLaunch") != NULL ||
        strstr(buf, "/reaper ") != NULL) {
        return true;
    }
    if (appid > 0) {
        char pat[48];
        snprintf(pat, sizeof(pat), "AppId=%u", appid);
        if (strstr(buf, pat) != NULL) return true;
    }
    return false;
}

static bool read_u64_file(const char *path, uint64_t *out) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    unsigned long long v = 0;
    bool ok = (fscanf(f, "%llu", &v) == 1);
    fclose(f);
    if (ok && out) *out = (uint64_t)v;
    return ok;
}

static bool pid_in_cgroup_procs(const char *procs_path, pid_t target) {
    if (target <= 1) return false;
    FILE *f = fopen(procs_path, "r");
    if (!f) return false;
    long p = 0;
    bool found = false;
    while (fscanf(f, "%ld", &p) == 1) {
        if ((pid_t)p == target) { found = true; break; }
    }
    fclose(f);
    return found;
}

static bool resolve_active_steam_cgroup(const SteamState *st, char *cg_root, size_t cap) {
    if (!cg_root || cap < 32) return false;
    pid_t spid = read_steam_pid(st);
    if (spid <= 1) { cg_root[0] = '\0'; return false; }

    if (cg_root[0]) {
        char sp[PATH_MAX + 32];
        snprintf(sp, sizeof(sp), "%s/steam/cgroup.procs", cg_root);
        if (pid_in_cgroup_procs(sp, spid)) return true;
        cg_root[0] = '\0';
    }

    char cand[PATH_MAX - 64];
    if (!steam_read_cgroup_path(cand, sizeof(cand))) return false;
    char sp[PATH_MAX + 32];
    snprintf(sp, sizeof(sp), "%s/steam/cgroup.procs", cand);
    if (!pid_in_cgroup_procs(sp, spid)) return false;

    size_t n = strlen(cand);
    if (n >= cap) return false;
    memcpy(cg_root, cand, n + 1);
    return true;
}

/* Move game wrapper/reaper and all its descendants from $CG/steam into $CG/game
 * so game allocations are charged to $CG/game and untouched by $CG/steam/memory.reclaim. */
static int cgroup_move_game_procs(const char *cg_root, const SteamState *st, uint32_t appid) {
    if (!cg_root || !cg_root[0] || !st || appid == 0) return 0;

    char steam_procs[PATH_MAX + 32], game_procs[PATH_MAX + 32];
    snprintf(steam_procs, sizeof(steam_procs), "%s/steam/cgroup.procs", cg_root);
    snprintf(game_procs, sizeof(game_procs), "%s/game/cgroup.procs", cg_root);

    FILE *f = fopen(steam_procs, "r");
    if (!f) return 0;
    CgProc procs[256];
    size_t nprocs = 0;
    long p = 0;
    pid_t steam_pid = read_steam_pid(st);

    while (nprocs < 256 && fscanf(f, "%ld", &p) == 1) {
        if (p <= 1) continue;
        CgProc *cp = &procs[nprocs];
        memset(cp, 0, sizeof(*cp));
        cp->pid = (pid_t)p;
        if (!read_proc_stat_info(cp->pid, &cp->ppid, cp->comm, sizeof(cp->comm))) continue;
        cp->is_steam_core = (cp->pid == steam_pid ||
                             strcmp(cp->comm, "steam") == 0 ||
                             strcmp(cp->comm, "steamwebhelper") == 0 ||
                             strcmp(cp->comm, "steam.sh") == 0);
        nprocs++;
    }
    fclose(f);
    if (nprocs == 0) return 0;

    /* Also load PIDs already inside $CG/game so any child forked mid-migration is caught */
    pid_t existing_game[256];
    size_t n_existing_game = 0;
    FILE *gf = fopen(game_procs, "r");
    if (gf) {
        long gp = 0;
        while (n_existing_game < 256 && fscanf(gf, "%ld", &gp) == 1) {
            if (gp > 1) existing_game[n_existing_game++] = (pid_t)gp;
        }
        fclose(gf);
    }

    /* Mark game roots from gameprocess_log.txt tracked PIDs, $CG/game parents, + cmdline markers */
    pid_t tracked[128];
    size_t n_tracked = steam_read_tracked_pids_from_log(st, appid, tracked, 128);
    for (size_t i = 0; i < nprocs; i++) {
        if (procs[i].is_steam_core) continue;
        for (size_t t = 0; t < n_tracked; t++) {
            if (procs[i].pid == tracked[t]) { procs[i].is_game = true; break; }
        }
        if (!procs[i].is_game) {
            for (size_t g = 0; g < n_existing_game; g++) {
                if (procs[i].ppid == existing_game[g]) { procs[i].is_game = true; break; }
            }
        }
        if (!procs[i].is_game && proc_cmdline_matches_game(procs[i].pid, appid)) {
            procs[i].is_game = true;
        }
    }

    /* Propagate downward to all descendants still inside $CG/steam */
    bool changed = true;
    for (int pass = 0; pass < 16 && changed; pass++) {
        changed = false;
        for (size_t i = 0; i < nprocs; i++) {
            if (procs[i].is_game || procs[i].is_steam_core) continue;
            for (size_t j = 0; j < nprocs; j++) {
                if (procs[j].is_game && procs[i].ppid == procs[j].pid) {
                    procs[i].is_game = true;
                    changed = true;
                    break;
                }
            }
        }
    }

    int moved = 0;
    for (size_t i = 0; i < nprocs; i++) {
        if (!procs[i].is_game || procs[i].is_steam_core) continue;
        int gfd = open(game_procs, O_WRONLY | O_CLOEXEC);
        if (gfd < 0) break;
        char ps[32];
        int plen = snprintf(ps, sizeof(ps), "%d\n", (int)procs[i].pid);
        if (plen > 0 && write(gfd, ps, (size_t)plen) == plen) moved++;
        close(gfd);
    }
    return moved;
}

/* Reclaim up to 128 MiB per chunk from $CG/steam/memory.reclaim down to ~64-80 MiB floor,
 * compressing frozen steamwebhelper pages into zram0 while keeping watch responsive. */
static void cgroup_reclaim_step(const char *cg_root, bool *done_out) {
    if (done_out) *done_out = true;
    if (!cg_root || !cg_root[0]) return;

    char cur_p[PATH_MAX + 32], rec_p[PATH_MAX + 32];
    snprintf(cur_p, sizeof(cur_p), "%s/steam/memory.current", cg_root);
    snprintf(rec_p, sizeof(rec_p), "%s/steam/memory.reclaim", cg_root);

    uint64_t before = 0;
    if (!read_u64_file(cur_p, &before)) return;
    const uint64_t floor_bytes = 64ULL * 1024ULL * 1024ULL;
    const uint64_t stop_bytes  = 80ULL * 1024ULL * 1024ULL;
    const uint64_t chunk_bytes = 128ULL * 1024ULL * 1024ULL;
    if (before <= stop_bytes) return;

    uint64_t want = before - floor_bytes;
    if (want > chunk_bytes) want = chunk_bytes;

    int fd = open(rec_p, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return;
    char req[48];
    int rlen = snprintf(req, sizeof(req), "%llu\n", (unsigned long long)want);
    ssize_t wr = (rlen > 0) ? write(fd, req, (size_t)rlen) : -1;
    int err = errno;
    close(fd);

    if (wr < 0) {
        /* EAGAIN means kernel reclaimed all cold pages it safely could */
        (void)err;
        return;
    }

    uint64_t after = before;
    (void)read_u64_file(cur_p, &after);
    if (after > stop_bytes && before > after && (before - after) >= (8ULL * 1024ULL * 1024ULL)) {
        if (done_out) *done_out = false;
    }
}

static int acquire_watch_lock(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char lpath[PATH_MAX];
    snprintf(lpath, sizeof(lpath), "%s/wlplay-watch.lock", rt);
    int fd = open(lpath, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;

    bool locked = false;
    for (int tries = 0; tries < 10; tries++) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) { locked = true; break; }
        struct timespec ts = { .tv_sec = 0, .tv_nsec = 25000000L };
        nanosleep(&ts, NULL);
    }
    if (!locked) {
        close(fd);
        return -1;
    }
    if (ftruncate(fd, 0) == 0) {
        char buf[32];
        int len = snprintf(buf, sizeof(buf), "%d\n", (int)getpid());
        if (len > 0) {
            ssize_t _w = write(fd, buf, (size_t)len);
            (void)_w;
        }
    }
    return fd;
}

typedef struct {
    SteamState *st;
    bool quit;
} WatchTrayCtx;

static void wt_on_launch(uint32_t appid, void *ud) {
    WatchTrayCtx *ctx = ud;
    Game *g = steam_find_game(ctx->st, appid);
    if (g) {
        char err[128];
        if (steam_launch_game(ctx->st, g, err, sizeof(err)) &&
            !g->is_nonsteam && g->launch_mode == LAUNCH_STEAM_SILENT) {
            /* New watcher spawned for this game; exit cleanly to hand off lock */
            ctx->quit = true;
        }
    }
}

static void wt_on_quit(void *ud) {
    ((WatchTrayCtx *)ud)->quit = true;
}

typedef enum {
    WP_WAIT_LAUNCH = 0,
    WP_WAIT_TRIM,
    WP_TRIMMING,
    WP_WAIT_EXIT,
    WP_WAIT_CLOUD,
    WP_GRACE,
    WP_WAIT_DOWNLOADS,
    WP_WAIT_STEAM_EXIT,
} WatchPhase;

int watch_run(uint32_t appid, bool auto_close) {
    int watch_lock_fd = acquire_watch_lock();
    if (watch_lock_fd < 0) return 0;

    SteamState st;
    if (!steam_init(&st)) {
        close(watch_lock_fd);
        return 1;
    }

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    char logs_dir[PATH_MAX + 32], sa_dir[PATH_MAX + 32], cloud_path[PATH_MAX + 32];
    snprintf(logs_dir, sizeof(logs_dir), "%s/logs", st.steam_root);
    snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st.steam_root);
    snprintf(cloud_path, sizeof(cloud_path), "%s/logs/cloud_log.txt", st.steam_root);
    if (ifd >= 0) {
        inotify_add_watch(ifd, logs_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, sa_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, st.steam_root, IN_CREATE | IN_MOVED_TO);
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char lock_p[PATH_MAX];
            snprintf(lock_p, sizeof(lock_p), "%s/wlplay-tray.lock", rt);
            inotify_add_watch(ifd, lock_p, IN_CLOSE_WRITE | IN_CLOSE_NOWRITE);
        }
    }

    int tfd = timerfd_create(CLOCK_MONOTONIC, TFD_NONBLOCK | TFD_CLOEXEC);
    int steam_pidfd = -1;

    WatchTrayCtx tctx = { .st = &st, .quit = false };
    TrayCallbacks tcb = {
        .on_open = NULL,
        .on_launch_game = wt_on_launch,
        .on_open_store = NULL,
        .on_shutdown_steam = NULL,
        .on_quit = wt_on_quit,
    };
    Tray *tray = tray_create(&st, &tcb, &tctx);

    WatchPhase phase = WP_WAIT_LAUNCH;
    uint32_t cur_appid = appid;
    long cloud_off = 0;
    bool webhelpers_frozen = false;
    int trim_steps = 0;
    int toast_wait_tries = 0;
    char cg_root[PATH_MAX - 64] = {0};
    GamemodeReg gm;
    memset(&gm, 0, sizeof(gm));

    /* Initial live check in case game already registered before inotify watches were added */
    steam_poll_live(&st);
    if (tray) tray_sync(tray, &st);
    if (st.running_appid != 0) {
        cur_appid = st.running_appid;
        if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
            cgroup_move_game_procs(cg_root, &st, cur_appid);
        }
        gm_sync_game(&gm, &st, cur_appid);
        phase = WP_WAIT_TRIM;
        toast_wait_tries = 0;
        arm_oneshot_timer_ms(tfd, 8000);
    } else {
        arm_oneshot_timer_ms(tfd, 60000); /* max 60s wait for game launch */
    }

    while (!tctx.quit) {
        /* Try taking tray ownership if GUI closed while we are watching */
        if (!tray) tray = tray_create(&st, &tcb, &tctx);
        if (tray) tray_process(tray);

        /* Attach pidfd to Steam once Steam is alive (zero-wakeup exit detection) */
        if (steam_pidfd < 0) {
            pid_t spid = read_steam_pid(&st);
            if (spid > 1) steam_pidfd = pidfd_open_wrap(spid);
        }

        struct pollfd fds[5];
        int nfds = 0;
        int idx_sig = -1, idx_ino = -1, idx_tmr = -1, idx_pid = -1, idx_tray = -1;

        if (sfd >= 0) { idx_sig = nfds; fds[nfds++] = (struct pollfd){ .fd = sfd, .events = POLLIN }; }
        if (ifd >= 0) { idx_ino = nfds; fds[nfds++] = (struct pollfd){ .fd = ifd, .events = POLLIN }; }
        if (tfd >= 0) { idx_tmr = nfds; fds[nfds++] = (struct pollfd){ .fd = tfd, .events = POLLIN }; }
        if (steam_pidfd >= 0) { idx_pid = nfds; fds[nfds++] = (struct pollfd){ .fd = steam_pidfd, .events = POLLIN }; }
        int bfd = tray ? tray_get_fd(tray) : -1;
        if (bfd >= 0) { idx_tray = nfds; fds[nfds++] = (struct pollfd){ .fd = bfd, .events = POLLIN }; }

        int pr = poll(fds, (nfds_t)nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (idx_sig >= 0 && (fds[idx_sig].revents & POLLIN)) {
            struct signalfd_siginfo si;
            ssize_t _r = read(sfd, &si, sizeof(si));
            (void)_r;
            break;
        }
        if (idx_tray >= 0 && (fds[idx_tray].revents & (POLLIN | POLLERR | POLLHUP))) {
            tray_process(tray);
            if (tctx.quit) break;
        }
        if (idx_pid >= 0 && (fds[idx_pid].revents & (POLLIN | POLLHUP | POLLERR))) {
            close(steam_pidfd);
            steam_pidfd = -1;
            /* Steam exited cleanly — our job is done! */
            break;
        }
        if (idx_ino >= 0 && (fds[idx_ino].revents & POLLIN)) {
            char ibuf[4096];
            while (read(ifd, ibuf, sizeof(ibuf)) > 0) {}
        }

        bool timer_fired = false;
        if (idx_tmr >= 0 && (fds[idx_tmr].revents & POLLIN)) {
            uint64_t exp = 0;
            ssize_t _r = read(tfd, &exp, sizeof(exp));
            (void)_r;
            timer_fired = true;
        }

        steam_poll_live(&st);
        if (tray) tray_sync(tray, &st);

        switch (phase) {
        case WP_WAIT_LAUNCH:
            if (st.running_appid != 0) {
                cur_appid = st.running_appid;
                if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                    cgroup_move_game_procs(cg_root, &st, cur_appid);
                }
                gm_sync_game(&gm, &st, cur_appid);
                phase = WP_WAIT_TRIM;
                toast_wait_tries = 0;
                arm_oneshot_timer_ms(tfd, 8000); /* wait 8s for launch handshake & startup toasts */
            } else if (timer_fired) {
                if (!st.steam_running || !auto_close) goto done;
                /* Game never registered in log within 60s; fall through to safe check */
                cloud_off = file_size_now(cloud_path);
                phase = WP_GRACE;
                arm_oneshot_timer_ms(tfd, 3000);
            }
            break;

        case WP_WAIT_TRIM:
            if (!st.steam_running) goto done;
            if (st.running_appid == 0) {
                gm_unregister_all(&gm);
                if (webhelpers_frozen) {
                    steam_thaw_webhelpers();
                    webhelpers_frozen = false;
                }
                if (!auto_close) goto done;
                cloud_off = file_size_now(cloud_path);
                phase = WP_WAIT_CLOUD;
                arm_oneshot_timer_ms(tfd, 20000);
                break;
            }
            if (st.running_appid != cur_appid) cur_appid = st.running_appid;
            if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                cgroup_move_game_procs(cg_root, &st, cur_appid);
            }
            gm_sync_game(&gm, &st, cur_appid);
            if (timer_fired) {
                if (steam_gui_window_open()) {
                    /* User intentionally has a visible Steam UI window; leave CEF running */
                    phase = WP_WAIT_EXIT;
                    arm_oneshot_timer_ms(tfd, 0);
                } else if (toast_wait_tries < 15 && steam_toast_window_open()) {
                    /* Defer SIGSTOP until any mapped Steam notification toast unmaps cleanly */
                    toast_wait_tries++;
                    arm_oneshot_timer_ms(tfd, 1500);
                } else {
                    if (steam_freeze_webhelpers() > 0) webhelpers_frozen = true;
                    trim_steps = 0;
                    phase = WP_TRIMMING;
                    arm_oneshot_timer_ms(tfd, 80); /* settle SIGSTOP before first reclaim chunk */
                }
            }
            break;

        case WP_TRIMMING:
            if (!st.steam_running) goto done;
            if (st.running_appid == 0) {
                gm_unregister_all(&gm);
                if (webhelpers_frozen) {
                    steam_thaw_webhelpers();
                    webhelpers_frozen = false;
                }
                if (!auto_close) goto done;
                cloud_off = file_size_now(cloud_path);
                phase = WP_WAIT_CLOUD;
                arm_oneshot_timer_ms(tfd, 20000);
                break;
            }
            if (st.running_appid != cur_appid) cur_appid = st.running_appid;
            gm_sync_game(&gm, &st, cur_appid);
            if (timer_fired) {
                if (steam_gui_window_open()) {
                    if (webhelpers_frozen) {
                        steam_thaw_webhelpers();
                        webhelpers_frozen = false;
                    }
                    phase = WP_WAIT_EXIT;
                    arm_oneshot_timer_ms(tfd, 0);
                    break;
                }
                bool cg_ok = resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root));
                if (cg_ok) cgroup_move_game_procs(cg_root, &st, cur_appid);
                if (steam_freeze_webhelpers() > 0) webhelpers_frozen = true;

                bool reclaim_done = true;
                if (cg_ok) cgroup_reclaim_step(cg_root, &reclaim_done);
                trim_steps++;
                if (!cg_ok || reclaim_done || trim_steps >= 10) {
                    phase = WP_WAIT_EXIT;
                    arm_oneshot_timer_ms(tfd, 0); /* disarm: 0 wakeups while gaming! */
                } else {
                    arm_oneshot_timer_ms(tfd, 50);
                }
            }
            break;

        case WP_WAIT_EXIT:
            if (!st.steam_running) goto done;
            if (st.running_appid == 0) {
                gm_unregister_all(&gm);
                if (webhelpers_frozen) {
                    steam_thaw_webhelpers();
                    webhelpers_frozen = false;
                }
                if (!auto_close) goto done;
                cloud_off = file_size_now(cloud_path);
                phase = WP_WAIT_CLOUD;
                arm_oneshot_timer_ms(tfd, 20000); /* max 20s wait for Cloud sync */
            } else {
                if (st.running_appid != cur_appid) {
                    cur_appid = st.running_appid;
                    if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                        cgroup_move_game_procs(cg_root, &st, cur_appid);
                    }
                }
                if (!gm.has_leaf) gm_sync_game(&gm, &st, cur_appid);
            }
            break;

        case WP_WAIT_CLOUD:
            if (!st.steam_running) goto done;
            if (st.running_appid != 0) {
                cur_appid = st.running_appid;
                if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                    cgroup_move_game_procs(cg_root, &st, cur_appid);
                }
                gm_sync_game(&gm, &st, cur_appid);
                phase = WP_WAIT_TRIM;
                toast_wait_tries = 0;
                arm_oneshot_timer_ms(tfd, 8000);
                break;
            }
            if (cloud_log_has_complete_since(cloud_path, cloud_off, cur_appid) || timer_fired) {
                phase = WP_GRACE;
                arm_oneshot_timer_ms(tfd, 3000);
            }
            break;

        case WP_GRACE:
            if (!st.steam_running) goto done;
            if (st.running_appid != 0) {
                cur_appid = st.running_appid;
                if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                    cgroup_move_game_procs(cg_root, &st, cur_appid);
                }
                gm_sync_game(&gm, &st, cur_appid);
                phase = WP_WAIT_TRIM;
                toast_wait_tries = 0;
                arm_oneshot_timer_ms(tfd, 8000);
                break;
            }
            if (timer_fired) {
                if (steam_has_active_downloads(&st)) {
                    phase = WP_WAIT_DOWNLOADS;
                    arm_oneshot_timer_ms(tfd, 0);
                    break;
                }
                if (steam_gui_window_open()) {
                    /* User intentionally opened Steam Store/Library; do not close Steam */
                    goto done;
                }
                steam_shutdown();
                phase = WP_WAIT_STEAM_EXIT;
                arm_oneshot_timer_ms(tfd, 15000);
            }
            break;

        case WP_WAIT_DOWNLOADS:
            if (!st.steam_running) goto done;
            if (st.running_appid != 0) {
                cur_appid = st.running_appid;
                if (resolve_active_steam_cgroup(&st, cg_root, sizeof(cg_root))) {
                    cgroup_move_game_procs(cg_root, &st, cur_appid);
                }
                gm_sync_game(&gm, &st, cur_appid);
                phase = WP_WAIT_TRIM;
                toast_wait_tries = 0;
                arm_oneshot_timer_ms(tfd, 8000);
                break;
            }
            if (!steam_has_active_downloads(&st)) {
                phase = WP_GRACE;
                arm_oneshot_timer_ms(tfd, 3000);
            }
            break;

        case WP_WAIT_STEAM_EXIT:
            if (!st.steam_running || timer_fired) goto done;
            break;
        }
    }

done:
    /* Always restore GameMode and thaw steamwebhelper on exit */
    gm_unregister_all(&gm);
    if (webhelpers_frozen) steam_thaw_webhelpers();
    if (tray) tray_destroy(tray);
    if (steam_pidfd >= 0) close(steam_pidfd);
    if (tfd >= 0) close(tfd);
    if (ifd >= 0) close(ifd);
    if (sfd >= 0) close(sfd);
    steam_free(&st);
    close(watch_lock_fd);
    return 0;
}

int tray_daemon_run(void) {
    SteamState st;
    if (!steam_init(&st)) return 1;

    sigset_t mask;
    sigemptyset(&mask);
    sigaddset(&mask, SIGTERM);
    sigaddset(&mask, SIGINT);
    sigprocmask(SIG_BLOCK, &mask, NULL);
    int sfd = signalfd(-1, &mask, SFD_NONBLOCK | SFD_CLOEXEC);

    int ifd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    char logs_dir[PATH_MAX + 32], sa_dir[PATH_MAX + 32];
    snprintf(logs_dir, sizeof(logs_dir), "%s/logs", st.steam_root);
    snprintf(sa_dir, sizeof(sa_dir), "%s/steamapps", st.steam_root);
    if (ifd >= 0) {
        inotify_add_watch(ifd, logs_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, sa_dir, IN_MODIFY | IN_CREATE | IN_MOVED_TO);
        inotify_add_watch(ifd, st.steam_root, IN_CREATE | IN_DELETE | IN_MOVED_TO);
    }

    WatchTrayCtx tctx = { .st = &st, .quit = false };
    TrayCallbacks tcb = {
        .on_open = NULL,
        .on_launch_game = wt_on_launch,
        .on_open_store = NULL,
        .on_shutdown_steam = NULL,
        .on_quit = wt_on_quit,
    };
    Tray *tray = tray_create(&st, &tcb, &tctx);
    if (!tray) {
        /* Another wlplay already owns the tray */
        if (ifd >= 0) close(ifd);
        if (sfd >= 0) close(sfd);
        steam_free(&st);
        return 0;
    }

    while (!tctx.quit) {
        tray_process(tray);
        struct pollfd fds[3];
        int nfds = 0;
        int idx_sig = -1, idx_ino = -1, idx_tray = -1;
        if (sfd >= 0) { idx_sig = nfds; fds[nfds++] = (struct pollfd){ .fd = sfd, .events = POLLIN }; }
        if (ifd >= 0) { idx_ino = nfds; fds[nfds++] = (struct pollfd){ .fd = ifd, .events = POLLIN }; }
        int bfd = tray_get_fd(tray);
        if (bfd >= 0) { idx_tray = nfds; fds[nfds++] = (struct pollfd){ .fd = bfd, .events = POLLIN }; }

        if (poll(fds, (nfds_t)nfds, -1) < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (idx_sig >= 0 && (fds[idx_sig].revents & POLLIN)) break;
        if (idx_tray >= 0 && (fds[idx_tray].revents & (POLLIN | POLLERR | POLLHUP))) tray_process(tray);
        if (idx_ino >= 0 && (fds[idx_ino].revents & POLLIN)) {
            char ibuf[4096];
            while (read(ifd, ibuf, sizeof(ibuf)) > 0) {}
            if (steam_poll_live(&st)) tray_sync(tray, &st);
        }
    }

    tray_destroy(tray);
    if (ifd >= 0) close(ifd);
    if (sfd >= 0) close(sfd);
    steam_free(&st);
    return 0;
}

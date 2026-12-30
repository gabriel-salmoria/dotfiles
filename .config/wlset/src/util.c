#define _GNU_SOURCE
#include "util.h"
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

void util_trim_ws(char *s) {
    if (!s) return;
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
}

void util_strip_ansi(char *s) {
    if (!s) return;
    char *r = s, *w = s;
    while (*r) {
        if (*r == '\x1b' && r[1] == '[') {
            r += 2;
            while (*r && !((*r >= 'A' && *r <= 'Z') || (*r >= 'a' && *r <= 'z'))) r++;
            if (*r) r++;
        } else {
            *w++ = *r++;
        }
    }
    *w = '\0';
}

void util_cfg_path(char *out, size_t sz, const char *rel) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    if (xdg && xdg[0]) snprintf(out, sz, "%.3800s/%.200s", xdg, rel);
    else snprintf(out, sz, "%.3800s/.config/%.200s", home ? home : "/tmp", rel);
}

void util_bin_path(char *out, size_t sz, const char *bin) {
    const char *home = getenv("HOME");
    snprintf(out, sz, "%.3900s/.local/bin/%.120s", home ? home : "/usr", bin);
}

bool util_write_atomic(const char *path, const char *data, size_t len) {
    if (!path || (!data && len > 0)) return false;
    char resolved[PATH_MAX];
    const char *dst = realpath(path, resolved) ? resolved : path;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%.3900s.wlset.tmp.XXXXXX", dst);
    int fd = mkstemp(tmp);
    if (fd < 0) return false;
    fchmod(fd, 0644);
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { ok = false; break; }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, dst) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool util_write_temp_file(const char *prefix, const char *data, size_t len,
                          char *out_path, size_t out_sz) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    const char *dir = (rt && rt[0] && access(rt, W_OK | X_OK) == 0) ? rt : "/tmp";
    snprintf(out_path, out_sz, "%.3800s/%.64s-XXXXXX", dir, prefix ? prefix : "wlset");
    int fd = mkstemp(out_path);
    if (fd < 0) return false;
    fchmod(fd, 0600);
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, data + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) { ok = false; break; }
        off += (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (!ok) { unlink(out_path); out_path[0] = '\0'; return false; }
    return true;
}

void util_spawn_bg(char *const argv[]) {
    if (!argv || !argv[0]) return;
    pid_t p = fork();
    if (p == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    if (p > 0) {
        int st = 0;
        waitpid(p, &st, 0);
    }
}

int util_run_wait_rc(char *const argv[]) {
    if (!argv || !argv[0]) return -1;
    pid_t p = fork();
    if (p == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    }
    if (p < 0) return -1;
    int st = 0;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    return (WIFEXITED(st)) ? WEXITSTATUS(st) : -1;
}

char *util_run_capture_argv(char *const argv[]) {
    if (!argv || !argv[0]) return NULL;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return NULL;
    pid_t p = fork();
    if (p < 0) { close(pfd[0]); close(pfd[1]); return NULL; }
    if (p == 0) {
        close(pfd[0]);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 2); if (dn > 2) close(dn); }
        dup2(pfd[1], 1);
        close(pfd[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t cap = 8192, len = 0;
    char *buf = malloc(cap);
    if (!buf) { close(pfd[0]); int st = 0; waitpid(p, &st, 0); return NULL; }
    for (;;) {
        if (len + 1024 >= cap) {
            cap *= 2;
            char *nb = realloc(buf, cap);
            if (!nb) break;
            buf = nb;
        }
        ssize_t n = read(pfd[0], buf + len, cap - len - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(pfd[0]);
    int st = 0;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
    buf[len] = '\0';
    return buf;
}

#define _GNU_SOURCE
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void get_sock_path(char *out, size_t sz) {
    const char *env = getenv("WLLINK_SOCK");
    if (env && env[0]) { snprintf(out, sz, "%s", env); return; }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) snprintf(out, sz, "%s/wllink.sock", rt);
    else snprintf(out, sz, "/tmp/wllink-%u.sock", (unsigned)getuid());
}

static bool send_cmd(const char *cmd, char *resp, size_t resp_sz) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct sockaddr_un sun = {0};
    sun.sun_family = AF_UNIX;
    get_sock_path(sun.sun_path, sizeof(sun.sun_path));

    if (connect(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0) {
        close(fd);
        return false;
    }

    size_t clen = strlen(cmd);
    if (send(fd, cmd, clen, MSG_NOSIGNAL) != (ssize_t)clen) {
        close(fd);
        return false;
    }

    size_t got = 0;
    while (got + 1 < resp_sz) {
        ssize_t n = recv(fd, resp + got, resp_sz - 1 - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
    }
    resp[got] = '\0';
    close(fd);
    return true;
}

static int parse_toggle(const char *s) {
    if (!s) return -1;
    if (strcmp(s, "on") == 0 || strcmp(s, "1") == 0 || strcmp(s, "true") == 0) return 1;
    if (strcmp(s, "off") == 0 || strcmp(s, "0") == 0 || strcmp(s, "false") == 0) return 0;
    return -1;
}

static void usage(void) {
    fprintf(stderr,
            "Usage: wllink-ctl <command> [args...]\n"
            "  status\n"
            "  pair | pair-stop | disconnect | unpair\n"
            "  mic <on|off> | relay <on|off>\n"
            "  cam <on|off> [w h fps lens torch]\n"
            "  send <file1> [file2 ...] | clip | reload\n"
            "  quit\n");
}

int main(int argc, char **argv) {
    if (argc < 2) { usage(); return 1; }

    char cmd[PATH_MAX + 64];
    char resp[4096];

    if (strcmp(argv[1], "status") == 0) {
        snprintf(cmd, sizeof(cmd), "STATUS\n");
    } else if (strcmp(argv[1], "pair") == 0) {
        snprintf(cmd, sizeof(cmd), "PAIR\n");
    } else if (strcmp(argv[1], "pair-stop") == 0) {
        snprintf(cmd, sizeof(cmd), "PAIR_STOP\n");
    } else if (strcmp(argv[1], "disconnect") == 0) {
        snprintf(cmd, sizeof(cmd), "DISCONNECT\n");
    } else if (strcmp(argv[1], "unpair") == 0) {
        snprintf(cmd, sizeof(cmd), "UNPAIR\n");
    } else if (strcmp(argv[1], "clip") == 0) {
        snprintf(cmd, sizeof(cmd), "CLIP\n");
    } else if (strcmp(argv[1], "reload") == 0) {
        snprintf(cmd, sizeof(cmd), "RELOAD\n");
    } else if (strcmp(argv[1], "quit") == 0) {
        snprintf(cmd, sizeof(cmd), "QUIT\n");
    } else if (strcmp(argv[1], "mic") == 0 && argc >= 3) {
        int v = parse_toggle(argv[2]);
        if (v < 0) { usage(); return 1; }
        snprintf(cmd, sizeof(cmd), "MIC %d\n", v);
    } else if (strcmp(argv[1], "relay") == 0 && argc >= 3) {
        int v = parse_toggle(argv[2]);
        if (v < 0) { usage(); return 1; }
        snprintf(cmd, sizeof(cmd), "RELAY %d\n", v);
    } else if (strcmp(argv[1], "cam") == 0 && argc >= 3) {
        int v = parse_toggle(argv[2]);
        if (v < 0) { usage(); return 1; }
        if (argc >= 8) {
            snprintf(cmd, sizeof(cmd), "CAM %d %s %s %s %s %s\n",
                     v, argv[3], argv[4], argv[5], argv[6], argv[7]);
        } else {
            snprintf(cmd, sizeof(cmd), "CAM %d\n", v);
        }
    } else if (strcmp(argv[1], "send") == 0 && argc >= 3) {
        int rc = 0;
        for (int i = 2; i < argc; i++) {
            char abs_p[PATH_MAX];
            const char *p = realpath(argv[i], abs_p) ? abs_p : argv[i];
            snprintf(cmd, sizeof(cmd), "SEND %s\n", p);
            if (!send_cmd(cmd, resp, sizeof(resp))) {
                fprintf(stderr, "wllink-ctl: daemon not running\n");
                return 1;
            }
            fputs(resp, stdout);
            if (strncmp(resp, "OK", 2) != 0) rc = 1;
        }
        return rc;
    } else {
        usage();
        return 1;
    }

    if (!send_cmd(cmd, resp, sizeof(resp))) {
        fprintf(stderr, "wllink-ctl: daemon not running\n");
        return 1;
    }
    fputs(resp, stdout);
    return (strncmp(resp, "ERR", 3) == 0) ? 1 : 0;
}

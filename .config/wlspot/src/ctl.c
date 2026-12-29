#define _GNU_SOURCE
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static int connect_daemon(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char path[256];
    if (rt && *rt) snprintf(path, sizeof(path), "%s/wlspot/wlspot.sock", rt);
    else snprintf(path, sizeof(path), "/tmp/wlspot.sock");

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_un sa;
    memset(&sa, 0, sizeof(sa));
    sa.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(sa.sun_path)) { close(fd); return -1; }
    memcpy(sa.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr *)&sa, sizeof(sa)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void read_line(int fd) {
    char buf[8192];
    size_t n = 0;
    while (n + 1 < sizeof(buf)) {
        ssize_t r = read(fd, buf + n, 1);
        if (r <= 0) break;
        if (buf[n] == '\n') { n++; break; }
        n++;
    }
    buf[n] = '\0';
    fputs(buf, stdout);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: wlspotctl <status|play|pause|toggle|stop|next|prev|seek MS|vol 0-100|shuffle on|off|repeat off|context|track|play-uri URI [TITLE]|quit>\n");
        return 1;
    }

    int fd = connect_daemon();
    if (fd < 0) {
        fprintf(stderr, "wlspot-d is not running\n");
        return 1;
    }

    /* Drain initial state broadcast if we're sending a mutating command */
    char cmd[1024];
    const char *a = argv[1];
    bool only_status = false;

    if (strcmp(a, "status") == 0) {
        only_status = true;
        cmd[0] = '\0';
    } else if (strcmp(a, "play") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"play\"}\n");
    } else if (strcmp(a, "pause") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"pause\"}\n");
    } else if (strcmp(a, "toggle") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"toggle\"}\n");
    } else if (strcmp(a, "stop") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"stop\"}\n");
    } else if (strcmp(a, "next") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"next\"}\n");
    } else if (strcmp(a, "prev") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"prev\"}\n");
    } else if (strcmp(a, "quit") == 0) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"shutdown\"}\n");
    } else if (strcmp(a, "seek") == 0 && argc >= 3) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"seek\",\"position_ms\":%lu}\n", strtoul(argv[2], NULL, 10));
    } else if (strcmp(a, "vol") == 0 && argc >= 3) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"set_volume\",\"volume\":%lu}\n", strtoul(argv[2], NULL, 10));
    } else if (strcmp(a, "shuffle") == 0 && argc >= 3) {
        int on = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0 || strcmp(argv[2], "true") == 0);
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"set_shuffle\",\"enabled\":%s}\n", on ? "true" : "false");
    } else if (strcmp(a, "repeat") == 0 && argc >= 3) {
        snprintf(cmd, sizeof(cmd), "{\"cmd\":\"set_repeat\",\"mode\":\"%s\"}\n", argv[2]);
    } else if (strcmp(a, "play-uri") == 0 && argc >= 3) {
        const char *title = argc >= 4 ? argv[3] : "Track";
        snprintf(cmd, sizeof(cmd),
                 "{\"cmd\":\"play_track\",\"track\":{\"uri\":\"%s\",\"title\":\"%s\",\"artist\":\"\",\"album\":\"\",\"duration_ms\":0}}\n",
                 argv[2], title);
    } else {
        fprintf(stderr, "unknown command: %s\n", a);
        close(fd);
        return 1;
    }

    if (only_status) {
        read_line(fd);
        close(fd);
        return 0;
    }

    /* Send command */
    size_t len = strlen(cmd);
    if (write(fd, cmd, len) != (ssize_t)len) {
        perror("write");
        close(fd);
        return 1;
    }
    /* Read initial snapshot then wait briefly for next update unless quit */
    read_line(fd);
    close(fd);
    return 0;
}

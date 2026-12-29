#define _GNU_SOURCE
#include "audio_pw.h"
#include "files.h"
#include "media.h"
#include "noise.h"
#include "proto.h"
#include "video_v4l.h"
#include "wl_in.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <linux/input-event-codes.h>
#include <net/if.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sodium.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_PEERS          16
#define MAX_SHORTCUTS      32
#define MAX_CLIP_RX        (10U * 1024U * 1024U)
#define MAX_HANDSHAKE_LEN  512U
#define TCP_RX_CAP         (4U + WLLINK_MAX_TCP_FRAME)
#define TCP_TX_CAP         (512U * 1024U)
#define PAIR_DURATION_MS   120000.0
#define PING_INTERVAL_MS   10000.0
#define PEER_TIMEOUT_MS    35000.0
#define BEACON_INTERVAL_MS 1500.0
#define PLI_MIN_GAP_MS     150.0
#define MIC_IDLE_GRACE_MS  1500.0
#define CAM_IDLE_GRACE_MS   2000.0
#define RELAY_IDLE_GRACE_MS 500.0

typedef struct {
    char label[28];
    char action[96];
} Shortcut;

typedef struct {
    uint8_t pub[NOISE_KEY_LEN];
    char name[64];
} PinnedPeer;

typedef struct {
    int fd;
    uint8_t buf[4 + MAX_HANDSHAKE_LEN];
    size_t len;
    uint32_t expect_len;
    struct sockaddr_in addr;
    double opened_ms;
} PendingHs;

typedef struct {
    bool running;
    uint16_t port;
    char state_dir[512];
    char sock_path[108];
    char hostname[64];

    NoiseKeypair id;
    PinnedPeer peers[MAX_PEERS];
    int npeers;

    /* Pairing window */
    bool pairing;
    char pair_pin[NOISE_PIN_LEN + 1];
    double pair_until_ms;
    double last_beacon_ms;

    /* Sockets */
    int tcp_listen_fd;
    int udp_fd;
    int ipc_listen_fd;

    /* Pending incoming handshake (isolated from active peer to prevent DoS) */
    PendingHs hs;

    /* Active peer session */
    int peer_fd;
    struct sockaddr_in peer_tcp_addr;
    bool peer_is_usb;
    bool has_peer_udp;
    struct sockaddr_in peer_udp_addr;

    NoiseSession sess;
    pthread_mutex_t tcp_tx_mu;
    pthread_mutex_t udp_tx_mu;

    uint8_t *tcp_rx;
    size_t tcp_rx_len;
    uint8_t *tcp_tx;
    size_t tcp_tx_len;
    size_t tcp_tx_cap;

    char peer_name[64];
    int peer_bat;
    bool peer_charging;
    uint16_t peer_caps;
    int rtt_ms;
    double last_rx_ms;
    double last_ping_ms;
    double last_pli_ms;

    Shortcut shortcuts[MAX_SHORTCUTS];
    int nshortcuts;

    /* Chunked clipboard reassembly (PNG screenshots / large text up to 10 MiB) */
    uint8_t *clip_rx_buf;
    size_t clip_rx_total;
    size_t clip_rx_got;
    ClipKind clip_rx_kind;

    /* Subsystems (all idle-zero-overhead) */
    WlInput *wl;
    FileMgr *files;
    AudioPw *audio;
    VideoV4l *video;
    MediaMgr *media;
    VideoReassembler vreasm;
    CamParams cam_params;
    bool cam_awaiting_idr;
    bool mic_demand_sent;
    bool mic_want_active;
    double mic_idle_deadline_ms;
    bool cam_demand_sent;
    bool cam_want_active;
    double cam_idle_deadline_ms;
    bool relay_demand_sent;
    bool relay_want_active;
    double relay_idle_deadline_ms;
    double pw_recover_at_ms;
} Daemon;

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl >= 0) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

static void mkdir_p_mode(const char *path, mode_t mode) {
    char tmp[512];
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

static void notify_wlbar(void) {
    /* Signal wlbar via SIGRTMIN+11 directly by scanning /proc (0 forks, 0 zombies!) */
    DIR *dir = opendir("/proc");
    if (!dir) return;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char p[64], comm[32] = {0};
        snprintf(p, sizeof(p), "/proc/%.16s/comm", de->d_name);
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if (n > 0) {
            comm[n] = '\0';
            if (strcmp(comm, "wlbar\n") == 0 || strcmp(comm, "wlbar") == 0) {
                pid_t pid = (pid_t)strtol(de->d_name, NULL, 10);
                if (pid > 1) (void)kill(pid, SIGRTMIN + 11);
            }
        }
    }
    closedir(dir);
}

static void spawn_notify(const char *title, const char *body) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("notify-send", "notify-send", "-a", "Phone", "-t", "4000",
                   "--", title, body, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

/* ---------- Identity & Pinned Peer Persistence ---------- */

static bool load_or_create_identity(Daemon *d) {
    mkdir_p_mode(d->state_dir, 0700);
    char path[600];
    snprintf(path, sizeof(path), "%s/identity.key", d->state_dir);

    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        uint8_t raw[64];
        ssize_t n = read(fd, raw, sizeof(raw));
        close(fd);
        if (n == 64) {
            memcpy(d->id.priv, raw, 32);
            memcpy(d->id.pub, raw + 32, 32);
            sodium_memzero(raw, sizeof(raw));
            return true;
        }
    }

    noise_keygen(&d->id);
    fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return false;
    uint8_t raw[64];
    memcpy(raw, d->id.priv, 32);
    memcpy(raw + 32, d->id.pub, 32);
    ssize_t w = write(fd, raw, sizeof(raw));
    sodium_memzero(raw, sizeof(raw));
    close(fd);
    return w == 64;
}

static void load_peers(Daemon *d) {
    d->npeers = 0;
    char path[600];
    snprintf(path, sizeof(path), "%s/peers.conf", d->state_dir);
    FILE *f = fopen(path, "r");
    if (!f) return;

    char line[256];
    while (fgets(line, sizeof(line), f) && d->npeers < MAX_PEERS) {
        line[strcspn(line, "\r\n")] = '\0';
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = '\0';
        uint8_t pub[NOISE_KEY_LEN];
        if (!noise_b64url_decode(line, pub, NOISE_KEY_LEN)) continue;
        memcpy(d->peers[d->npeers].pub, pub, NOISE_KEY_LEN);
        snprintf(d->peers[d->npeers].name, sizeof(d->peers[d->npeers].name), "%s", tab + 1);
        d->npeers++;
    }
    fclose(f);
}

static void save_peers(const Daemon *d) {
    char path[600], tmp[620];
    snprintf(path, sizeof(path), "%s/peers.conf", d->state_dir);
    snprintf(tmp, sizeof(tmp), "%s/peers.conf.tmp", d->state_dir);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); return; }
    for (int i = 0; i < d->npeers; i++) {
        char b64[64];
        noise_b64url_encode(d->peers[i].pub, NOISE_KEY_LEN, b64, sizeof(b64));
        fprintf(f, "%s\t%s\n", b64, d->peers[i].name);
    }
    fclose(f);
    rename(tmp, path);
}

static int find_peer(const Daemon *d, const uint8_t pub[NOISE_KEY_LEN]) {
    for (int i = 0; i < d->npeers; i++) {
        if (noise_consttime_eq(d->peers[i].pub, pub, NOISE_KEY_LEN)) return i;
    }
    return -1;
}

static void sanitize_single_line(const char *src, char *dst, size_t dst_sz, const char *fallback) {
    size_t j = 0;
    if (src) {
        for (size_t i = 0; src[i] && j + 1 < dst_sz; i++) {
            unsigned char c = (unsigned char)src[i];
            if (c < 0x20 || c == 0x7f) continue;
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
    if (j == 0 && fallback) snprintf(dst, dst_sz, "%s", fallback);
}

static void pin_or_update_peer(Daemon *d, const uint8_t pub[NOISE_KEY_LEN], const char *name) {
    char clean[64];
    sanitize_single_line(name, clean, sizeof(clean), "Android Phone");
    int idx = find_peer(d, pub);
    if (idx >= 0) {
        if (strcmp(d->peers[idx].name, clean) != 0) {
            snprintf(d->peers[idx].name, sizeof(d->peers[idx].name), "%s", clean);
            save_peers(d);
        }
        return;
    }
    if (d->npeers < MAX_PEERS) {
        memcpy(d->peers[d->npeers].pub, pub, NOISE_KEY_LEN);
        snprintf(d->peers[d->npeers].name, sizeof(d->peers[d->npeers].name), "%s", clean);
        d->npeers++;
        save_peers(d);
    }
}

/* ---------- LAN IPv4 Detection (prefers real Wi-Fi/Ethernet LAN over VPN tunnels!) ---------- */

static bool is_private_ipv4(uint32_t ip_h) {
    uint8_t a = (uint8_t)(ip_h >> 24);
    uint8_t b = (uint8_t)((ip_h >> 16) & 0xffU);
    return (a == 192 && b == 168) || (a == 172 && b >= 16 && b <= 31) || (a == 10);
}

static bool is_vpn_or_virt_if(const char *name) {
    if (!name) return true;
    return strncmp(name, "tun", 3) == 0 || strncmp(name, "tap", 3) == 0 ||
           strncmp(name, "wg", 2) == 0  || strncmp(name, "pvpn", 4) == 0 ||
           strncmp(name, "br-", 3) == 0 || strncmp(name, "docker", 6) == 0 ||
           strncmp(name, "virbr", 5) == 0 || strncmp(name, "tailscale", 9) == 0;
}

static void detect_lan_ipv4(char out[64]) {
    snprintf(out, 64, "127.0.0.1");

    /* 1. Prefer real physical LAN interfaces (skip loopback, point-to-point VPNs, virtual bridges) */
    struct ifaddrs *ifa = NULL;
    if (getifaddrs(&ifa) == 0) {
        char best[INET_ADDRSTRLEN] = {0};
        int best_score = -1;
        for (struct ifaddrs *it = ifa; it; it = it->ifa_next) {
            if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET) continue;
            if ((it->ifa_flags & IFF_LOOPBACK) || !(it->ifa_flags & IFF_UP)) continue;
            if ((it->ifa_flags & IFF_POINTOPOINT) || is_vpn_or_virt_if(it->ifa_name)) continue;
            struct sockaddr_in *sin = (struct sockaddr_in *)it->ifa_addr;
            uint32_t ip_h = ntohl(sin->sin_addr.s_addr);
            char buf[INET_ADDRSTRLEN];
            if (!inet_ntop(AF_INET, &sin->sin_addr, buf, sizeof(buf))) continue;
            int score = is_private_ipv4(ip_h) ? 10 : 1;
            if (it->ifa_name && (strncmp(it->ifa_name, "wl", 2) == 0 ||
                                 strncmp(it->ifa_name, "en", 2) == 0 ||
                                 strncmp(it->ifa_name, "eth", 3) == 0)) {
                score += 10;
            }
            if (score > best_score) {
                best_score = score;
                snprintf(best, sizeof(best), "%s", buf);
            }
        }
        freeifaddrs(ifa);
        if (best[0]) {
            snprintf(out, 64, "%s", best);
            return;
        }
    }

    /* 2. Fallback: kernel route probe */
    int s = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s >= 0) {
        struct sockaddr_in dst = {0};
        dst.sin_family = AF_INET;
        dst.sin_port = htons(53);
        inet_pton(AF_INET, "1.1.1.1", &dst.sin_addr);
        if (connect(s, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
            struct sockaddr_in loc = {0};
            socklen_t sl = sizeof(loc);
            if (getsockname(s, (struct sockaddr *)&loc, &sl) == 0) {
                char buf[INET_ADDRSTRLEN];
                if (inet_ntop(AF_INET, &loc.sin_addr, buf, sizeof(buf)) &&
                    strcmp(buf, "127.0.0.1") != 0 && strcmp(buf, "0.0.0.0") != 0) {
                    snprintf(out, 64, "%s", buf);
                }
            }
        }
        close(s);
    }
}

/* ---------- Encrypted TX Helpers (Mutex-Protected for RT Audio Thread) ---------- */

static bool send_tcp_frame_locked(Daemon *d, uint8_t ch, uint8_t flags,
                                  const uint8_t *plain, size_t plain_len, bool drop_if_full) {
    if (d->peer_fd < 0 || !d->sess.established) return false;
    size_t need = 4U + 10U + plain_len + NOISE_TAG_LEN;
    if (d->tcp_tx_len + need > d->tcp_tx_cap) {
        if (drop_if_full) return false;
        return false;
    }

    uint8_t stack_buf[2048];
    uint8_t *frame = (need <= sizeof(stack_buf)) ? stack_buf : malloc(need);
    if (!frame) return false;

    size_t flen = noise_tcp_encrypt(&d->sess, ch, flags, plain, plain_len, frame, need);
    if (flen == 0) {
        if (frame != stack_buf) free(frame);
        return false;
    }

    /* Fast path: if TX queue is empty, write directly to kernel socket */
    size_t off = 0;
    if (d->tcp_tx_len == 0) {
        ssize_t w = send(d->peer_fd, frame, flen, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) off = (size_t)w;
    }
    if (off < flen) {
        memcpy(d->tcp_tx + d->tcp_tx_len, frame + off, flen - off);
        d->tcp_tx_len += (flen - off);
    }
    if (frame != stack_buf) free(frame);
    return true;
}

static bool send_reliable(Daemon *d, uint8_t ch, uint8_t flags,
                          const uint8_t *plain, size_t plain_len) {
    pthread_mutex_lock(&d->tcp_tx_mu);
    bool ok = send_tcp_frame_locked(d, ch, flags, plain, plain_len, false);
    pthread_mutex_unlock(&d->tcp_tx_mu);
    return ok;
}

static bool send_realtime(Daemon *d, uint8_t ch, uint8_t flags,
                          const uint8_t *plain, size_t plain_len) {
    if (!d->peer_is_usb && d->has_peer_udp && d->udp_fd >= 0 &&
        plain_len + 30U <= WLLINK_MAX_UDP_DATAGRAM) {
        pthread_mutex_lock(&d->udp_tx_mu);
        bool ok = false;
        if (d->peer_fd >= 0 && d->sess.established && d->has_peer_udp) {
            uint8_t dgram[WLLINK_MAX_UDP_DATAGRAM];
            size_t dlen = noise_udp_encrypt(&d->sess, ch, flags, plain, plain_len, dgram, sizeof(dgram));
            if (dlen > 0) {
                ssize_t w = sendto(d->udp_fd, dgram, dlen, MSG_DONTWAIT,
                                   (const struct sockaddr *)&d->peer_udp_addr,
                                   sizeof(d->peer_udp_addr));
                ok = (w == (ssize_t)dlen);
            }
        }
        pthread_mutex_unlock(&d->udp_tx_mu);
        return ok;
    }
    pthread_mutex_lock(&d->tcp_tx_mu);
    bool ok = send_tcp_frame_locked(d, ch, flags, plain, plain_len, true);
    pthread_mutex_unlock(&d->tcp_tx_mu);
    return ok;
}

static void flush_tcp_tx(Daemon *d) {
    pthread_mutex_lock(&d->tcp_tx_mu);
    while (d->peer_fd >= 0 && d->tcp_tx_len > 0) {
        ssize_t w = send(d->peer_fd, d->tcp_tx, d->tcp_tx_len, MSG_NOSIGNAL | MSG_DONTWAIT);
        if (w > 0) {
            size_t uw = (size_t)w;
            if (uw < d->tcp_tx_len) {
                memmove(d->tcp_tx, d->tcp_tx + uw, d->tcp_tx_len - uw);
            }
            d->tcp_tx_len -= uw;
        } else {
            if (errno == EINTR) continue;
            break;
        }
    }
    pthread_mutex_unlock(&d->tcp_tx_mu);
}

static void send_ctrl_stream_cmd(Daemon *d, StreamId sid, bool enable) {
    uint8_t pkt[16];
    pkt[0] = CTRL_STREAM_CMD;
    pkt[1] = (uint8_t)sid;
    pkt[2] = enable ? 1U : 0U;
    size_t len = 3;
    if (sid == STREAM_CAM && enable) {
        proto_pack_cam_params(pkt + 3, &d->cam_params);
        len = 13;
    }
    send_reliable(d, CH_CONTROL, 0, pkt, len);
}

static void send_ctrl_stream_demand(Daemon *d, StreamId sid, bool active) {
    if (d->peer_fd < 0 || !d->sess.established) return;
    uint8_t pkt[3] = { CTRL_STREAM_DEMAND, (uint8_t)sid, active ? 1U : 0U };
    send_reliable(d, CH_CONTROL, 0, pkt, sizeof(pkt));
}

static void send_cam_pli(Daemon *d) {
    double t = now_ms();
    if (t - d->last_pli_ms >= PLI_MIN_GAP_MS) {
        d->last_pli_ms = t;
        uint8_t pli[1] = { CTRL_CAM_PLI };
        send_reliable(d, CH_CONTROL, 0, pli, 1);
    }
}

static void cam_initial_dims(const CamParams *cp, int *out_w, int *out_h) {
    int w = (cp->width >= 320 && cp->width <= 1920) ? (int)cp->width : 1280;
    int h = (cp->height >= 240 && cp->height <= 1080) ? (int)cp->height : 720;
    uint8_t rot = cp->rotation & 3U;
    if (rot == 1 || rot == 3) { *out_w = h; *out_h = w; }
    else { *out_w = w; *out_h = h; }
}

static void send_ctrl_hello(Daemon *d) {
    uint8_t pkt[96];
    size_t hlen = strlen(d->hostname);
    if (hlen > 60) hlen = 60;
    pkt[0] = CTRL_HELLO;
    pkt[1] = 255; /* PC battery N/A */
    pkt[2] = 0;
    wl_put_u16(pkt + 3, 0x001fU); /* caps: input, clip, file, audio, video */
    memcpy(pkt + 5, d->hostname, hlen);
    send_reliable(d, CH_CONTROL, 0, pkt, 5 + hlen);
}

/* ---------- Subsystem Callbacks ---------- */

static void clip_preview(const uint8_t *data, size_t len, char out[72]) {
    size_t j = 0;
    bool prev_sp = false;
    for (size_t i = 0; i < len && j < 62; i++) {
        unsigned char c = data[i];
        if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
            if (j > 0 && !prev_sp) { out[j++] = ' '; prev_sp = true; }
        } else if (c >= 0x20 && c != 0x7f) {
            out[j++] = (char)c;
            prev_sp = false;
        }
    }
    while (j > 0 && out[j - 1] == ' ') j--;
    /* Avoid slicing a multi-byte UTF-8 character */
    while (j > 0 && (((unsigned char)out[j - 1] & 0xc0) == 0x80)) j--;
    if (j < len && j >= 56) {
        memcpy(out + j, "\xe2\x80\xa6", 3);
        j += 3;
    }
    out[j] = '\0';
    if (j == 0) snprintf(out, 72, "Copied to clipboard");
}

static void spawn_notify_clip(const char *title, const char *body) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("notify-send", "notify-send", "-a", "wllink", "-t", "2400",
                   "--", title, body, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

static void spawn_mmsg_dispatch(const char *arg) {
    if (!arg || !arg[0]) return;
    pid_t p = fork();
    if (p == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        pid_t p2 = fork();
        if (p2 == 0) {
            execlp("mmsg", "mmsg", "dispatch", arg, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    } else if (p > 0) {
        waitpid(p, NULL, WNOHANG);
    }
}

static char *trim_ws(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = '\0';
    return s;
}

static void load_shortcuts(Daemon *d) {
    d->nshortcuts = 0;
    char path[512];
    const char *env_p = getenv("WLLINK_SHORTCUTS");
    if (env_p && env_p[0]) {
        snprintf(path, sizeof(path), "%s", env_p);
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        const char *home = getenv("HOME");
        if (xdg && xdg[0]) snprintf(path, sizeof(path), "%s/wllink/shortcuts.conf", xdg);
        else snprintf(path, sizeof(path), "%s/.config/wllink/shortcuts.conf", home ? home : "/tmp");
    }

    FILE *f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f) && d->nshortcuts < MAX_SHORTCUTS) {
            char *p = trim_ws(line);
            if (!p[0] || p[0] == '#') continue;
            char *sep = strchr(p, '|');
            if (!sep) continue;
            *sep = '\0';
            char *lbl = trim_ws(p);
            char *act = trim_ws(sep + 1);
            if (!lbl[0] || !act[0]) continue;
            Shortcut *sc = &d->shortcuts[d->nshortcuts++];
            snprintf(sc->label, sizeof(sc->label), "%s", lbl);
            snprintf(sc->action, sizeof(sc->action), "%s", act);
        }
        fclose(f);
    }
    if (d->nshortcuts == 0) {
        static const Shortcut defaults[] = {
            { "Apps",     "SUPER+a" },
            { "Terminal", "SUPER+t" },
            { "Files",    "SUPER+e" },
            { "Browser",  "SUPER+f" },
            { "Overview", "SUPER+Tab" },
            { "Close",    "SUPER+q" },
            { "Lock",     "SUPER+l" },
            { "Move ←",   "mmsg:tagtoleft,0" },
            { "Move →",   "mmsg:tagtoright,0" },
        };
        int n = (int)(sizeof(defaults) / sizeof(defaults[0]));
        for (int i = 0; i < n && i < MAX_SHORTCUTS; i++) d->shortcuts[i] = defaults[i];
        d->nshortcuts = n;
    }
}

static void send_ctrl_shortcuts(Daemon *d) {
    if (d->peer_fd < 0 || !d->sess.established || !(d->peer_caps & CAP_SHORTCUTS)) return;
    uint8_t buf[1024];
    size_t pos = 2;
    uint8_t count = 0;
    for (int i = 0; i < d->nshortcuts && count < 255; i++) {
        size_t ll = strlen(d->shortcuts[i].label);
        if (ll == 0 || ll > 27) continue;
        if (pos + 2U + ll > sizeof(buf)) break;
        buf[pos++] = (uint8_t)i;
        buf[pos++] = (uint8_t)ll;
        memcpy(buf + pos, d->shortcuts[i].label, ll);
        pos += ll;
        count++;
    }
    buf[0] = CTRL_SHORTCUTS;
    buf[1] = count;
    send_reliable(d, CH_CONTROL, 0, buf, pos);
}

static bool parse_evdev_key(const char *tok, uint32_t *out) {
    if (!tok || !tok[0]) return false;
    if (tok[1] == '\0') {
        char c = (char)tolower((unsigned char)tok[0]);
        static const char *chars = "abcdefghijklmnopqrstuvwxyz0123456789-=[]\\;',./`";
        static const uint16_t codes[] = {
            KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J,
            KEY_K, KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T,
            KEY_U, KEY_V, KEY_W, KEY_X, KEY_Y, KEY_Z,
            KEY_0, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9,
            KEY_MINUS, KEY_EQUAL, KEY_LEFTBRACE, KEY_RIGHTBRACE, KEY_BACKSLASH,
            KEY_SEMICOLON, KEY_APOSTROPHE, KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_GRAVE,
        };
        for (size_t i = 0; chars[i]; i++) {
            if (chars[i] == c) { *out = codes[i]; return true; }
        }
        return false;
    }
    static const struct { const char *name; uint16_t code; } named[] = {
        { "tab", KEY_TAB }, { "enter", KEY_ENTER }, { "return", KEY_ENTER }, { "ret", KEY_ENTER },
        { "esc", KEY_ESC }, { "escape", KEY_ESC }, { "space", KEY_SPACE },
        { "backspace", KEY_BACKSPACE }, { "delete", KEY_DELETE }, { "del", KEY_DELETE },
        { "left", KEY_LEFT }, { "right", KEY_RIGHT }, { "up", KEY_UP }, { "down", KEY_DOWN },
        { "home", KEY_HOME }, { "end", KEY_END }, { "pageup", KEY_PAGEUP }, { "pagedown", KEY_PAGEDOWN },
        { "print", KEY_SYSRQ }, { "minus", KEY_MINUS }, { "equal", KEY_EQUAL }, { "slash", KEY_SLASH },
        { "f1", KEY_F1 }, { "f2", KEY_F2 }, { "f3", KEY_F3 }, { "f4", KEY_F4 },
        { "f5", KEY_F5 }, { "f6", KEY_F6 }, { "f7", KEY_F7 }, { "f8", KEY_F8 },
        { "f9", KEY_F9 }, { "f10", KEY_F10 }, { "f11", KEY_F11 }, { "f12", KEY_F12 },
    };
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        if (strcasecmp(tok, named[i].name) == 0) { *out = named[i].code; return true; }
    }
    return false;
}

static void exec_shortcut(Daemon *d, uint8_t id) {
    if ((int)id >= d->nshortcuts) return;
    const char *act = d->shortcuts[id].action;
    if (strncmp(act, "mmsg:", 5) == 0) {
        spawn_mmsg_dispatch(act + 5);
        return;
    }
    if (!d->wl) return;
    char copy[96];
    snprintf(copy, sizeof(copy), "%s", act);
    uint32_t mods[6];
    int nmods = 0;
    uint32_t main_key = 0;
    bool has_key = false;

    char *save = NULL;
    for (char *tok = strtok_r(copy, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
        char *t = trim_ws(tok);
        if (strcasecmp(t, "super") == 0 || strcasecmp(t, "meta") == 0 || strcasecmp(t, "mod4") == 0) {
            if (nmods < 6) mods[nmods++] = KEY_LEFTMETA;
        } else if (strcasecmp(t, "ctrl") == 0 || strcasecmp(t, "control") == 0) {
            if (nmods < 6) mods[nmods++] = KEY_LEFTCTRL;
        } else if (strcasecmp(t, "alt") == 0 || strcasecmp(t, "mod1") == 0) {
            if (nmods < 6) mods[nmods++] = KEY_LEFTALT;
        } else if (strcasecmp(t, "shift") == 0) {
            if (nmods < 6) mods[nmods++] = KEY_LEFTSHIFT;
        } else if (parse_evdev_key(t, &main_key)) {
            has_key = true;
        }
    }
    if (!has_key && nmods == 0) return;
    for (int i = 0; i < nmods; i++) wl_in_key_evdev(d->wl, mods[i], true);
    if (has_key) {
        wl_in_key_evdev(d->wl, main_key, true);
        wl_in_key_evdev(d->wl, main_key, false);
    }
    for (int i = nmods - 1; i >= 0; i--) wl_in_key_evdev(d->wl, mods[i], false);
    wl_in_flush(d->wl);
}

static void reset_clip_rx(Daemon *d) {
    free(d->clip_rx_buf);
    d->clip_rx_buf = NULL;
    d->clip_rx_total = 0;
    d->clip_rx_got = 0;
    d->clip_rx_kind = CLIP_UTF8;
}

static void deliver_received_clipboard(Daemon *d, ClipKind kind, const uint8_t sha[32],
                                       const uint8_t *data, size_t len) {
    if (!d->wl || !data || len == 0) return;
    wl_in_set_clipboard(d->wl, kind, sha, data, len);
    wl_in_flush(d->wl);
    if (kind == CLIP_UTF8) {
        char prev[72];
        clip_preview(data, len, prev);
        spawn_notify_clip("Clipboard from Phone", prev);
    } else if (kind == CLIP_PNG) {
        char info[72];
        char sz_s[24];
        if (len >= 1024U * 1024U) snprintf(sz_s, sizeof(sz_s), "%.1f MB", (double)len / (1024.0 * 1024.0));
        else snprintf(sz_s, sizeof(sz_s), "%.0f KB", (double)len / 1024.0);
        if (len >= 24 && memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0 && memcmp(data + 12, "IHDR", 4) == 0) {
            uint32_t w = ((uint32_t)data[16] << 24) | ((uint32_t)data[17] << 16)
                       | ((uint32_t)data[18] << 8) | (uint32_t)data[19];
            uint32_t h = ((uint32_t)data[20] << 24) | ((uint32_t)data[21] << 16)
                       | ((uint32_t)data[22] << 8) | (uint32_t)data[23];
            snprintf(info, sizeof(info), "Image (%ux%u, %s)", w, h, sz_s);
        } else {
            snprintf(info, sizeof(info), "Image (%s)", sz_s);
        }
        spawn_notify_clip("Clipboard from Phone", info);
    }
}

static bool on_wl_clip(void *ud, ClipKind kind, const uint8_t sha256[32],
                       const uint8_t *data, size_t len) {
    Daemon *d = (Daemon *)ud;
    if (d->peer_fd < 0 || !d->sess.established) return false;
    if (len + 33U > WLLINK_MAX_PAYLOAD) return false;
    uint8_t *pkt = malloc(33U + len);
    if (!pkt) return false;
    pkt[0] = (uint8_t)kind;
    memcpy(pkt + 1, sha256, 32);
    if (len > 0) memcpy(pkt + 33, data, len);
    bool ok = send_reliable(d, CH_CLIPBOARD, 0, pkt, 33U + len);
    free(pkt);
    return ok;
}

static bool on_file_send(void *ud, const uint8_t *pkt, size_t len) {
    Daemon *d = (Daemon *)ud;
    return send_reliable(d, CH_FILE, 0, pkt, len);
}

static void on_audio_relay_pkt(void *ud, const uint8_t *pkt, size_t len) {
    Daemon *d = (Daemon *)ud;
    send_realtime(d, CH_AUDIO_DOWN, 0, pkt, len);
}

static bool on_media_send(void *ud, const uint8_t *pkt, size_t len) {
    Daemon *d = (Daemon *)ud;
    return send_reliable(d, CH_MEDIA, 0, pkt, len);
}

/* ---------- Peer Lifecycle ---------- */

static void disconnect_peer(Daemon *d, bool signal_bar) {
    bool was_conn = (d->peer_fd >= 0);

    pthread_mutex_lock(&d->tcp_tx_mu);
    pthread_mutex_lock(&d->udp_tx_mu);
    if (d->peer_fd >= 0) {
        close(d->peer_fd);
        d->peer_fd = -1;
    }
    noise_session_clear(&d->sess);
    d->tcp_tx_len = 0;
    d->tcp_rx_len = 0;
    d->has_peer_udp = false;
    d->peer_is_usb = false;
    pthread_mutex_unlock(&d->udp_tx_mu);
    pthread_mutex_unlock(&d->tcp_tx_mu);

    d->peer_name[0] = '\0';
    d->peer_bat = -1;
    d->peer_charging = false;
    d->peer_caps = 0;
    d->rtt_ms = -1;
    reset_clip_rx(d);

    /* Immediately reclaim all streaming subsystems (0 idle threads/nodes) */
    if (d->files) files_reset(d->files);
    if (d->media) media_set_watch(d->media, false);
    if (d->audio) {
        audio_pw_set_mic(d->audio, false);
        audio_pw_set_relay(d->audio, false);
    }
    if (d->video) video_v4l_stop(d->video);
    video_reasm_free(&d->vreasm);
    video_reasm_init(&d->vreasm);
    d->cam_awaiting_idr = false;
    d->mic_demand_sent = false;
    d->mic_want_active = false;
    d->mic_idle_deadline_ms = 0.0;
    d->cam_demand_sent = false;
    d->cam_want_active = false;
    d->cam_idle_deadline_ms = 0.0;
    d->relay_demand_sent = false;
    d->relay_want_active = false;
    d->relay_idle_deadline_ms = 0.0;

    if (was_conn && signal_bar) notify_wlbar();
}

static void close_pending_hs(Daemon *d) {
    if (d->hs.fd >= 0) {
        close(d->hs.fd);
        d->hs.fd = -1;
    }
    d->hs.len = 0;
    d->hs.expect_len = 0;
}

static bool apply_cam_state(Daemon *d, bool enable) {
    if (!enable) {
        video_v4l_stop(d->video);
        video_reasm_free(&d->vreasm);
        video_reasm_init(&d->vreasm);
        d->cam_awaiting_idr = false;
        d->cam_demand_sent = false;
        d->cam_want_active = false;
        d->cam_idle_deadline_ms = 0.0;
        if (d->peer_fd >= 0) send_ctrl_stream_cmd(d, STREAM_CAM, false);
        return true;
    }
    if (d->peer_fd < 0) return false;
    if (d->cam_params.width < 320 || d->cam_params.width > 1920) d->cam_params.width = 1280;
    if (d->cam_params.height < 240 || d->cam_params.height > 1080) d->cam_params.height = 720;
    if (d->cam_params.fps != 30 && d->cam_params.fps != 60) d->cam_params.fps = 30;
    if (d->cam_params.bitrate_kbps == 0) {
        if (d->peer_is_usb) d->cam_params.bitrate_kbps = (d->cam_params.width >= 1920) ? 8500 : 5500;
        else d->cam_params.bitrate_kbps = (d->cam_params.width >= 1920) ? 6000 : 3500;
    }

    int iw = 1280, ih = 720;
    cam_initial_dims(&d->cam_params, &iw, &ih);
    if (!video_v4l_start(d->video, iw, ih)) {
        return false;
    }
    video_reasm_free(&d->vreasm);
    video_reasm_init(&d->vreasm);
    d->cam_awaiting_idr = true;
    send_ctrl_stream_cmd(d, STREAM_CAM, true);
    return true;
}

/* ---------- Channel Packet Dispatch ---------- */

static void dispatch_channel(Daemon *d, uint8_t ch, uint8_t flags,
                             const uint8_t *plain, size_t len) {
    (void)flags;
    d->last_rx_ms = now_ms();

    switch (ch) {
    case CH_CONTROL: {
        if (len < 1) return;
        uint8_t op = plain[0];
        if (op == CTRL_PING) {
            uint8_t resp[32];
            size_t rlen = (len > sizeof(resp)) ? sizeof(resp) : len;
            memcpy(resp, plain, rlen);
            resp[0] = CTRL_PONG;
            send_reliable(d, CH_CONTROL, 0, resp, rlen);
        } else if (op == CTRL_PONG) {
            if (len >= 9) {
                uint64_t sent_us = wl_get_u64(plain + 1);
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                uint64_t cur_us = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
                if (cur_us >= sent_us) d->rtt_ms = (int)((cur_us - sent_us) / 1000ULL);
            }
        } else if (op == CTRL_HELLO && len >= 5) {
            int bat = (plain[1] <= 100) ? (int)plain[1] : -1;
            bool chg = (plain[2] != 0);
            uint16_t caps = wl_get_u16(plain + 3);
            bool newly_shortcuts = ((caps & CAP_SHORTCUTS) != 0 && (d->peer_caps & CAP_SHORTCUTS) == 0);
            bool changed = (bat != d->peer_bat || chg != d->peer_charging);
            d->peer_bat = bat;
            d->peer_charging = chg;
            d->peer_caps = caps;
            if (len > 5) {
                char raw[64];
                size_t nlen = len - 5;
                if (nlen >= sizeof(raw)) nlen = sizeof(raw) - 1;
                memcpy(raw, plain + 5, nlen);
                raw[nlen] = '\0';
                char clean[64];
                sanitize_single_line(raw, clean, sizeof(clean), d->peer_name[0] ? d->peer_name : "Android");
                if (strcmp(clean, d->peer_name) != 0) {
                    snprintf(d->peer_name, sizeof(d->peer_name), "%s", clean);
                    pin_or_update_peer(d, d->sess.remote_pub, clean);
                    changed = true;
                }
            }
            if (newly_shortcuts) {
                load_shortcuts(d);
                send_ctrl_shortcuts(d);
            }
            if (changed) notify_wlbar();
        } else if (op == CTRL_STREAM_CMD && len >= 3) {
            StreamId sid = (StreamId)plain[1];
            bool en = (plain[2] != 0);
            if (sid == STREAM_MIC) {
                bool ok = audio_pw_set_mic(d->audio, en);
                if (!en || !ok) {
                    d->mic_demand_sent = false;
                    d->mic_want_active = false;
                    d->mic_idle_deadline_ms = 0.0;
                }
                if (en && !ok) send_ctrl_stream_cmd(d, STREAM_MIC, false);
            } else if (sid == STREAM_AUDIO_RELAY) {
                bool ok = audio_pw_set_relay(d->audio, en);
                if (!en || !ok) {
                    d->relay_demand_sent = false;
                    d->relay_want_active = false;
                    d->relay_idle_deadline_ms = 0.0;
                }
                if (en && !ok) send_ctrl_stream_cmd(d, STREAM_AUDIO_RELAY, false);
            } else if (sid == STREAM_CAM) {
                if (en && len >= 13) proto_unpack_cam_params(plain + 3, &d->cam_params);
                if (en) {
                    int iw = 1280, ih = 720;
                    cam_initial_dims(&d->cam_params, &iw, &ih);
                    bool ok = video_v4l_start(d->video, iw, ih);
                    if (ok) {
                        video_reasm_free(&d->vreasm);
                        video_reasm_init(&d->vreasm);
                        d->cam_awaiting_idr = true;
                    } else {
                        d->cam_demand_sent = false;
                        d->cam_want_active = false;
                        d->cam_idle_deadline_ms = 0.0;
                        send_ctrl_stream_cmd(d, STREAM_CAM, false);
                    }
                } else {
                    video_v4l_stop(d->video);
                    video_reasm_free(&d->vreasm);
                    video_reasm_init(&d->vreasm);
                    d->cam_awaiting_idr = false;
                    d->cam_demand_sent = false;
                    d->cam_want_active = false;
                    d->cam_idle_deadline_ms = 0.0;
                }
            }
        } else if (op == CTRL_CAM_CFG && len >= 11) {
            proto_unpack_cam_params(plain + 1, &d->cam_params);
        } else if (op == CTRL_UDP_BIND && len >= 3) {
            if (!d->peer_is_usb) {
                uint16_t uport = wl_get_u16(plain + 1);
                if (uport > 0) {
                    pthread_mutex_lock(&d->udp_tx_mu);
                    d->peer_udp_addr = d->peer_tcp_addr;
                    d->peer_udp_addr.sin_port = htons(uport);
                    d->has_peer_udp = true;
                    pthread_mutex_unlock(&d->udp_tx_mu);
                }
            }
        } else if (op == CTRL_NOTIFY && len >= 3) {
            uint16_t tlen = wl_get_u16(plain + 1);
            if (3U + tlen <= len) {
                char t_raw[96], b_raw[160], t_clean[96], b_clean[160];
                size_t tl = tlen < sizeof(t_raw) - 1 ? tlen : sizeof(t_raw) - 1;
                memcpy(t_raw, plain + 3, tl);
                t_raw[tl] = '\0';
                size_t bl = len - 3U - tlen;
                if (bl >= sizeof(b_raw)) bl = sizeof(b_raw) - 1;
                memcpy(b_raw, plain + 3U + tlen, bl);
                b_raw[bl] = '\0';
                sanitize_single_line(t_raw, t_clean, sizeof(t_clean), "Phone");
                sanitize_single_line(b_raw, b_clean, sizeof(b_clean), "");
                spawn_notify(t_clean, b_clean);
            }
        } else if (op == CTRL_DISCONNECT) {
            disconnect_peer(d, true);
        } else if (op == CTRL_UNPAIR) {
            d->npeers = 0;
            save_peers(d);
            spawn_notify("Phone Link", "Unpaired from phone");
            disconnect_peer(d, true);
        }
        break;
    }

    case CH_INPUT: {
        if (len < 1) return;
        uint8_t op = plain[0];
        if (op == IN_KEEPALIVE) return;
        if (!d->wl) return;
        if (op == IN_PTR_MOVE && len >= 5) {
            int16_t dx16 = (int16_t)wl_get_u16(plain + 1);
            int16_t dy16 = (int16_t)wl_get_u16(plain + 3);
            wl_in_pointer_move(d->wl, (double)dx16 / 16.0, (double)dy16 / 16.0);
        } else if (op == IN_PTR_BTN && len >= 6) {
            uint32_t btn = wl_get_u32(plain + 1);
            wl_in_pointer_button(d->wl, btn, plain[5] != 0);
        } else if (op == IN_PTR_SCROLL && len >= 5) {
            int16_t dx16 = (int16_t)wl_get_u16(plain + 1);
            int16_t dy16 = (int16_t)wl_get_u16(plain + 3);
            wl_in_pointer_scroll(d->wl, (double)dx16 / 16.0, (double)dy16 / 16.0);
        } else if (op == IN_KEY_EVDEV && len >= 6) {
            uint32_t key = wl_get_u32(plain + 1);
            wl_in_key_evdev(d->wl, key, plain[5] != 0);
        } else if (op == IN_KEY_UTF8 && len > 1) {
            wl_in_key_utf8(d->wl, (const char *)(plain + 1), len - 1);
        } else if (op == IN_WS_STEP && len >= 2) {
            int8_t delta = (int8_t)plain[1];
            /* Natural 3-finger swipe (matches trackpad_natural_scrolling=1):
             * dragging fingers left (delta < 0) pulls the next/right workspace in. */
            uint32_t dir_key = (delta < 0) ? KEY_RIGHT : KEY_LEFT;
            wl_in_key_evdev(d->wl, KEY_LEFTMETA, true);
            wl_in_key_evdev(d->wl, KEY_LEFTCTRL, true);
            wl_in_key_evdev(d->wl, dir_key, true);
            wl_in_key_evdev(d->wl, dir_key, false);
            wl_in_key_evdev(d->wl, KEY_LEFTCTRL, false);
            wl_in_key_evdev(d->wl, KEY_LEFTMETA, false);
        } else if (op == IN_SHORTCUT && len >= 2) {
            exec_shortcut(d, plain[1]);
        }
        wl_in_flush(d->wl);
        break;
    }

    case CH_CLIPBOARD: {
        if (len < 1) return;
        ClipKind kind = (ClipKind)plain[0];
        if (kind == CLIP_CHUNK) {
            if (len < 10) return;
            ClipKind inner = (ClipKind)plain[1];
            uint32_t total = wl_get_u32(plain + 2);
            uint32_t off   = wl_get_u32(plain + 6);
            size_t clen    = len - 10U;
            if ((inner != CLIP_UTF8 && inner != CLIP_PNG) || total == 0 || total > MAX_CLIP_RX || clen == 0) {
                reset_clip_rx(d);
                return;
            }
            if (off == 0) {
                reset_clip_rx(d);
                d->clip_rx_buf = malloc(total);
                if (!d->clip_rx_buf) return;
                d->clip_rx_total = total;
                d->clip_rx_got = 0;
                d->clip_rx_kind = inner;
            }
            if (!d->clip_rx_buf || inner != d->clip_rx_kind || total != d->clip_rx_total ||
                off != d->clip_rx_got || (size_t)off + clen > d->clip_rx_total) {
                reset_clip_rx(d);
                return;
            }
            memcpy(d->clip_rx_buf + off, plain + 10, clen);
            d->clip_rx_got += clen;
            if (d->clip_rx_got == d->clip_rx_total) {
                uint8_t sha[32];
                crypto_hash_sha256(sha, d->clip_rx_buf, d->clip_rx_total);
                deliver_received_clipboard(d, d->clip_rx_kind, sha, d->clip_rx_buf, d->clip_rx_total);
                reset_clip_rx(d);
            }
        } else if ((kind == CLIP_UTF8 || kind == CLIP_PNG) && len > 33) {
            deliver_received_clipboard(d, kind, plain + 1, plain + 33, len - 33);
        }
        break;
    }

    case CH_FILE:
        if (d->files) files_on_packet(d->files, plain, len);
        break;

    case CH_MEDIA:
        if (d->media) media_on_packet(d->media, plain, len);
        break;

    case CH_AUDIO_UP:
        if (d->audio) audio_pw_push_mic_packet(d->audio, plain, len);
        break;

    case CH_VIDEO_UP: {
        if (!d->video || !video_v4l_active(d->video)) return;
        const uint8_t *nalu = NULL;
        size_t nalu_len = 0;
        uint32_t pts_us = 0;
        uint8_t vflags = 0;
        int r = video_reasm_push(&d->vreasm, plain, len, &nalu, &nalu_len, &pts_us, &vflags);
        if (r < 0) {
            d->cam_awaiting_idr = true;
            send_cam_pli(d);
        } else if (r >= 1 && nalu && nalu_len > 0) {
            bool is_key = (vflags & VIDEO_FLAG_KEYFRAME) != 0;
            if (r == 2 && !is_key) {
                /* Frame/fragment gap right before a dependent P-frame -> drop & wait for fresh IDR */
                d->cam_awaiting_idr = true;
                send_cam_pli(d);
                break;
            }
            if (is_key) {
                d->cam_awaiting_idr = false;
            } else if (d->cam_awaiting_idr) {
                /* Discard corrupted P-frames until clean IDR arrives (zero macroblock smearing!) */
                send_cam_pli(d);
                break;
            }
            uint8_t rot = (uint8_t)((vflags & VIDEO_FLAG_ROT_MASK) >> VIDEO_FLAG_ROT_SHIFT);
            video_v4l_push_h264(d->video, nalu, nalu_len, rot);
        }
        break;
    }

    default:
        break;
    }
}

/* ---------- Handshake & Transport IO ---------- */

static void handle_pending_hs_read(Daemon *d) {
    if (d->hs.fd < 0) return;

    ssize_t n = recv(d->hs.fd, d->hs.buf + d->hs.len,
                     sizeof(d->hs.buf) - d->hs.len, MSG_DONTWAIT);
    if (n <= 0) {
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
        close_pending_hs(d);
        return;
    }
    d->hs.len += (size_t)n;
    if (d->hs.len < 4) return;

    if (d->hs.expect_len == 0) {
        uint32_t mlen = wl_get_u32(d->hs.buf);
        if (mlen < NOISE_IK_MSG1_OVERHEAD || mlen > MAX_HANDSHAKE_LEN) {
            close_pending_hs(d);
            return;
        }
        d->hs.expect_len = mlen;
    }
    if (d->hs.len < 4U + d->hs.expect_len) return;

    /* Run Noise_IK responder step 1 */
    NoiseHandshake nh;
    noise_ik_init_responder(&nh, &d->id);
    uint8_t payload[256];
    size_t payload_len = 0;
    bool ok = noise_ik_read_msg1(&nh, d->hs.buf + 4, d->hs.expect_len,
                                 payload, sizeof(payload), &payload_len);
    if (!ok) {
        noise_handshake_clear(&nh);
        close_pending_hs(d);
        return;
    }

    /* Check peer authorization: pinned key OR active pairing window with matching 6-digit PIN */
    int pinned_idx = find_peer(d, nh.rs);
    bool authorized = (pinned_idx >= 0);
    bool newly_paired = false;

    char req_name[64] = {0};
    if (payload_len > NOISE_PIN_LEN) {
        size_t nl = payload_len - NOISE_PIN_LEN;
        if (nl >= sizeof(req_name)) nl = sizeof(req_name) - 1;
        memcpy(req_name, payload + NOISE_PIN_LEN, nl);
        req_name[nl] = '\0';
    }

    if (!authorized && d->pairing && now_ms() < d->pair_until_ms &&
        payload_len >= NOISE_PIN_LEN &&
        noise_consttime_eq(payload, d->pair_pin, NOISE_PIN_LEN)) {
        authorized = true;
        newly_paired = true;
    }

    if (!authorized) {
        noise_handshake_clear(&nh);
        close_pending_hs(d);
        return;
    }

    /* Send msg2 and finalize NoiseSession */
    uint8_t out_buf[4 + NOISE_IK_MSG2_OVERHEAD + 64];
    NoiseSession new_sess;
    size_t hlen = strlen(d->hostname);
    if (hlen > 60) hlen = 60;
    size_t m2len = noise_ik_write_msg2(&nh, (const uint8_t *)d->hostname, hlen,
                                       out_buf + 4, sizeof(out_buf) - 4, &new_sess);
    noise_handshake_clear(&nh);
    if (m2len == 0) {
        close_pending_hs(d);
        return;
    }
    wl_put_u32(out_buf, (uint32_t)m2len);

    /* Write msg2 synchronously (tiny ~60 bytes on fresh TCP socket) */
    size_t total = 4U + m2len, sent = 0;
    while (sent < total) {
        ssize_t w = send(d->hs.fd, out_buf + sent, total - sent, MSG_NOSIGNAL);
        if (w > 0) sent += (size_t)w;
        else if (errno == EINTR) continue;
        else { close_pending_hs(d); noise_session_clear(&new_sess); return; }
    }

    /* Authorized & msg2 delivered -> promote to active peer! */
    if (d->peer_fd >= 0) disconnect_peer(d, false);

    if (newly_paired) {
        pin_or_update_peer(d, new_sess.remote_pub, req_name);
        d->pairing = false;
        memset(d->pair_pin, 0, sizeof(d->pair_pin));
    } else if (req_name[0]) {
        pin_or_update_peer(d, new_sess.remote_pub, req_name);
    }

    pthread_mutex_lock(&d->tcp_tx_mu);
    pthread_mutex_lock(&d->udp_tx_mu);
    d->peer_fd = d->hs.fd;
    d->peer_tcp_addr = d->hs.addr;
    d->peer_is_usb = (ntohl(d->peer_tcp_addr.sin_addr.s_addr) == INADDR_LOOPBACK);
    d->has_peer_udp = false;
    d->sess = new_sess;
    d->tcp_rx_len = 0;
    d->tcp_tx_len = 0;
    pthread_mutex_unlock(&d->udp_tx_mu);
    pthread_mutex_unlock(&d->tcp_tx_mu);

    d->hs.fd = -1;
    d->hs.len = 0;
    d->hs.expect_len = 0;

    int idx = find_peer(d, d->sess.remote_pub);
    snprintf(d->peer_name, sizeof(d->peer_name), "%s",
             (idx >= 0 && d->peers[idx].name[0]) ? d->peers[idx].name : "Android Phone");
    d->peer_bat = -1;
    d->peer_charging = false;
    d->rtt_ms = d->peer_is_usb ? 1 : -1;
    d->last_rx_ms = now_ms();
    d->last_ping_ms = d->last_rx_ms;

    /* Copy any leftover bytes that arrived right after msg1 */
    /* (hs.buf had only exact msg1 in normal flows, handled cleanly if pipelined) */

    if (d->wl) wl_in_reset_clip_dedup(d->wl);
    send_ctrl_hello(d);
    notify_wlbar();
}

static void handle_peer_tcp_read(Daemon *d) {
    if (d->peer_fd < 0) return;
    while (d->peer_fd >= 0) {
        size_t avail = TCP_RX_CAP - d->tcp_rx_len;
        if (avail == 0) { disconnect_peer(d, true); return; }
        ssize_t n = recv(d->peer_fd, d->tcp_rx + d->tcp_rx_len, avail, MSG_DONTWAIT);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            if (errno == EINTR) continue;
            disconnect_peer(d, true);
            return;
        }
        if (n == 0) {
            disconnect_peer(d, true);
            return;
        }
        d->tcp_rx_len += (size_t)n;

        while (d->peer_fd >= 0 && d->tcp_rx_len >= 4) {
            uint32_t body_len = wl_get_u32(d->tcp_rx);
            if (body_len < 10U + NOISE_TAG_LEN || body_len > WLLINK_MAX_TCP_FRAME) {
                disconnect_peer(d, true);
                return;
            }
            if (d->tcp_rx_len < 4U + body_len) break;

            uint8_t ch = 0, flags = 0;
            uint8_t plain[WLLINK_MAX_PAYLOAD];
            size_t plain_len = 0;
            bool ok = noise_tcp_decrypt(&d->sess, d->tcp_rx + 4, body_len,
                                        &ch, &flags, plain, sizeof(plain), &plain_len);
            size_t consumed = 4U + body_len;
            if (consumed < d->tcp_rx_len) {
                memmove(d->tcp_rx, d->tcp_rx + consumed, d->tcp_rx_len - consumed);
            }
            d->tcp_rx_len -= consumed;

            if (!ok) {
                disconnect_peer(d, true);
                return;
            }
            d->last_rx_ms = now_ms();
        dispatch_channel(d, ch, flags, plain, plain_len);
        }
    }
}

static void send_beacon_to(Daemon *d, const struct sockaddr_in *dst) {
    if (d->udp_fd < 0) return;
    uint8_t beacon[BEACON_SIZE];
    uint8_t bflags = d->pairing ? BEACON_FLAG_PAIRING : 0U;
    proto_encode_beacon(beacon, bflags, d->port, d->id.pub);
    sendto(d->udp_fd, beacon, sizeof(beacon), MSG_DONTWAIT,
           (const struct sockaddr *)dst, sizeof(*dst));
}

static void handle_udp_read(Daemon *d) {
    uint8_t buf[WLLINK_MAX_UDP_DATAGRAM + 64];
    uint8_t plain[WLLINK_MAX_UDP_DATAGRAM];

    for (int iter = 0; iter < 256; iter++) {
        struct sockaddr_in src = {0};
        socklen_t sl = sizeof(src);
        ssize_t n = recvfrom(d->udp_fd, buf, sizeof(buf), MSG_DONTWAIT,
                             (struct sockaddr *)&src, &sl);
        if (n <= 0) break;

        /* 4-byte LAN discovery probe "WLQ1" -> reply immediately with opaque 16-byte beacon */
        if (n == 4 && memcmp(buf, "WLQ1", 4) == 0) {
            if (d->pairing || d->npeers > 0) send_beacon_to(d, &src);
            continue;
        }

        if (d->peer_fd < 0 || !d->sess.established) continue;

        uint8_t ch = 0, flags = 0;
        size_t plain_len = 0;
        if (!noise_udp_decrypt(&d->sess, buf, (size_t)n, &ch, &flags,
                               plain, sizeof(plain), &plain_len)) {
            continue;
        }

        /* Auto-learn peer's live UDP endpoint on first authenticated datagram */
        if (!d->peer_is_usb && src.sin_addr.s_addr == d->peer_tcp_addr.sin_addr.s_addr) {
            pthread_mutex_lock(&d->udp_tx_mu);
            d->peer_udp_addr = src;
            d->has_peer_udp = true;
            pthread_mutex_unlock(&d->udp_tx_mu);
        }

        d->last_rx_ms = now_ms();
        dispatch_channel(d, ch, flags, plain, plain_len);
    }
}

/* ---------- Unix IPC Command Handler ---------- */

static void format_status(Daemon *d, char *out, size_t cap) {
    char host[64];
    detect_lan_ipv4(host);
    double rem_ms = d->pairing ? (d->pair_until_ms - now_ms()) : 0.0;
    if (rem_ms < 0.0) rem_ms = 0.0;
    char uri[256] = {0};
    if (d->pairing) {
        noise_format_qr_uri(host, d->port, d->id.pub, d->pair_pin, uri, sizeof(uri));
    }

    const char *tr = (d->peer_fd < 0) ? "none" : (d->peer_is_usb ? "usb" : "wifi");
    snprintf(out, cap,
             "connected=%d\n"
             "peer_name=%s\n"
             "transport=%s\n"
             "battery=%d\n"
             "charging=%d\n"
             "rtt_ms=%d\n"
             "mic=%d\n"
             "relay=%d\n"
             "cam=%d\n"
             "cam_dev=%d\n"
             "cam_w=%u\n"
             "cam_h=%u\n"
             "cam_fps=%u\n"
             "cam_lens=%u\n"
             "cam_torch=%u\n"
             "pairing=%d\n"
             "pair_ttl=%d\n"
             "pair_pin=%s\n"
             "pair_host=%s\n"
             "pair_port=%u\n"
             "pair_uri=%s\n"
             "paired_count=%d\n",
             d->peer_fd >= 0 ? 1 : 0,
             d->peer_fd >= 0 ? d->peer_name : "",
             tr,
             d->peer_fd >= 0 ? d->peer_bat : -1,
             (d->peer_fd >= 0 && d->peer_charging) ? 1 : 0,
             d->peer_fd >= 0 ? d->rtt_ms : -1,
             audio_pw_mic_active(d->audio) ? 1 : 0,
             audio_pw_relay_active(d->audio) ? 1 : 0,
             video_v4l_active(d->video) ? 1 : 0,
             video_v4l_dev_nr(d->video),
             (unsigned)d->cam_params.width,
             (unsigned)d->cam_params.height,
             (unsigned)d->cam_params.fps,
             (unsigned)d->cam_params.lens,
             (unsigned)d->cam_params.torch,
             d->pairing ? 1 : 0,
             (int)(rem_ms / 1000.0 + 0.5),
             d->pairing ? d->pair_pin : "",
             host,
             (unsigned)d->port,
             uri,
             d->npeers);
}

static void handle_ipc_client(Daemon *d, int cfd) {
    char cmd[4096];
    ssize_t n = recv(cfd, cmd, sizeof(cmd) - 1, 0);
    if (n <= 0) { close(cfd); return; }
    cmd[n] = '\0';
    cmd[strcspn(cmd, "\r\n")] = '\0';

    char resp[2048];
    resp[0] = '\0';

    if (strcmp(cmd, "STATUS") == 0) {
        format_status(d, resp, sizeof(resp));
    } else if (strcmp(cmd, "PAIR") == 0) {
        if (!d->pairing || now_ms() >= d->pair_until_ms) {
            noise_random_pin(d->pair_pin);
            d->pairing = true;
            d->last_beacon_ms = 0.0;
        }
        d->pair_until_ms = now_ms() + PAIR_DURATION_MS;
        format_status(d, resp, sizeof(resp));
    } else if (strcmp(cmd, "PAIR_STOP") == 0) {
        d->pairing = false;
        memset(d->pair_pin, 0, sizeof(d->pair_pin));
        snprintf(resp, sizeof(resp), "OK\n");
    } else if (strcmp(cmd, "DISCONNECT") == 0) {
        if (d->peer_fd >= 0) {
            uint8_t op = CTRL_DISCONNECT;
            send_reliable(d, CH_CONTROL, 0, &op, 1);
            shutdown(d->peer_fd, SHUT_WR);
            usleep(15000);
        }
        disconnect_peer(d, true);
        snprintf(resp, sizeof(resp), "OK\n");
    } else if (strcmp(cmd, "UNPAIR") == 0) {
        if (d->peer_fd >= 0) {
            uint8_t op = CTRL_UNPAIR;
            send_reliable(d, CH_CONTROL, 0, &op, 1);
            shutdown(d->peer_fd, SHUT_WR);
            usleep(15000);
        }
        d->npeers = 0;
        save_peers(d);
        disconnect_peer(d, true);
        snprintf(resp, sizeof(resp), "OK\n");
    } else if (strncmp(cmd, "MIC ", 4) == 0) {
        bool en = (atoi(cmd + 4) != 0);
        if (en && d->peer_fd < 0) {
            snprintf(resp, sizeof(resp), "ERR not connected\n");
        } else {
            bool ok = audio_pw_set_mic(d->audio, en);
            if (!en || !ok) {
                d->mic_demand_sent = false;
                d->mic_want_active = false;
                d->mic_idle_deadline_ms = 0.0;
            }
            if (ok && d->peer_fd >= 0) send_ctrl_stream_cmd(d, STREAM_MIC, en);
            snprintf(resp, sizeof(resp), ok ? "OK\n" : "ERR pipewire\n");
        }
    } else if (strncmp(cmd, "RELAY ", 6) == 0) {
        bool en = (atoi(cmd + 6) != 0);
        if (en && d->peer_fd < 0) {
            snprintf(resp, sizeof(resp), "ERR not connected\n");
        } else {
            bool ok = audio_pw_set_relay(d->audio, en);
            if (!en || !ok) {
                d->relay_demand_sent = false;
                d->relay_want_active = false;
                d->relay_idle_deadline_ms = 0.0;
            }
            if (ok && d->peer_fd >= 0) send_ctrl_stream_cmd(d, STREAM_AUDIO_RELAY, en);
            snprintf(resp, sizeof(resp), ok ? "OK\n" : "ERR pipewire\n");
        }
    } else if (strncmp(cmd, "CAM ", 4) == 0) {
        int en = 0, w = d->cam_params.width, h = d->cam_params.height;
        int fps = d->cam_params.fps, lens = d->cam_params.lens, torch = d->cam_params.torch;
        int parsed = sscanf(cmd + 4, "%d %d %d %d %d %d", &en, &w, &h, &fps, &lens, &torch);
        if (parsed >= 1) {
            if (parsed >= 3) { d->cam_params.width = (uint16_t)w; d->cam_params.height = (uint16_t)h; }
            if (parsed >= 4) d->cam_params.fps = (uint8_t)fps;
            if (parsed >= 5) d->cam_params.lens = (uint8_t)lens;
            if (parsed >= 6) d->cam_params.torch = (uint8_t)torch;
            d->cam_params.bitrate_kbps = d->peer_is_usb
                ? ((d->cam_params.width >= 1920) ? 8500 : 5500)
                : ((d->cam_params.width >= 1920) ? 6000 : 3500);
            bool ok = apply_cam_state(d, en != 0);
            snprintf(resp, sizeof(resp), ok ? "OK\n" : "ERR v4l2loopback\n");
        } else {
            snprintf(resp, sizeof(resp), "ERR args\n");
        }
    } else if (strncmp(cmd, "CAM_CFG ", 8) == 0) {
        int w = d->cam_params.width, h = d->cam_params.height;
        int fps = d->cam_params.fps, lens = d->cam_params.lens, torch = d->cam_params.torch;
        if (sscanf(cmd + 8, "%d %d %d %d %d", &w, &h, &fps, &lens, &torch) >= 2) {
            CamParams prev = d->cam_params;
            d->cam_params.width = (uint16_t)w;
            d->cam_params.height = (uint16_t)h;
            d->cam_params.fps = (uint8_t)fps;
            d->cam_params.lens = (uint8_t)lens;
            d->cam_params.torch = (lens == 1) ? 0U : (uint8_t)(torch != 0);
            d->cam_params.bitrate_kbps = d->peer_is_usb
                ? ((d->cam_params.width >= 1920) ? 8500 : 5500)
                : ((d->cam_params.width >= 1920) ? 6000 : 3500);
            bool torch_only = (d->cam_params.width == prev.width &&
                               d->cam_params.height == prev.height &&
                               d->cam_params.fps == prev.fps &&
                               d->cam_params.lens == prev.lens);
            if (video_v4l_active(d->video) && !torch_only) {
                apply_cam_state(d, true);
            } else if (d->peer_fd >= 0) {
                /* Instant CTRL_CAM_CFG for torch toggles (or standby preset changes):
                 * zero vreasm reset, zero MediaCodec reopen, < 15 ms LED toggle! */
                uint8_t cfg_pkt[11];
                cfg_pkt[0] = CTRL_CAM_CFG;
                proto_pack_cam_params(cfg_pkt + 1, &d->cam_params);
                send_reliable(d, CH_CONTROL, 0, cfg_pkt, sizeof(cfg_pkt));
            }
            snprintf(resp, sizeof(resp), "OK\n");
        } else {
            snprintf(resp, sizeof(resp), "ERR args\n");
        }
    } else if (strncmp(cmd, "SEND ", 5) == 0) {
        if (d->peer_fd < 0) {
            snprintf(resp, sizeof(resp), "ERR not connected\n");
        } else if (files_queue_send(d->files, cmd + 5)) {
            snprintf(resp, sizeof(resp), "OK\n");
        } else {
            snprintf(resp, sizeof(resp), "ERR cannot open file\n");
        }
    } else if (strcmp(cmd, "CLIP") == 0) {
        if (d->peer_fd < 0) {
            snprintf(resp, sizeof(resp), "ERR not connected\n");
        } else if (d->wl && wl_in_push_current_clipboard(d->wl)) {
            char body[96];
            snprintf(body, sizeof(body), "Sent to %s", d->peer_name[0] ? d->peer_name : "Phone");
            spawn_notify_clip("Clipboard", body);
            snprintf(resp, sizeof(resp), "OK\n");
        } else {
            snprintf(resp, sizeof(resp), "ERR empty clipboard\n");
        }
    } else if (strcmp(cmd, "RELOAD") == 0) {
        load_shortcuts(d);
        send_ctrl_shortcuts(d);
        snprintf(resp, sizeof(resp), "OK %d\n", d->nshortcuts);
    } else if (strcmp(cmd, "QUIT") == 0) {
        d->running = false;
        snprintf(resp, sizeof(resp), "OK\n");
    } else {
        snprintf(resp, sizeof(resp), "ERR unknown command\n");
    }

    size_t rlen = strlen(resp);
    if (rlen > 0) (void)send(cfd, resp, rlen, MSG_NOSIGNAL);
    close(cfd);
}

/* ---------- Socket Setup ---------- */

static int setup_tcp_listen(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    set_nonblock(fd);

    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_ANY);
    sin.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0 || listen(fd, 8) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int setup_udp_socket(uint16_t port) {
    int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    setsockopt(fd, SOL_SOCKET, SO_BROADCAST, &one, sizeof(one));
    int rcv = 2 * 1024 * 1024, snd = 1024 * 1024;
    setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &snd, sizeof(snd));
    int tos = 0xB8; /* DSCP EF -> Wi-Fi WMM Voice priority queue (AC_VO) */
    setsockopt(fd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
    set_nonblock(fd);

    struct sockaddr_in sin = {0};
    sin.sin_family = AF_INET;
    sin.sin_addr.s_addr = htonl(INADDR_ANY);
    sin.sin_port = htons(port);
    if (bind(fd, (struct sockaddr *)&sin, sizeof(sin)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int setup_ipc_socket(const char *path) {
    unlink(path);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    set_nonblock(fd);

    struct sockaddr_un sun = {0};
    sun.sun_family = AF_UNIX;
    snprintf(sun.sun_path, sizeof(sun.sun_path), "%s", path);
    if (bind(fd, (struct sockaddr *)&sun, sizeof(sun)) < 0 || listen(fd, 16) < 0) {
        close(fd);
        return -1;
    }
    chmod(path, 0600);
    return fd;
}

int main(int argc, char **argv) {
    if (!noise_global_init()) {
        fprintf(stderr, "wllink-d: libsodium init failed\n");
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    Daemon d;
    memset(&d, 0, sizeof(d));
    d.running = true;
    d.port = WLLINK_DEFAULT_PORT;
    d.tcp_listen_fd = -1;
    d.udp_fd = -1;
    d.ipc_listen_fd = -1;
    d.hs.fd = -1;
    d.peer_fd = -1;
    d.peer_bat = -1;
    d.peer_caps = 0;
    d.rtt_ms = -1;
    load_shortcuts(&d);
    d.cam_params = (CamParams){
        .width = 1280, .height = 720, .fps = 30,
        .lens = 0, .torch = 0, .rotation = 1, .bitrate_kbps = 3500
    };
    pthread_mutex_init(&d.tcp_tx_mu, NULL);
    pthread_mutex_init(&d.udp_tx_mu, NULL);
    video_reasm_init(&d.vreasm);

    bool use_wayland = true;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            d.port = (uint16_t)atoi(argv[++i]);
        } else if (strcmp(argv[i], "--no-wayland") == 0) {
            use_wayland = false;
        }
    }

    const char *env_state = getenv("WLLINK_STATE_DIR");
    const char *home = getenv("HOME");
    if (env_state && env_state[0]) {
        snprintf(d.state_dir, sizeof(d.state_dir), "%s", env_state);
    } else {
        snprintf(d.state_dir, sizeof(d.state_dir), "%s/.local/state/wllink",
                 home ? home : "/tmp");
    }

    const char *env_sock = getenv("WLLINK_SOCK");
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (env_sock && env_sock[0]) {
        snprintf(d.sock_path, sizeof(d.sock_path), "%s", env_sock);
    } else if (rt && rt[0]) {
        snprintf(d.sock_path, sizeof(d.sock_path), "%s/wllink.sock", rt);
    } else {
        snprintf(d.sock_path, sizeof(d.sock_path), "/tmp/wllink-%u.sock", (unsigned)getuid());
    }

    if (gethostname(d.hostname, sizeof(d.hostname) - 1) != 0 || !d.hostname[0]) {
        snprintf(d.hostname, sizeof(d.hostname), "archlinux");
    }

    if (!load_or_create_identity(&d)) {
        fprintf(stderr, "wllink-d: failed to initialize identity in %s\n", d.state_dir);
        return 1;
    }
    load_peers(&d);

    d.tcp_rx = malloc(TCP_RX_CAP);
    d.tcp_tx = malloc(TCP_TX_CAP);
    d.tcp_tx_cap = TCP_TX_CAP;
    if (!d.tcp_rx || !d.tcp_tx) return 1;

    d.tcp_listen_fd = setup_tcp_listen(d.port);
    d.udp_fd = setup_udp_socket(d.port);
    d.ipc_listen_fd = setup_ipc_socket(d.sock_path);
    if (d.tcp_listen_fd < 0 || d.udp_fd < 0 || d.ipc_listen_fd < 0) {
        fprintf(stderr, "wllink-d: socket bind failed (port=%u, sock=%s): %s\n",
                (unsigned)d.port, d.sock_path, strerror(errno));
        return 1;
    }

    if (use_wayland) d.wl = wl_in_create(on_wl_clip, &d);
    d.files = files_create(on_file_send, &d);
    d.audio = audio_pw_create(on_audio_relay_pkt, &d);
    d.video = video_v4l_create();
    d.media = media_create(on_media_send, &d);

    while (d.running && !g_stop) {
        struct pollfd pfds[10];
        int nfds = 0;
        int idx_tcp_l = -1, idx_udp = -1, idx_ipc = -1, idx_hs = -1, idx_peer = -1, idx_wl = -1;
        int idx_mic_ev = -1, idx_cam_ev = -1, idx_relay_ev = -1, idx_media_bus = -1;

        idx_tcp_l = nfds;
        pfds[nfds++] = (struct pollfd){ .fd = d.tcp_listen_fd, .events = POLLIN };
        idx_udp = nfds;
        pfds[nfds++] = (struct pollfd){ .fd = d.udp_fd, .events = POLLIN };
        idx_ipc = nfds;
        pfds[nfds++] = (struct pollfd){ .fd = d.ipc_listen_fd, .events = POLLIN };

        if (d.hs.fd >= 0) {
            idx_hs = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = d.hs.fd, .events = POLLIN };
        }
        if (d.peer_fd >= 0) {
            idx_peer = nfds;
            short ev = POLLIN;
            pthread_mutex_lock(&d.tcp_tx_mu);
            if (d.tcp_tx_len > 0) ev |= POLLOUT;
            pthread_mutex_unlock(&d.tcp_tx_mu);
            pfds[nfds++] = (struct pollfd){ .fd = d.peer_fd, .events = ev };
        }
        if (d.audio && audio_pw_mic_event_fd(d.audio) >= 0) {
            idx_mic_ev = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = audio_pw_mic_event_fd(d.audio), .events = POLLIN };
        }
        if (d.audio && audio_pw_relay_event_fd(d.audio) >= 0) {
            idx_relay_ev = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = audio_pw_relay_event_fd(d.audio), .events = POLLIN };
        }
        if (d.video && video_v4l_event_fd(d.video) >= 0) {
            idx_cam_ev = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = video_v4l_event_fd(d.video), .events = POLLPRI };
        }
        if (d.media && media_get_bus_fd(d.media) >= 0) {
            idx_media_bus = nfds;
            pfds[nfds++] = (struct pollfd){ .fd = media_get_bus_fd(d.media), .events = POLLIN };
        }
        bool wl_armed = false;
        if (d.wl && wl_in_get_fd(d.wl) >= 0) {
            if (wl_in_prepare_read(d.wl)) {
                wl_armed = true;
                idx_wl = nfds;
                pfds[nfds++] = (struct pollfd){ .fd = wl_in_get_fd(d.wl), .events = POLLIN };
            } else {
                wl_in_destroy(d.wl);
                d.wl = NULL;
            }
        }

        /* True zero-CPU idle: infinite sleep when disconnected & not pairing, exact deadline when connected! */
        int timeout_ms = -1;
        double now_t = now_ms();
        if (d.peer_fd >= 0 && files_has_pending_tx(d.files)) {
            pthread_mutex_lock(&d.tcp_tx_mu);
            size_t q_tx = d.tcp_tx_len;
            pthread_mutex_unlock(&d.tcp_tx_mu);
            timeout_ms = (q_tx == 0) ? 0 : 25;
        } else {
            double earliest = -1.0;
            if (d.mic_idle_deadline_ms > 0.0 && (earliest < 0.0 || d.mic_idle_deadline_ms < earliest))
                earliest = d.mic_idle_deadline_ms;
            if (d.cam_idle_deadline_ms > 0.0 && (earliest < 0.0 || d.cam_idle_deadline_ms < earliest))
                earliest = d.cam_idle_deadline_ms;
            if (d.relay_idle_deadline_ms > 0.0 && (earliest < 0.0 || d.relay_idle_deadline_ms < earliest))
                earliest = d.relay_idle_deadline_ms;
            if (d.pw_recover_at_ms > 0.0 && (earliest < 0.0 || d.pw_recover_at_ms < earliest))
                earliest = d.pw_recover_at_ms;
            if (d.hs.fd >= 0) {
                double dl = d.hs.opened_ms + 5000.0;
                if (earliest < 0.0 || dl < earliest) earliest = dl;
            }
            if (d.pairing) {
                double dl = d.last_beacon_ms + BEACON_INTERVAL_MS;
                if (d.pair_until_ms < dl) dl = d.pair_until_ms;
                if (earliest < 0.0 || dl < earliest) earliest = dl;
            }
            if (d.peer_fd >= 0) {
                double dl = d.last_ping_ms + PING_INTERVAL_MS;
                double to = d.last_rx_ms + PEER_TIMEOUT_MS;
                if (to < dl) dl = to;
                if (earliest < 0.0 || dl < earliest) earliest = dl;
                if (d.media && media_watching(d.media)) {
                    double ml = now_t + 300.0;
                    if (ml < earliest) earliest = ml;
                }
            }
            if (earliest >= 0.0) {
                double rem = earliest - now_t;
                timeout_ms = (rem <= 1.0) ? 1 : (int)rem;
            }
        }

        int pr = poll(pfds, (nfds_t)nfds, timeout_ms);
        if (pr < 0) {
            if (wl_armed) wl_in_cancel_read(d.wl);
            if (errno == EINTR) continue;
            break;
        }

        if (wl_armed) {
            if (pfds[idx_wl].revents & (POLLIN | POLLHUP | POLLERR)) {
                if (!wl_in_read_events(d.wl)) {
                    wl_in_destroy(d.wl);
                    d.wl = NULL;
                }
            } else {
                wl_in_cancel_read(d.wl);
            }
        }

        /* Reap any short-lived helper child (notify-send / exited wllink-cam) */
        for (;;) {
            pid_t rp = waitpid(-1, NULL, WNOHANG);
            if (rp <= 0) break;
            if (d.video) video_v4l_on_child_exit(d.video, rp);
        }

        if (idx_mic_ev >= 0 && (pfds[idx_mic_ev].revents & POLLIN)) {
            uint64_t ev_cnt = 0;
            ssize_t r = read(audio_pw_mic_event_fd(d.audio), &ev_cnt, sizeof(ev_cnt));
            (void)r;
            if (audio_pw_needs_recover(d.audio)) {
                if (audio_pw_recover(d.audio)) {
                    d.pw_recover_at_ms = 0.0;
                } else {
                    d.pw_recover_at_ms = now_ms() + 400.0;
                }
            }
            if (d.peer_fd >= 0 && audio_pw_mic_active(d.audio)) {
                bool active = audio_pw_mic_has_consumer(d.audio);
                d.mic_want_active = active;
                if (active) {
                    d.mic_idle_deadline_ms = 0.0;
                    if (!d.mic_demand_sent) {
                        d.mic_demand_sent = true;
                        send_ctrl_stream_demand(&d, STREAM_MIC, true);
                    }
                } else if (d.mic_demand_sent) {
                    d.mic_idle_deadline_ms = now_ms() + MIC_IDLE_GRACE_MS;
                }
            }
        }

        if (idx_relay_ev >= 0 && (pfds[idx_relay_ev].revents & POLLIN)) {
            uint64_t ev_cnt = 0;
            ssize_t r = read(audio_pw_relay_event_fd(d.audio), &ev_cnt, sizeof(ev_cnt));
            (void)r;
            if (d.peer_fd >= 0 && audio_pw_relay_active(d.audio)) {
                bool active = audio_pw_relay_has_audio(d.audio);
                d.relay_want_active = active;
                if (active) {
                    d.relay_idle_deadline_ms = 0.0;
                    if (!d.relay_demand_sent) {
                        d.relay_demand_sent = true;
                        send_ctrl_stream_demand(&d, STREAM_AUDIO_RELAY, true);
                    }
                } else if (d.relay_demand_sent) {
                    d.relay_idle_deadline_ms = now_ms() + RELAY_IDLE_GRACE_MS;
                }
            }
        }

        if (idx_cam_ev >= 0 && (pfds[idx_cam_ev].revents & (POLLPRI | POLLHUP | POLLERR))) {
            int u = video_v4l_poll_usage(d.video);
            if (u >= 0 && d.peer_fd >= 0 && video_v4l_active(d.video)) {
                bool active = (u > 0);
                d.cam_want_active = active;
                if (active) {
                    d.cam_idle_deadline_ms = 0.0;
                    video_v4l_wake_worker(d.video);
                    if (!d.cam_demand_sent) {
                        d.cam_demand_sent = true;
                        d.cam_awaiting_idr = true;
                        video_reasm_free(&d.vreasm);
                        video_reasm_init(&d.vreasm);
                        send_ctrl_stream_demand(&d, STREAM_CAM, true);
                    } else {
                        d.cam_awaiting_idr = true;
                        send_cam_pli(&d);
                    }
                } else if (d.cam_demand_sent) {
                    d.cam_idle_deadline_ms = now_ms() + CAM_IDLE_GRACE_MS;
                }
            }
        }

        if (idx_media_bus >= 0 && (pfds[idx_media_bus].revents & (POLLIN | POLLHUP | POLLERR))) {
            media_on_bus_event(d.media);
        }

        if (idx_ipc >= 0 && (pfds[idx_ipc].revents & POLLIN)) {
            for (;;) {
                int cfd = accept4(d.ipc_listen_fd, NULL, NULL, SOCK_CLOEXEC);
                if (cfd < 0) break;
                handle_ipc_client(&d, cfd);
            }
        }

        if (idx_tcp_l >= 0 && (pfds[idx_tcp_l].revents & POLLIN)) {
            for (;;) {
                struct sockaddr_in addr = {0};
                socklen_t al = sizeof(addr);
                int cfd = accept4(d.tcp_listen_fd, (struct sockaddr *)&addr, &al,
                                  SOCK_NONBLOCK | SOCK_CLOEXEC);
                if (cfd < 0) break;
                int one = 1, keepidle = 10, keepintvl = 3, keepcnt = 3, uto = 15000, tos = 0xB8;
                setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
                setsockopt(cfd, IPPROTO_IP, IP_TOS, &tos, sizeof(tos));
                setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof(one));
                setsockopt(cfd, IPPROTO_TCP, TCP_KEEPIDLE, &keepidle, sizeof(keepidle));
                setsockopt(cfd, IPPROTO_TCP, TCP_KEEPINTVL, &keepintvl, sizeof(keepintvl));
                setsockopt(cfd, IPPROTO_TCP, TCP_KEEPCNT, &keepcnt, sizeof(keepcnt));
                setsockopt(cfd, IPPROTO_TCP, TCP_USER_TIMEOUT, &uto, sizeof(uto));
                close_pending_hs(&d);
                d.hs.fd = cfd;
                d.hs.addr = addr;
                d.hs.opened_ms = now_ms();
            }
        }

        if (idx_hs >= 0 && (pfds[idx_hs].revents & (POLLIN | POLLHUP | POLLERR))) {
            handle_pending_hs_read(&d);
        }

        if (idx_udp >= 0 && (pfds[idx_udp].revents & POLLIN)) {
            handle_udp_read(&d);
        }

        if (idx_peer >= 0 && d.peer_fd >= 0) {
            if (pfds[idx_peer].revents & POLLOUT) flush_tcp_tx(&d);
            if (pfds[idx_peer].revents & (POLLIN | POLLHUP | POLLERR)) handle_peer_tcp_read(&d);
        }

        /* Pump outgoing file transfer chunks at full wire speed with TCP TX backpressure */
        if (d.peer_fd >= 0 && files_has_pending_tx(d.files)) {
            for (int burst = 0; burst < 4 && d.peer_fd >= 0 && files_has_pending_tx(d.files); burst++) {
                pthread_mutex_lock(&d.tcp_tx_mu);
                size_t queued = d.tcp_tx_len;
                pthread_mutex_unlock(&d.tcp_tx_mu);
                if (queued >= 131072U) break;
                files_pump_tx(d.files);
            }
        }

        /* Timers */
        if (d.media && media_watching(d.media)) media_tick(d.media);
        double t = now_ms();
        if (d.mic_idle_deadline_ms > 0.0 && t >= d.mic_idle_deadline_ms) {
            d.mic_idle_deadline_ms = 0.0;
            if (!d.mic_want_active && d.mic_demand_sent) {
                d.mic_demand_sent = false;
                send_ctrl_stream_demand(&d, STREAM_MIC, false);
            }
        }
        if (d.cam_idle_deadline_ms > 0.0 && t >= d.cam_idle_deadline_ms) {
            d.cam_idle_deadline_ms = 0.0;
            if (!d.cam_want_active && d.cam_demand_sent) {
                d.cam_demand_sent = false;
                send_ctrl_stream_demand(&d, STREAM_CAM, false);
                video_v4l_sleep_worker(d.video);
            }
        }
        if (d.relay_idle_deadline_ms > 0.0 && t >= d.relay_idle_deadline_ms) {
            d.relay_idle_deadline_ms = 0.0;
            if (!d.relay_want_active && d.relay_demand_sent) {
                d.relay_demand_sent = false;
                send_ctrl_stream_demand(&d, STREAM_AUDIO_RELAY, false);
            }
        }
        if (d.pw_recover_at_ms > 0.0 && t >= d.pw_recover_at_ms) {
            if (audio_pw_recover(d.audio)) {
                d.pw_recover_at_ms = 0.0;
            } else {
                d.pw_recover_at_ms = t + 400.0;
            }
        }
        if (d.hs.fd >= 0 && t - d.hs.opened_ms > 5000.0) {
            close_pending_hs(&d);
        }
        if (d.pairing) {
            if (t >= d.pair_until_ms) {
                d.pairing = false;
                memset(d.pair_pin, 0, sizeof(d.pair_pin));
            } else if (t - d.last_beacon_ms >= BEACON_INTERVAL_MS) {
                d.last_beacon_ms = t;
                struct sockaddr_in bcast = {0};
                bcast.sin_family = AF_INET;
                bcast.sin_port = htons(d.port);
                bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
                send_beacon_to(&d, &bcast);
            }
        }
        if (d.peer_fd >= 0) {
            if (t - d.last_rx_ms >= PEER_TIMEOUT_MS) {
                disconnect_peer(&d, true);
            } else if (t - d.last_ping_ms >= PING_INTERVAL_MS) {
                d.last_ping_ms = t;
                struct timespec ts;
                clock_gettime(CLOCK_MONOTONIC, &ts);
                uint64_t us = (uint64_t)ts.tv_sec * 1000000ULL + (uint64_t)(ts.tv_nsec / 1000);
                uint8_t ping[9];
                ping[0] = CTRL_PING;
                wl_put_u64(ping + 1, us);
                send_reliable(&d, CH_CONTROL, 0, ping, sizeof(ping));
            }
        }
    }

    disconnect_peer(&d, false);
    close_pending_hs(&d);
    if (d.tcp_listen_fd >= 0) close(d.tcp_listen_fd);
    if (d.udp_fd >= 0) close(d.udp_fd);
    if (d.ipc_listen_fd >= 0) close(d.ipc_listen_fd);
    unlink(d.sock_path);

    if (d.wl) wl_in_destroy(d.wl);
    if (d.files) files_destroy(d.files);
    if (d.media) media_destroy(d.media);
    if (d.audio) audio_pw_destroy(d.audio);
    if (d.video) video_v4l_destroy(d.video);
    video_reasm_free(&d.vreasm);
    reset_clip_rx(&d);
    free(d.tcp_rx);
    free(d.tcp_tx);
    sodium_memzero(&d.id, sizeof(d.id));
    pthread_mutex_destroy(&d.tcp_tx_mu);
    pthread_mutex_destroy(&d.udp_tx_mu);
    return 0;
}

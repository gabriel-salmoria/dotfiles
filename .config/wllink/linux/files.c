#define _GNU_SOURCE
#include "files.h"
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_TX_QUEUE  128
#define FILE_CHUNK_SZ 32768U

typedef struct {
    bool active;
    uint32_t id;
    uint64_t total_size;
    uint64_t received;
    FILE *fp;
    char tmp_path[PATH_MAX];
    char final_path[PATH_MAX];
    char display_name[256];
    crypto_hash_sha256_state sha;
} RxXfer;

typedef struct {
    bool active;
    bool accepted;
    uint32_t id;
    uint64_t total_size;
    uint64_t sent;
    FILE *fp;
    char path[PATH_MAX];
    crypto_hash_sha256_state sha;
} TxXfer;

struct FileMgr {
    FileSendPktCb send_cb;
    void *ud;

    uint32_t next_id;
    RxXfer rx;
    TxXfer tx;
    char tx_queue[MAX_TX_QUEUE][PATH_MAX];
    int tx_q_count;
};

static void sanitize_basename(const char *raw, char *out, size_t out_sz) {
    const char *base = strrchr(raw, '/');
    base = base ? base + 1 : raw;
    const char *bs = strrchr(base, '\\');
    if (bs) base = bs + 1;
    size_t w = 0;
    for (size_t i = 0; base[i] && w + 1 < out_sz; i++) {
        unsigned char c = (unsigned char)base[i];
        if (c < 0x20 || c == '/' || c == '\\') continue;
        out[w++] = (char)c;
    }
    if (w == 0 || (w == 1 && out[0] == '.') || (w == 2 && out[0] == '.' && out[1] == '.')) {
        snprintf(out, out_sz, "received_file");
    } else {
        out[w] = '\0';
    }
}

static void pick_unique_download_path(const char *name, char *out, size_t out_sz) {
    const char *home = getenv("HOME");
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%.3800s/Downloads", home ? home : "/tmp");
    mkdir(dir, 0755);

    snprintf(out, out_sz, "%.3700s/%.240s", dir, name);
    struct stat st;
    if (stat(out, &st) != 0) return;

    const char *dot = strrchr(name, '.');
    char stem[256] = {0}, ext[64] = {0};
    if (dot && dot != name) {
        size_t sl = (size_t)(dot - name);
        if (sl >= sizeof(stem)) sl = sizeof(stem) - 1;
        memcpy(stem, name, sl);
        snprintf(ext, sizeof(ext), "%.63s", dot);
    } else {
        snprintf(stem, sizeof(stem), "%.240s", name);
    }
    for (int n = 1; n < 9999; n++) {
        snprintf(out, out_sz, "%.3600s/%.200s (%d)%.63s", dir, stem, n, ext);
        if (stat(out, &st) != 0) return;
    }
}

static void notify_xfer(const char *title, const char *name) {
    pid_t p = fork();
    if (p == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 != 0) _exit(0);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
        execlp("notify-send", "notify-send", "-a", "wllink", "-i", "folder-download",
               "-t", "3000", "--", title, name, (char *)NULL);
        _exit(127);
    }
    if (p > 0) waitpid(p, NULL, 0);
}

static void notify_received(const char *name, const char *path) {
    (void)path;
    notify_xfer("Received from Phone", name);
}

static void rx_close(RxXfer *rx, bool unlink_tmp) {
    if (rx->fp) { fclose(rx->fp); rx->fp = NULL; }
    if (unlink_tmp && rx->tmp_path[0]) unlink(rx->tmp_path);
    memset(rx, 0, sizeof(*rx));
}

static void tx_close(TxXfer *tx) {
    if (tx->fp) { fclose(tx->fp); tx->fp = NULL; }
    memset(tx, 0, sizeof(*tx));
}

static void start_next_tx(FileMgr *fm) {
    if (fm->tx.active || fm->tx_q_count <= 0) return;
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s", fm->tx_queue[0]);
    memmove(&fm->tx_queue[0], &fm->tx_queue[1], (size_t)(fm->tx_q_count - 1) * sizeof(fm->tx_queue[0]));
    fm->tx_q_count--;

    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {
        start_next_tx(fm);
        return;
    }
    FILE *fp = fopen(path, "rb");
    if (!fp) { start_next_tx(fm); return; }

    fm->tx.active = true;
    fm->tx.accepted = false;
    fm->tx.id = ++fm->next_id;
    fm->tx.total_size = (uint64_t)st.st_size;
    fm->tx.sent = 0;
    fm->tx.fp = fp;
    snprintf(fm->tx.path, sizeof(fm->tx.path), "%s", path);
    crypto_hash_sha256_init(&fm->tx.sha);

    char base[256];
    sanitize_basename(path, base, sizeof(base));
    size_t nlen = strlen(base);

    uint8_t pkt[1 + 4 + 8 + 2 + 256];
    pkt[0] = FILE_OFFER;
    wl_put_u32(pkt + 1, fm->tx.id);
    wl_put_u64(pkt + 5, fm->tx.total_size);
    wl_put_u16(pkt + 13, (uint16_t)nlen);
    memcpy(pkt + 15, base, nlen);
    if (!fm->send_cb || !fm->send_cb(fm->ud, pkt, 15 + nlen)) {
        tx_close(&fm->tx);
    }
}

FileMgr *files_create(FileSendPktCb send_cb, void *ud) {
    FileMgr *fm = calloc(1, sizeof(*fm));
    if (!fm) return NULL;
    fm->send_cb = send_cb;
    fm->ud = ud;
    return fm;
}

void files_destroy(FileMgr *fm) {
    if (!fm) return;
    files_reset(fm);
    free(fm);
}

void files_reset(FileMgr *fm) {
    if (!fm) return;
    rx_close(&fm->rx, true);
    tx_close(&fm->tx);
    fm->tx_q_count = 0;
}

bool files_queue_send(FileMgr *fm, const char *local_path) {
    if (!fm || !local_path || !*local_path || fm->tx_q_count >= MAX_TX_QUEUE) return false;
    snprintf(fm->tx_queue[fm->tx_q_count++], PATH_MAX, "%s", local_path);
    if (!fm->tx.active) start_next_tx(fm);
    return true;
}

bool files_has_pending_tx(const FileMgr *fm) {
    return fm && fm->tx.active && fm->tx.accepted;
}

void files_pump_tx(FileMgr *fm) {
    if (!fm || !fm->tx.active || !fm->tx.accepted || !fm->tx.fp) return;

    uint8_t pkt[1 + 4 + 8 + FILE_CHUNK_SZ];
    size_t nr = fread(pkt + 13, 1, FILE_CHUNK_SZ, fm->tx.fp);
    if (nr > 0) {
        crypto_hash_sha256_update(&fm->tx.sha, pkt + 13, nr);
        pkt[0] = FILE_CHUNK;
        wl_put_u32(pkt + 1, fm->tx.id);
        wl_put_u64(pkt + 5, fm->tx.sent);
        fm->tx.sent += nr;
        if (!fm->send_cb || !fm->send_cb(fm->ud, pkt, 13 + nr)) {
            tx_close(&fm->tx);
            return;
        }
        return;
    }

    /* EOF -> send FILE_DONE with SHA-256 */
    uint8_t done[1 + 4 + 32];
    done[0] = FILE_DONE;
    wl_put_u32(done + 1, fm->tx.id);
    crypto_hash_sha256_final(&fm->tx.sha, done + 5);
    char base[256];
    sanitize_basename(fm->tx.path, base, sizeof(base));
    if (fm->send_cb && fm->send_cb(fm->ud, done, sizeof(done))) {
        notify_xfer("Sent to Phone", base);
    }
    tx_close(&fm->tx);
    start_next_tx(fm);
}

void files_on_packet(FileMgr *fm, const uint8_t *pkt, size_t len) {
    if (!fm || !pkt || len < 5) return;
    uint8_t op = pkt[0];
    uint32_t id = wl_get_u32(pkt + 1);

    if (op == FILE_OFFER && len >= 15) {
        rx_close(&fm->rx, true);
        uint64_t total = wl_get_u64(pkt + 5);
        uint16_t nlen = wl_get_u16(pkt + 13);
        if (15U + nlen > len || nlen == 0 || nlen > 250) return;
        char raw_name[256];
        memcpy(raw_name, pkt + 15, nlen);
        raw_name[nlen] = '\0';

        sanitize_basename(raw_name, fm->rx.display_name, sizeof(fm->rx.display_name));
        pick_unique_download_path(fm->rx.display_name, fm->rx.final_path, sizeof(fm->rx.final_path));
        snprintf(fm->rx.tmp_path, sizeof(fm->rx.tmp_path), "%.4050s.wllink.part", fm->rx.final_path);

        fm->rx.fp = fopen(fm->rx.tmp_path, "wb");
        if (!fm->rx.fp) { rx_close(&fm->rx, false); return; }
        fm->rx.active = true;
        fm->rx.id = id;
        fm->rx.total_size = total;
        fm->rx.received = 0;
        crypto_hash_sha256_init(&fm->rx.sha);

        uint8_t acc[5];
        acc[0] = FILE_ACCEPT;
        wl_put_u32(acc + 1, id);
        if (fm->send_cb) fm->send_cb(fm->ud, acc, sizeof(acc));
    } else if (op == FILE_ACCEPT) {
        if (fm->tx.active && fm->tx.id == id) fm->tx.accepted = true;
    } else if (op == FILE_CHUNK && len >= 13) {
        if (!fm->rx.active || fm->rx.id != id || !fm->rx.fp) return;
        uint64_t off = wl_get_u64(pkt + 5);
        size_t dlen = len - 13;
        if (off != fm->rx.received) { rx_close(&fm->rx, true); return; }
        if (dlen > 0) {
            if (fwrite(pkt + 13, 1, dlen, fm->rx.fp) != dlen) {
                rx_close(&fm->rx, true);
                return;
            }
            crypto_hash_sha256_update(&fm->rx.sha, pkt + 13, dlen);
            fm->rx.received += dlen;
        }
    } else if (op == FILE_DONE && len >= 37) {
        if (!fm->rx.active || fm->rx.id != id || !fm->rx.fp) return;
        uint8_t digest[32];
        crypto_hash_sha256_final(&fm->rx.sha, digest);
        fclose(fm->rx.fp);
        fm->rx.fp = NULL;
        if (sodium_memcmp(digest, pkt + 5, 32) == 0 &&
            rename(fm->rx.tmp_path, fm->rx.final_path) == 0) {
            notify_received(fm->rx.display_name, fm->rx.final_path);
            rx_close(&fm->rx, false);
        } else {
            rx_close(&fm->rx, true);
        }
    } else if (op == FILE_CANCEL) {
        if (fm->rx.active && fm->rx.id == id) rx_close(&fm->rx, true);
        if (fm->tx.active && fm->tx.id == id) { tx_close(&fm->tx); start_next_tx(fm); }
    }
}

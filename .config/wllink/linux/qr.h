#ifndef WLLINK_QR_H
#define WLLINK_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Zero-dependency ISO 18004 QR Code encoder (Byte mode, ECC-L, Versions 1..8, up to 192 bytes) */
#define QR_MAX_SIZE 49 /* Version 8 = 49x49 modules */

typedef struct {
    int size; /* 21..49 */
    uint8_t modules[QR_MAX_SIZE * QR_MAX_SIZE]; /* 1 = dark, 0 = light */
} QrCode;

bool qr_encode_text(const char *text, QrCode *out);
static inline bool qr_get(const QrCode *qr, int x, int y) {
    if (!qr || x < 0 || y < 0 || x >= qr->size || y >= qr->size) return false;
    return qr->modules[y * qr->size + x] != 0;
}

#endif

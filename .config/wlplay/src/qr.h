#ifndef WLPLAY_QR_H
#define WLPLAY_QR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define QR_MAX_SIZE 49

typedef struct {
    int size;
    uint8_t modules[QR_MAX_SIZE * QR_MAX_SIZE];
} QrCode;

bool qr_encode_text(const char *text, QrCode *out);

static inline bool qr_get(const QrCode *qr, int x, int y) {
    if (!qr || x < 0 || y < 0 || x >= qr->size || y >= qr->size) return false;
    return qr->modules[y * qr->size + x] != 0;
}

#endif

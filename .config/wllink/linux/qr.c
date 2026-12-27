/*
 * Zero-dependency ISO/IEC 18004 QR Code Encoder (Byte mode, Error Correction Level L, Versions 1-8).
 * Handles payloads up to 192 UTF-8 bytes (our pairing URI is ~78 bytes -> Version 4, 33x33 modules).
 */
#include "qr.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    int ver;
    int size;
    int total_codewords;
    int ec_per_block;
    int blocks_g1;
    int data_g1;
    int blocks_g2;
    int data_g2;
    int align_pos; /* single inner alignment coord for V2..V6, or 2nd pos for V7..V8 */
} QrVerSpec;

/* ISO 18004 Table 9 — ECC Level L, Versions 1..8 */
static const QrVerSpec VER_SPECS[8] = {
    { 1, 21,  26,  7, 1, 19, 0,  0,  0 },
    { 2, 25,  44, 10, 1, 34, 0,  0, 18 },
    { 3, 29,  70, 15, 1, 55, 0,  0, 22 },
    { 4, 33, 100, 20, 1, 80, 0,  0, 26 },
    { 5, 37, 134, 26, 1, 108, 0, 0, 30 },
    { 6, 41, 172, 18, 2, 68, 0,  0, 34 },
    { 7, 45, 196, 20, 2, 78, 0,  0, 22 }, /* align: 6, 22, 38 */
    { 8, 49, 242, 24, 2, 97, 0,  0, 24 }, /* align: 6, 24, 42 */
};

static uint8_t gf_mul(uint8_t x, uint8_t y) {
    uint8_t r = 0;
    for (int i = 7; i >= 0; i--) {
        r = (uint8_t)((r << 1) ^ ((r >> 7) * 0x11d));
        r ^= (uint8_t)(((y >> i) & 1U) * x);
    }
    return r;
}

static void rs_compute(const uint8_t *data, int data_len, int ec_len, uint8_t *ec_out) {
    uint8_t gen[32] = {0};
    gen[ec_len - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < ec_len; i++) {
        for (int j = 0; j < ec_len; j++) {
            gen[j] = gf_mul(gen[j], root);
            if (j + 1 < ec_len) gen[j] ^= gen[j + 1];
        }
        root = gf_mul(root, 0x02);
    }

    memset(ec_out, 0, (size_t)ec_len);
    for (int i = 0; i < data_len; i++) {
        uint8_t factor = data[i] ^ ec_out[0];
        memmove(ec_out, ec_out + 1, (size_t)(ec_len - 1));
        ec_out[ec_len - 1] = 0;
        for (int j = 0; j < ec_len; j++) ec_out[j] ^= gf_mul(gen[j], factor);
    }
}

static void set_fn(QrCode *qr, uint8_t *is_fn, int x, int y, bool dark) {
    if (x < 0 || y < 0 || x >= qr->size || y >= qr->size) return;
    qr->modules[y * qr->size + x] = dark ? 1 : 0;
    is_fn[y * qr->size + x] = 1;
}

static void draw_finder(QrCode *qr, uint8_t *is_fn, int cx, int cy) {
    for (int dy = -4; dy <= 4; dy++) {
        for (int dx = -4; dx <= 4; dx++) {
            int adx = abs(dx), ady = abs(dy);
            int d = adx > ady ? adx : ady;
            bool dark = (d != 2 && d != 4);
            set_fn(qr, is_fn, cx + dx, cy + dy, dark);
        }
    }
}

static void draw_align(QrCode *qr, uint8_t *is_fn, int cx, int cy) {
    for (int dy = -2; dy <= 2; dy++) {
        for (int dx = -2; dx <= 2; dx++) {
            int adx = abs(dx), ady = abs(dy);
            int d = adx > ady ? adx : ady;
            set_fn(qr, is_fn, cx + dx, cy + dy, d != 1);
        }
    }
}

static void draw_format_bits(QrCode *qr, uint8_t *is_fn, int mask) {
    /* ECC Level L = 01 */
    uint32_t data = (1U << 3) | (uint32_t)(mask & 7);
    uint32_t rem = data;
    for (int i = 0; i < 10; i++) rem = (rem << 1) ^ ((rem >> 9) * 0x537U);
    uint32_t bits = ((data << 10) | rem) ^ 0x5412U;

    int sz = qr->size;
    for (int i = 0; i <= 5; i++) set_fn(qr, is_fn, 8, i, ((bits >> i) & 1U) != 0);
    set_fn(qr, is_fn, 8, 7, ((bits >> 6) & 1U) != 0);
    set_fn(qr, is_fn, 8, 8, ((bits >> 7) & 1U) != 0);
    set_fn(qr, is_fn, 7, 8, ((bits >> 8) & 1U) != 0);
    for (int i = 9; i < 15; i++) set_fn(qr, is_fn, 14 - i, 8, ((bits >> i) & 1U) != 0);

    for (int i = 0; i < 8; i++) set_fn(qr, is_fn, sz - 1 - i, 8, ((bits >> i) & 1U) != 0);
    for (int i = 8; i < 15; i++) set_fn(qr, is_fn, 8, sz - 15 + i, ((bits >> i) & 1U) != 0);
    set_fn(qr, is_fn, 8, sz - 8, true); /* dark module */
}

static void draw_version_bits(QrCode *qr, uint8_t *is_fn, int ver) {
    if (ver < 7) return;
    uint32_t rem = (uint32_t)ver;
    for (int i = 0; i < 12; i++) rem = (rem << 1) ^ ((rem >> 11) * 0x1F25U);
    uint32_t bits = ((uint32_t)ver << 12) | rem;
    int sz = qr->size;
    for (int i = 0; i < 18; i++) {
        bool dark = ((bits >> i) & 1U) != 0;
        int a = sz - 11 + (i % 3);
        int b = i / 3;
        set_fn(qr, is_fn, a, b, dark);
        set_fn(qr, is_fn, b, a, dark);
    }
}

static bool mask_bit(int mask, int x, int y) {
    switch (mask) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return (((y / 2) + (x / 3)) % 2) == 0;
    case 5: return (((x * y) % 2) + ((x * y) % 3)) == 0;
    case 6: return ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0;
    default: return ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0;
    }
}

static int penalty_score(const QrCode *qr) {
    int sz = qr->size, score = 0;
    for (int y = 0; y < sz; y++) {
        int run = 1;
        for (int x = 1; x < sz; x++) {
            if (qr->modules[y * sz + x] == qr->modules[y * sz + x - 1]) {
                run++;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else run = 1;
        }
    }
    for (int x = 0; x < sz; x++) {
        int run = 1;
        for (int y = 1; y < sz; y++) {
            if (qr->modules[y * sz + x] == qr->modules[(y - 1) * sz + x]) {
                run++;
                if (run == 5) score += 3;
                else if (run > 5) score += 1;
            } else run = 1;
        }
    }
    for (int y = 0; y < sz - 1; y++) {
        for (int x = 0; x < sz - 1; x++) {
            uint8_t c = qr->modules[y * sz + x];
            if (c == qr->modules[y * sz + x + 1] &&
                c == qr->modules[(y + 1) * sz + x] &&
                c == qr->modules[(y + 1) * sz + x + 1]) score += 3;
        }
    }
    return score;
}

static void append_bits(uint8_t *buf, int *bit_pos, uint32_t val, int nbits) {
    for (int i = nbits - 1; i >= 0; i--) {
        if ((val >> i) & 1U) buf[*bit_pos / 8] |= (uint8_t)(1U << (7 - (*bit_pos % 8)));
        (*bit_pos)++;
    }
}

bool qr_encode_text(const char *text, QrCode *out) {
    if (!text || !out) return false;
    size_t len = strlen(text);
    const QrVerSpec *sp = NULL;
    for (int i = 0; i < 8; i++) {
        int data_cap = VER_SPECS[i].blocks_g1 * VER_SPECS[i].data_g1 +
                       VER_SPECS[i].blocks_g2 * VER_SPECS[i].data_g2;
        /* Byte mode header = 4 mode bits + 8 count bits = 12 bits (+ 4 terminator) */
        if ((int)len * 8 + 12 <= data_cap * 8) { sp = &VER_SPECS[i]; break; }
    }
    if (!sp) return false;

    int total_data = sp->blocks_g1 * sp->data_g1 + sp->blocks_g2 * sp->data_g2;
    uint8_t data_cw[256] = {0};
    int bp = 0;
    append_bits(data_cw, &bp, 0x4U, 4);        /* Byte mode */
    append_bits(data_cw, &bp, (uint32_t)len, 8);
    for (size_t i = 0; i < len; i++) append_bits(data_cw, &bp, (uint8_t)text[i], 8);
    int term = total_data * 8 - bp;
    if (term > 4) term = 4;
    if (term > 0) append_bits(data_cw, &bp, 0, term);
    while (bp % 8 != 0) append_bits(data_cw, &bp, 0, 1);
    int pad_idx = 0;
    while (bp / 8 < total_data) {
        append_bits(data_cw, &bp, (pad_idx++ & 1) ? 0x11U : 0xECU, 8);
    }

    /* Split into RS blocks & interleave */
    int nb = sp->blocks_g1;
    uint8_t ec_blocks[4][32];
    for (int b = 0; b < nb; b++) {
        rs_compute(data_cw + b * sp->data_g1, sp->data_g1, sp->ec_per_block, ec_blocks[b]);
    }
    uint8_t final_cw[300];
    int fi = 0;
    for (int i = 0; i < sp->data_g1; i++) {
        for (int b = 0; b < nb; b++) final_cw[fi++] = data_cw[b * sp->data_g1 + i];
    }
    for (int i = 0; i < sp->ec_per_block; i++) {
        for (int b = 0; b < nb; b++) final_cw[fi++] = ec_blocks[b][i];
    }

    /* Draw function patterns */
    QrCode base;
    memset(&base, 0, sizeof(base));
    base.size = sp->size;
    uint8_t is_fn[QR_MAX_SIZE * QR_MAX_SIZE] = {0};

    for (int i = 0; i < sp->size; i++) {
        set_fn(&base, is_fn, 6, i, (i % 2) == 0);
        set_fn(&base, is_fn, i, 6, (i % 2) == 0);
    }
    draw_finder(&base, is_fn, 3, 3);
    draw_finder(&base, is_fn, sp->size - 4, 3);
    draw_finder(&base, is_fn, 3, sp->size - 4);

    if (sp->ver >= 2 && sp->ver <= 6) {
        draw_align(&base, is_fn, sp->align_pos, sp->align_pos);
    } else if (sp->ver >= 7) {
        int coords[3] = { 6, sp->align_pos, sp->size - 7 };
        for (int a = 0; a < 3; a++) {
            for (int b = 0; b < 3; b++) {
                if ((a == 0 && b == 0) || (a == 0 && b == 2) || (a == 2 && b == 0)) continue;
                draw_align(&base, is_fn, coords[a], coords[b]);
            }
        }
    }
    draw_format_bits(&base, is_fn, 0);
    draw_version_bits(&base, is_fn, sp->ver);

    /* Place codewords in standard zigzag */
    int bit_i = 0, total_bits = fi * 8;
    for (int right = sp->size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        bool upward = (((right + 1) & 2) == 0);
        for (int vert = 0; vert < sp->size; vert++) {
            int y = upward ? (sp->size - 1 - vert) : vert;
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                if (is_fn[y * sp->size + x]) continue;
                bool dark = false;
                if (bit_i < total_bits) {
                    dark = ((final_cw[bit_i / 8] >> (7 - (bit_i % 8))) & 1U) != 0;
                    bit_i++;
                }
                base.modules[y * sp->size + x] = dark ? 1 : 0;
            }
        }
    }

    /* Pick lowest-penalty mask 0..7 */
    int best_score = 1000000000;
    QrCode best = base;
    for (int m = 0; m < 8; m++) {
        QrCode cand = base;
        for (int y = 0; y < sp->size; y++) {
            for (int x = 0; x < sp->size; x++) {
                if (!is_fn[y * sp->size + x] && mask_bit(m, x, y)) {
                    cand.modules[y * sp->size + x] ^= 1;
                }
            }
        }
        draw_format_bits(&cand, is_fn, m);
        int sc = penalty_score(&cand);
        if (sc < best_score) {
            best_score = sc;
            best = cand;
        }
    }
    *out = best;
    return true;
}

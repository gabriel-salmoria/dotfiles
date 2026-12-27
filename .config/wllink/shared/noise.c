#include "noise.h"
#include <sodium.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char PROTOCOL_NAME[] = "Noise_IK_25519_ChaChaPoly_SHA256";
static const char PROLOGUE[] = "wllink-v1";

bool noise_global_init(void) {
    return sodium_init() >= 0;
}

void noise_keygen(NoiseKeypair *kp) {
    randombytes_buf(kp->priv, NOISE_KEY_LEN);
    crypto_scalarmult_base(kp->pub, kp->priv);
}

void noise_b64url_encode(const uint8_t *in, size_t in_len, char *out, size_t out_sz) {
    sodium_bin2base64(out, out_sz, in, in_len, sodium_base64_VARIANT_URLSAFE_NO_PADDING);
}

bool noise_b64url_decode(const char *in, uint8_t *out, size_t expected_len) {
    if (!in || !out) return false;
    size_t bin_len = 0;
    if (sodium_base642bin(out, expected_len, in, strlen(in), NULL, &bin_len, NULL,
                          sodium_base64_VARIANT_URLSAFE_NO_PADDING) != 0) {
        return false;
    }
    return bin_len == expected_len;
}

void noise_random_pin(char out_pin[NOISE_PIN_LEN + 1]) {
    uint32_t v = randombytes_uniform(1000000U);
    snprintf(out_pin, NOISE_PIN_LEN + 1, "%06u", v);
}

bool noise_consttime_eq(const void *a, const void *b, size_t n) {
    return sodium_memcmp(a, b, n) == 0;
}

/* ---------- SHA-256 HMAC & HKDF (Noise Spec Section 4.3) ---------- */

static void hmac_sha256(const uint8_t *key, size_t key_len,
                        const uint8_t *data, size_t data_len,
                        uint8_t out[32]) {
    uint8_t k_pad[64];
    memset(k_pad, 0, sizeof(k_pad));
    if (key_len > 64) {
        crypto_hash_sha256(k_pad, key, key_len);
    } else {
        memcpy(k_pad, key, key_len);
    }

    uint8_t i_key[64], o_key[64];
    for (int i = 0; i < 64; i++) {
        i_key[i] = k_pad[i] ^ 0x36U;
        o_key[i] = k_pad[i] ^ 0x5cU;
    }

    crypto_hash_sha256_state st;
    uint8_t inner[32];
    crypto_hash_sha256_init(&st);
    crypto_hash_sha256_update(&st, i_key, 64);
    if (data_len > 0) crypto_hash_sha256_update(&st, data, data_len);
    crypto_hash_sha256_final(&st, inner);

    crypto_hash_sha256_init(&st);
    crypto_hash_sha256_update(&st, o_key, 64);
    crypto_hash_sha256_update(&st, inner, 32);
    crypto_hash_sha256_final(&st, out);

    sodium_memzero(k_pad, sizeof(k_pad));
    sodium_memzero(i_key, sizeof(i_key));
    sodium_memzero(o_key, sizeof(o_key));
    sodium_memzero(inner, sizeof(inner));
}

static void hkdf2(const uint8_t ck[32], const uint8_t *ikm, size_t ikm_len,
                  uint8_t out1[32], uint8_t out2[32]) {
    uint8_t temp_key[32];
    hmac_sha256(ck, 32, ikm, ikm_len, temp_key);

    uint8_t b1 = 0x01;
    hmac_sha256(temp_key, 32, &b1, 1, out1);

    uint8_t b2[33];
    memcpy(b2, out1, 32);
    b2[32] = 0x02;
    hmac_sha256(temp_key, 32, b2, 33, out2);

    sodium_memzero(temp_key, sizeof(temp_key));
    sodium_memzero(b2, sizeof(b2));
}

static void mix_hash(NoiseHandshake *hs, const uint8_t *data, size_t len) {
    crypto_hash_sha256_state st;
    crypto_hash_sha256_init(&st);
    crypto_hash_sha256_update(&st, hs->h, 32);
    if (len > 0) crypto_hash_sha256_update(&st, data, len);
    crypto_hash_sha256_final(&st, hs->h);
}

static void mix_key(NoiseHandshake *hs, const uint8_t *ikm, size_t len) {
    uint8_t new_ck[32], new_k[32];
    hkdf2(hs->ck, ikm, len, new_ck, new_k);
    memcpy(hs->ck, new_ck, 32);
    memcpy(hs->k, new_k, 32);
    hs->has_key = true;
    hs->n = 0;
    sodium_memzero(new_ck, sizeof(new_ck));
    sodium_memzero(new_k, sizeof(new_k));
}

static void make_ietf_nonce(uint64_t n, uint8_t out[12]) {
    out[0] = 0; out[1] = 0; out[2] = 0; out[3] = 0;
    wl_put_u64(out + 4, n);
}

static size_t encrypt_and_hash(NoiseHandshake *hs, const uint8_t *pt, size_t pt_len,
                               uint8_t *ct, size_t ct_cap) {
    if (!hs->has_key) {
        if (pt_len > ct_cap) return 0;
        if (pt_len > 0) memcpy(ct, pt, pt_len);
        mix_hash(hs, ct, pt_len);
        return pt_len;
    }
    if (pt_len + NOISE_TAG_LEN > ct_cap) return 0;
    uint8_t nonce[12];
    make_ietf_nonce(hs->n++, nonce);
    unsigned long long out_len = 0;
    crypto_aead_chacha20poly1305_ietf_encrypt(ct, &out_len, pt, pt_len,
                                              hs->h, 32, NULL, nonce, hs->k);
    mix_hash(hs, ct, (size_t)out_len);
    return (size_t)out_len;
}

static bool decrypt_and_hash(NoiseHandshake *hs, const uint8_t *ct, size_t ct_len,
                             uint8_t *pt, size_t pt_cap, size_t *out_pt_len) {
    if (!hs->has_key) {
        if (ct_len > pt_cap) return false;
        if (ct_len > 0) memcpy(pt, ct, ct_len);
        mix_hash(hs, ct, ct_len);
        if (out_pt_len) *out_pt_len = ct_len;
        return true;
    }
    if (ct_len < NOISE_TAG_LEN || ct_len - NOISE_TAG_LEN > pt_cap) return false;
    uint8_t nonce[12];
    make_ietf_nonce(hs->n++, nonce);
    unsigned long long pt_len = 0;
    if (crypto_aead_chacha20poly1305_ietf_decrypt(pt, &pt_len, NULL, ct, ct_len,
                                                  hs->h, 32, nonce, hs->k) != 0) {
        return false;
    }
    mix_hash(hs, ct, ct_len);
    if (out_pt_len) *out_pt_len = (size_t)pt_len;
    return true;
}

static bool dh_mix(NoiseHandshake *hs, const uint8_t priv[32], const uint8_t pub[32]) {
    uint8_t shared[32];
    if (crypto_scalarmult_curve25519(shared, priv, pub) != 0) return false;
    mix_key(hs, shared, 32);
    sodium_memzero(shared, sizeof(shared));
    return true;
}

static void init_symmetric_ik(NoiseHandshake *hs) {
    /* PROTOCOL_NAME is exactly 32 bytes ("Noise_IK_25519_ChaChaPoly_SHA256") */
    size_t plen = strlen(PROTOCOL_NAME);
    if (plen <= 32) {
        memset(hs->h, 0, 32);
        memcpy(hs->h, PROTOCOL_NAME, plen);
    } else {
        crypto_hash_sha256(hs->h, (const uint8_t *)PROTOCOL_NAME, plen);
    }
    memcpy(hs->ck, hs->h, 32);
    mix_hash(hs, (const uint8_t *)PROLOGUE, strlen(PROLOGUE));
}

void noise_ik_init_initiator(NoiseHandshake *hs, const NoiseKeypair *local_static,
                             const uint8_t remote_static_pub[NOISE_KEY_LEN]) {
    memset(hs, 0, sizeof(*hs));
    hs->is_initiator = true;
    hs->s = *local_static;
    memcpy(hs->rs, remote_static_pub, 32);
    init_symmetric_ik(hs);
    /* Pre-message: <- s (responder's static key mixed into h) */
    mix_hash(hs, hs->rs, 32);
}

void noise_ik_init_responder(NoiseHandshake *hs, const NoiseKeypair *local_static) {
    memset(hs, 0, sizeof(*hs));
    hs->is_initiator = false;
    hs->s = *local_static;
    init_symmetric_ik(hs);
    /* Pre-message: <- s (responder's own static key mixed into h) */
    mix_hash(hs, hs->s.pub, 32);
}

static void finalize_session(const NoiseHandshake *hs, NoiseSession *sess) {
    memset(sess, 0, sizeof(*sess));
    uint8_t c1[32], c2[32];
    hkdf2(hs->ck, NULL, 0, c1, c2);

    /* Derive distinct UDP domain keys so TCP & UDP never share nonce spaces */
    uint8_t udp_ck[32], udp_unused[32], u1[32], u2[32];
    const uint8_t udp_dom[] = "wllink-udp-v1";
    hkdf2(hs->ck, udp_dom, sizeof(udp_dom) - 1, udp_ck, udp_unused);
    hkdf2(udp_ck, NULL, 0, u1, u2);

    if (hs->is_initiator) {
        memcpy(sess->tcp_tx_key, c1, 32);
        memcpy(sess->tcp_rx_key, c2, 32);
        memcpy(sess->udp_tx_key, u1, 32);
        memcpy(sess->udp_rx_key, u2, 32);
    } else {
        memcpy(sess->tcp_tx_key, c2, 32);
        memcpy(sess->tcp_rx_key, c1, 32);
        memcpy(sess->udp_tx_key, u2, 32);
        memcpy(sess->udp_rx_key, u1, 32);
    }
    memcpy(sess->remote_pub, hs->rs, 32);
    sess->session_id = wl_get_u32(hs->h);
    if (sess->session_id == 0) sess->session_id = 1;
    replay_window_init(&sess->udp_replay);
    sess->established = true;

    sodium_memzero(c1, 32); sodium_memzero(c2, 32);
    sodium_memzero(udp_ck, 32); sodium_memzero(udp_unused, 32);
    sodium_memzero(u1, 32); sodium_memzero(u2, 32);
}

size_t noise_ik_write_msg1(NoiseHandshake *hs,
                           const uint8_t *payload, size_t payload_len,
                           uint8_t *out, size_t out_cap) {
    if (!hs || !hs->is_initiator || payload_len + NOISE_IK_MSG1_OVERHEAD > out_cap) return 0;

    /* -> e, es, s, ss */
    noise_keygen(&hs->e);
    size_t pos = 0;
    memcpy(out + pos, hs->e.pub, 32);
    mix_hash(hs, hs->e.pub, 32);
    pos += 32;

    if (!dh_mix(hs, hs->e.priv, hs->rs)) return 0;

    size_t n1 = encrypt_and_hash(hs, hs->s.pub, 32, out + pos, out_cap - pos);
    if (n1 != 48) return 0;
    pos += n1;

    if (!dh_mix(hs, hs->s.priv, hs->rs)) return 0;

    size_t n2 = encrypt_and_hash(hs, payload, payload_len, out + pos, out_cap - pos);
    if (n2 != payload_len + NOISE_TAG_LEN) return 0;
    pos += n2;
    return pos;
}

bool noise_ik_read_msg1(NoiseHandshake *hs,
                        const uint8_t *msg1, size_t msg1_len,
                        uint8_t *out_payload, size_t out_cap, size_t *out_payload_len) {
    if (!hs || hs->is_initiator || !msg1 || msg1_len < NOISE_IK_MSG1_OVERHEAD) return false;

    size_t pos = 0;
    memcpy(hs->re, msg1 + pos, 32);
    mix_hash(hs, hs->re, 32);
    pos += 32;

    if (!dh_mix(hs, hs->s.priv, hs->re)) return false;

    size_t rs_len = 0;
    if (!decrypt_and_hash(hs, msg1 + pos, 48, hs->rs, 32, &rs_len) || rs_len != 32) return false;
    pos += 48;

    if (!dh_mix(hs, hs->s.priv, hs->rs)) return false;

    return decrypt_and_hash(hs, msg1 + pos, msg1_len - pos, out_payload, out_cap, out_payload_len);
}

size_t noise_ik_write_msg2(NoiseHandshake *hs,
                           const uint8_t *payload, size_t payload_len,
                           uint8_t *out, size_t out_cap,
                           NoiseSession *out_sess) {
    if (!hs || hs->is_initiator || !out_sess || payload_len + NOISE_IK_MSG2_OVERHEAD > out_cap) return 0;

    /* <- e, ee, se */
    noise_keygen(&hs->e);
    size_t pos = 0;
    memcpy(out + pos, hs->e.pub, 32);
    mix_hash(hs, hs->e.pub, 32);
    pos += 32;

    if (!dh_mix(hs, hs->e.priv, hs->re)) return 0;
    if (!dh_mix(hs, hs->e.priv, hs->rs)) return 0;

    size_t n = encrypt_and_hash(hs, payload, payload_len, out + pos, out_cap - pos);
    if (n != payload_len + NOISE_TAG_LEN) return 0;
    pos += n;

    finalize_session(hs, out_sess);
    return pos;
}

bool noise_ik_read_msg2(NoiseHandshake *hs,
                        const uint8_t *msg2, size_t msg2_len,
                        uint8_t *out_payload, size_t out_cap, size_t *out_payload_len,
                        NoiseSession *out_sess) {
    if (!hs || !hs->is_initiator || !out_sess || !msg2 || msg2_len < NOISE_IK_MSG2_OVERHEAD) return false;

    size_t pos = 0;
    memcpy(hs->re, msg2 + pos, 32);
    mix_hash(hs, hs->re, 32);
    pos += 32;

    if (!dh_mix(hs, hs->e.priv, hs->re)) return false;
    if (!dh_mix(hs, hs->s.priv, hs->re)) return false;

    if (!decrypt_and_hash(hs, msg2 + pos, msg2_len - pos, out_payload, out_cap, out_payload_len)) {
        return false;
    }
    finalize_session(hs, out_sess);
    return true;
}

void noise_handshake_clear(NoiseHandshake *hs) {
    if (hs) sodium_memzero(hs, sizeof(*hs));
}

void noise_session_clear(NoiseSession *s) {
    if (s) sodium_memzero(s, sizeof(*s));
}

/* ---------- Transport Encryption / Decryption ---------- */

size_t noise_tcp_encrypt(NoiseSession *s, uint8_t ch, uint8_t flags,
                         const uint8_t *plain, size_t plain_len,
                         uint8_t *out_frame, size_t out_cap) {
    if (!s || !s->established || plain_len > WLLINK_MAX_PAYLOAD) return 0;
    size_t body_len = 10U + plain_len + NOISE_TAG_LEN;
    if (4U + body_len > out_cap) return 0;

    uint64_t nonce_val = s->tcp_tx_nonce++;
    uint8_t nonce[12];
    make_ietf_nonce(nonce_val, nonce);

    wl_put_u32(out_frame, (uint32_t)body_len);
    uint8_t *hdr = out_frame + 4;
    wl_put_u64(hdr + 0, nonce_val);
    hdr[8] = ch;
    hdr[9] = flags;

    unsigned long long ct_len = 0;
    crypto_aead_chacha20poly1305_ietf_encrypt(out_frame + 14, &ct_len,
                                              plain, plain_len,
                                              hdr, 10, NULL, nonce, s->tcp_tx_key);
    return 14U + (size_t)ct_len;
}

bool noise_tcp_decrypt(NoiseSession *s, const uint8_t *frame_body, size_t body_len,
                       uint8_t *out_ch, uint8_t *out_flags,
                       uint8_t *out_plain, size_t out_cap, size_t *out_plain_len) {
    if (!s || !s->established || !frame_body || body_len < 10U + NOISE_TAG_LEN) return false;
    size_t ct_len = body_len - 10U;
    if (ct_len - NOISE_TAG_LEN > out_cap) return false;

    uint64_t nonce_val = wl_get_u64(frame_body + 0);
    if (nonce_val != s->tcp_rx_nonce) return false; /* strictly ordered TCP nonces */

    uint8_t nonce[12];
    make_ietf_nonce(nonce_val, nonce);
    unsigned long long pt_len = 0;
    if (crypto_aead_chacha20poly1305_ietf_decrypt(out_plain, &pt_len, NULL,
                                                  frame_body + 10, ct_len,
                                                  frame_body, 10, nonce, s->tcp_rx_key) != 0) {
        return false;
    }
    s->tcp_rx_nonce++;
    if (out_ch) *out_ch = frame_body[8];
    if (out_flags) *out_flags = frame_body[9];
    if (out_plain_len) *out_plain_len = (size_t)pt_len;
    return true;
}

size_t noise_udp_encrypt(NoiseSession *s, uint8_t ch, uint8_t flags,
                         const uint8_t *plain, size_t plain_len,
                         uint8_t *out_dgram, size_t out_cap) {
    if (!s || !s->established || 14U + plain_len + NOISE_TAG_LEN > out_cap) return 0;

    uint64_t nonce_val = s->udp_tx_nonce++;
    uint8_t nonce[12];
    make_ietf_nonce(nonce_val, nonce);

    wl_put_u32(out_dgram + 0, s->session_id);
    wl_put_u64(out_dgram + 4, nonce_val);
    out_dgram[12] = ch;
    out_dgram[13] = flags;

    unsigned long long ct_len = 0;
    crypto_aead_chacha20poly1305_ietf_encrypt(out_dgram + 14, &ct_len,
                                              plain, plain_len,
                                              out_dgram, 14, NULL, nonce, s->udp_tx_key);
    return 14U + (size_t)ct_len;
}

bool noise_udp_decrypt(NoiseSession *s, const uint8_t *dgram, size_t dgram_len,
                       uint8_t *out_ch, uint8_t *out_flags,
                       uint8_t *out_plain, size_t out_cap, size_t *out_plain_len) {
    if (!s || !s->established || !dgram || dgram_len < 14U + NOISE_TAG_LEN) return false;
    if (wl_get_u32(dgram + 0) != s->session_id) return false;

    uint64_t nonce_val = wl_get_u64(dgram + 4);
    if (!replay_window_check(&s->udp_replay, nonce_val)) return false;

    size_t ct_len = dgram_len - 14U;
    if (ct_len - NOISE_TAG_LEN > out_cap) return false;

    uint8_t nonce[12];
    make_ietf_nonce(nonce_val, nonce);
    unsigned long long pt_len = 0;
    if (crypto_aead_chacha20poly1305_ietf_decrypt(out_plain, &pt_len, NULL,
                                                  dgram + 14, ct_len,
                                                  dgram, 14, nonce, s->udp_rx_key) != 0) {
        return false;
    }
    replay_window_accept(&s->udp_replay, nonce_val);
    if (out_ch) *out_ch = dgram[12];
    if (out_flags) *out_flags = dgram[13];
    if (out_plain_len) *out_plain_len = (size_t)pt_len;
    return true;
}

/* ---------- Pairing QR URI ---------- */

bool noise_format_qr_uri(const char *host, uint16_t port,
                         const uint8_t pub[NOISE_KEY_LEN], const char *pin,
                         char *out, size_t out_sz) {
    if (!host || !*host || !pub || !pin || strlen(pin) != NOISE_PIN_LEN || !out || out_sz < 80) {
        return false;
    }
    char b64[64];
    noise_b64url_encode(pub, NOISE_KEY_LEN, b64, sizeof(b64));
    int n = snprintf(out, out_sz, "wllink://v1/%s:%u/%s/%s", host, (unsigned)port, b64, pin);
    return n > 0 && (size_t)n < out_sz;
}

bool noise_parse_qr_uri(const char *uri, char *out_host, size_t host_sz,
                        uint16_t *out_port, uint8_t out_pub[NOISE_KEY_LEN],
                        char out_pin[NOISE_PIN_LEN + 1]) {
    if (!uri || strncmp(uri, "wllink://v1/", 12) != 0) return false;
    const char *p = uri + 12;
    const char *s1 = strchr(p, '/');
    if (!s1) return false;
    const char *s2 = strchr(s1 + 1, '/');
    if (!s2) return false;

    /* host:port */
    const char *colon = NULL;
    for (const char *q = s1 - 1; q >= p; q--) {
        if (*q == ':') { colon = q; break; }
    }
    if (!colon || colon == p || colon + 1 >= s1) return false;
    size_t hlen = (size_t)(colon - p);
    if (hlen >= host_sz) return false;
    memcpy(out_host, p, hlen);
    out_host[hlen] = '\0';
    unsigned long port = strtoul(colon + 1, NULL, 10);
    if (port == 0 || port > 65535) return false;
    *out_port = (uint16_t)port;

    /* pubkey b64url */
    size_t blen = (size_t)(s2 - (s1 + 1));
    if (blen == 0 || blen >= 64) return false;
    char b64[64];
    memcpy(b64, s1 + 1, blen);
    b64[blen] = '\0';
    if (!noise_b64url_decode(b64, out_pub, NOISE_KEY_LEN)) return false;

    /* 6-digit pin */
    const char *pin = s2 + 1;
    if (strlen(pin) != NOISE_PIN_LEN) return false;
    memcpy(out_pin, pin, NOISE_PIN_LEN + 1);
    return true;
}

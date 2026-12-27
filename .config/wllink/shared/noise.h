#ifndef WLLINK_NOISE_H
#define WLLINK_NOISE_H

#include "proto.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define NOISE_KEY_LEN     32U
#define NOISE_TAG_LEN     16U
#define NOISE_HASH_LEN    32U
#define NOISE_PIN_LEN     6U

/* Wire sizes for Noise_IK_25519_ChaChaPoly_SHA256 handshake messages:
 *   msg1 (initiator -> responder): [32B e][48B enc(s)][N + 16B enc(payload)]
 *   msg2 (responder -> initiator): [32B e][N + 16B enc(payload)] */
#define NOISE_IK_MSG1_OVERHEAD (32U + 32U + 16U + 16U) /* 96 B */
#define NOISE_IK_MSG2_OVERHEAD (32U + 16U)             /* 48 B */

typedef struct {
    uint8_t priv[NOISE_KEY_LEN];
    uint8_t pub[NOISE_KEY_LEN];
} NoiseKeypair;

typedef struct {
    uint8_t ck[NOISE_HASH_LEN];
    uint8_t h[NOISE_HASH_LEN];
    uint8_t k[NOISE_KEY_LEN];
    bool has_key;
    uint64_t n;

    NoiseKeypair s; /* local static */
    NoiseKeypair e; /* local ephemeral */
    uint8_t rs[NOISE_KEY_LEN]; /* remote static */
    uint8_t re[NOISE_KEY_LEN]; /* remote ephemeral */
    bool is_initiator;
} NoiseHandshake;

typedef struct {
    bool established;
    uint32_t session_id;
    uint8_t remote_pub[NOISE_KEY_LEN];

    /* TCP directional AEAD keys + strictly monotonic nonces */
    uint8_t tcp_tx_key[NOISE_KEY_LEN];
    uint8_t tcp_rx_key[NOISE_KEY_LEN];
    uint64_t tcp_tx_nonce;
    uint64_t tcp_rx_nonce; /* expected next nonce (strictly ordered TCP) */

    /* UDP directional AEAD keys (separate domain via HKDF!) + sliding replay window */
    uint8_t udp_tx_key[NOISE_KEY_LEN];
    uint8_t udp_rx_key[NOISE_KEY_LEN];
    uint64_t udp_tx_nonce;
    ReplayWindow udp_replay;
} NoiseSession;

/* Initialize libsodium once */
bool noise_global_init(void);

/* Keypair generation & base64url helpers (for QR code + peers.conf) */
void noise_keygen(NoiseKeypair *kp);
void noise_b64url_encode(const uint8_t *in, size_t in_len, char *out, size_t out_sz);
bool noise_b64url_decode(const char *in, uint8_t *out, size_t expected_len);
void noise_random_pin(char out_pin[NOISE_PIN_LEN + 1]);
bool noise_consttime_eq(const void *a, const void *b, size_t n);

/* Noise_IK_25519_ChaChaPoly_SHA256 handshake */
void noise_ik_init_initiator(NoiseHandshake *hs, const NoiseKeypair *local_static,
                             const uint8_t remote_static_pub[NOISE_KEY_LEN]);
void noise_ik_init_responder(NoiseHandshake *hs, const NoiseKeypair *local_static);

/* Initiator writes msg1 (payload e.g. pairing pin + device name) */
size_t noise_ik_write_msg1(NoiseHandshake *hs,
                           const uint8_t *payload, size_t payload_len,
                           uint8_t *out, size_t out_cap);

/* Responder reads msg1 -> authenticates & decrypts remote static key (hs->rs) + payload */
bool noise_ik_read_msg1(NoiseHandshake *hs,
                        const uint8_t *msg1, size_t msg1_len,
                        uint8_t *out_payload, size_t out_cap, size_t *out_payload_len);

/* Responder writes msg2 and finalizes NoiseSession */
size_t noise_ik_write_msg2(NoiseHandshake *hs,
                           const uint8_t *payload, size_t payload_len,
                           uint8_t *out, size_t out_cap,
                           NoiseSession *out_sess);

/* Initiator reads msg2 and finalizes NoiseSession */
bool noise_ik_read_msg2(NoiseHandshake *hs,
                        const uint8_t *msg2, size_t msg2_len,
                        uint8_t *out_payload, size_t out_cap, size_t *out_payload_len,
                        NoiseSession *out_sess);

/* Zeroize sensitive key material */
void noise_handshake_clear(NoiseHandshake *hs);
void noise_session_clear(NoiseSession *s);

/* Encrypted TCP frame: [4B len][8B nonce][1B ch][1B flags][ciphertext][16B tag] */
size_t noise_tcp_encrypt(NoiseSession *s, uint8_t ch, uint8_t flags,
                         const uint8_t *plain, size_t plain_len,
                         uint8_t *out_frame, size_t out_cap);
bool noise_tcp_decrypt(NoiseSession *s, const uint8_t *frame_body, size_t body_len,
                       uint8_t *out_ch, uint8_t *out_flags,
                       uint8_t *out_plain, size_t out_cap, size_t *out_plain_len);

/* Encrypted UDP datagram: [4B session_id][8B nonce][1B ch][1B flags][ciphertext][16B tag] */
size_t noise_udp_encrypt(NoiseSession *s, uint8_t ch, uint8_t flags,
                         const uint8_t *plain, size_t plain_len,
                         uint8_t *out_dgram, size_t out_cap);
bool noise_udp_decrypt(NoiseSession *s, const uint8_t *dgram, size_t dgram_len,
                       uint8_t *out_ch, uint8_t *out_flags,
                       uint8_t *out_plain, size_t out_cap, size_t *out_plain_len);

/* Pairing QR URI: wllink://v1/<host>:<port>/<b64url_pub>/<6-digit-pin> */
bool noise_format_qr_uri(const char *host, uint16_t port,
                         const uint8_t pub[NOISE_KEY_LEN], const char *pin,
                         char *out, size_t out_sz);
bool noise_parse_qr_uri(const char *uri, char *out_host, size_t host_sz,
                        uint16_t *out_port, uint8_t out_pub[NOISE_KEY_LEN],
                        char out_pin[NOISE_PIN_LEN + 1]);

#endif

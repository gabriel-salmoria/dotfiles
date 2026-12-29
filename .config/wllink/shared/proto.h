#ifndef WLLINK_PROTO_H
#define WLLINK_PROTO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WLLINK_DEFAULT_PORT      51820
#define WLLINK_PROTO_VER         1
#define WLLINK_MAX_PAYLOAD       (65536U)
#define WLLINK_MAX_TCP_FRAME     (10U + WLLINK_MAX_PAYLOAD + 16U)
#define WLLINK_MAX_UDP_DATAGRAM  (1400U)
#define WLLINK_VIDEO_FRAG_MAX    (1180U)
#define WLLINK_MAX_VIDEO_FRAME   (2U * 1024U * 1024U)
#define WLLINK_MAX_VIDEO_FRAGS   (2048U)

/* Multiplexed channel IDs */
typedef enum {
    CH_CONTROL    = 0x01,
    CH_INPUT      = 0x02,
    CH_CLIPBOARD  = 0x03,
    CH_FILE       = 0x04,
    CH_AUDIO_UP   = 0x05, /* Phone Mic -> PC */
    CH_AUDIO_DOWN = 0x06, /* PC AudioRelay -> Phone */
    CH_VIDEO_UP   = 0x07, /* Phone Webcam -> PC */
    CH_MEDIA      = 0x08, /* On-demand PipeWire mixer + MPRIS media control */
} WlChannel;

/* Control sub-opcodes (payload[0] on CH_CONTROL) */
typedef enum {
    CTRL_PING        = 0x01,
    CTRL_PONG        = 0x02,
    CTRL_HELLO       = 0x03, /* [u8 bat_pct][u8 charging][u16 caps][char name...] */
    CTRL_STREAM_CMD  = 0x04, /* [u8 stream_id][u8 enable][optional CamParams] */
    CTRL_CAM_PLI     = 0x05, /* Request instant IDR keyframe */
    CTRL_UDP_BIND    = 0x06, /* [u16 udp_port] announce peer UDP port on Wi-Fi */
    CTRL_NOTIFY      = 0x07, /* [u16 title_len][title][body] */
    CTRL_DISCONNECT  = 0x08, /* Intentional disconnect (stop auto-reconnect, dismiss fg notif) */
    CTRL_UNPAIR      = 0x09, /* Intentional unpair (forget peer, stop service cleanly) */
    CTRL_CAM_CFG     = 0x0A, /* [10-byte CamParams] sync camera presets even while camera is off */
    CTRL_STREAM_DEMAND = 0x0B, /* [u8 stream_id][u8 active] consumer-driven standby/wake */
    CTRL_SHORTCUTS   = 0x0C, /* [u8 count][{u8 id, u8 len, char label[len]}...] */
} CtrlOp;

#define CAP_SHORTCUTS (1U << 5)
#define CAP_MEDIA     (1U << 6)

typedef enum {
    STREAM_MIC         = 1,
    STREAM_AUDIO_RELAY = 2,
    STREAM_CAM         = 3,
} StreamId;

typedef struct {
    uint16_t width;        /* e.g. 1280 or 1920 */
    uint16_t height;       /* e.g. 720 or 1080 */
    uint8_t  fps;          /* 30 or 60 */
    uint8_t  lens;         /* 0=back, 1=front, 2=ultrawide */
    uint8_t  torch;        /* 0=off, 1=on */
    uint8_t  rotation;     /* 0,1,2,3 (90 deg steps) */
    uint16_t bitrate_kbps; /* e.g. 6000 */
} CamParams;

/* Input sub-opcodes (payload[0] on CH_INPUT) */
typedef enum {
    IN_KEEPALIVE     = 0x00, /* Foreground trackpad Wi-Fi anti-PSM warm packet (0 Wayland calls) */
    IN_PTR_MOVE      = 0x01, /* [i16 dx16][i16 dy16] (1/16 logical px) */
    IN_PTR_BTN       = 0x02, /* [u32 linux_btn][u8 pressed] */
    IN_PTR_SCROLL    = 0x03, /* [i16 dx16][i16 dy16] */
    IN_KEY_EVDEV     = 0x04, /* [u32 keycode][u8 pressed] */
    IN_KEY_UTF8      = 0x05, /* [utf8 bytes...] */
    IN_WS_STEP       = 0x06, /* [i8 delta] */
    IN_SHORTCUT      = 0x07, /* [u8 shortcut_id] */
} InputOp;

/* Clipboard mime kinds (payload[0] on CH_CLIPBOARD) */
typedef enum {
    CLIP_UTF8  = 0x00,
    CLIP_PNG   = 0x01,
    CLIP_CHUNK = 0x02, /* [u8 inner_kind][u32 total_len][u32 offset][chunk_bytes...] */
} ClipKind;

/* Media control opcodes (payload[0] on CH_MEDIA) */
typedef enum {
    MEDIA_WATCH       = 0x01, /* Phone->PC: [u8 enable] */
    MEDIA_SINK_VOL    = 0x02, /* Phone->PC: [u8 pct 0..150] */
    MEDIA_SINK_MUTE   = 0x03, /* Phone->PC: [u8 muted 0|1] */
    MEDIA_SET_SINK    = 0x04, /* Phone->PC: [u8 sink_idx] */
    MEDIA_APP_VOL     = 0x05, /* Phone->PC: [u8 app_idx][u8 pct 0..150] */
    MEDIA_APP_MUTE    = 0x06, /* Phone->PC: [u8 app_idx][u8 muted 0|1] */
    MEDIA_APP_ROUTE   = 0x07, /* Phone->PC: [u8 app_idx][u8 sink_idx (255=Default)] */
    MEDIA_PLAYER_CMD  = 0x08, /* Phone->PC: [u8 app_idx][u8 cmd: 0=play_pause,1=prev/0:00,2=next,3=stop] */
    MEDIA_SRC_VOL     = 0x09, /* Phone->PC: [u8 pct 0..150] (master Input mic volume) */
    MEDIA_SRC_MUTE    = 0x0A, /* Phone->PC: [u8 muted 0|1] */
    MEDIA_SET_SRC     = 0x0B, /* Phone->PC: [u8 src_idx] */
    MEDIA_PLAYER_SEEK = 0x0C, /* Phone->PC: [u8 app_idx][u32 pos_ms] */
    MEDIA_STATE       = 0x10, /* PC->Phone: binary Output + Apps/MPRIS + Input snapshot */
} MediaOp;

/* File transfer sub-opcodes (payload[0] on CH_FILE) */
typedef enum {
    FILE_OFFER  = 0x01, /* [u32 id][u64 total_sz][u16 name_len][name] */
    FILE_ACCEPT = 0x02, /* [u32 id] */
    FILE_CHUNK  = 0x03, /* [u32 id][u64 offset][bytes...] */
    FILE_DONE   = 0x04, /* [u32 id][u8 sha256[32]] */
    FILE_CANCEL = 0x05, /* [u32 id] */
} FileOp;

/* Audio packet header (9 bytes on CH_AUDIO_UP / CH_AUDIO_DOWN) */
#define AUDIO_HDR_SIZE 9U
#define AUDIO_FLAG_STEREO (1U << 0)
#define AUDIO_FLAG_FEC    (1U << 1)

/* Video fragment header (13 bytes on CH_VIDEO_UP) */
#define VIDEO_HDR_SIZE      13U
#define VIDEO_FLAG_KEYFRAME (1U << 0)
#define VIDEO_FLAG_ROT_SHIFT 1U
#define VIDEO_FLAG_ROT_MASK  (3U << VIDEO_FLAG_ROT_SHIFT) /* 0=0, 1=90CW, 2=180, 3=270CW */

/* LAN UDP Discovery Beacon (16 bytes, zero hostname/username leak) */
#define BEACON_SIZE 16U
#define BEACON_FLAG_PAIRING (1U << 0)

/* 64-packet sliding-window replay filter for UDP datagrams */
typedef struct {
    bool initialized;
    uint64_t max_seq;
    uint64_t bitmap;
} ReplayWindow;

/* Reassembles MTU-fragmented H.264 Annex-B video frames */
typedef struct {
    bool active;
    bool has_last_fid;
    uint32_t last_completed_fid;
    uint32_t frame_id;
    uint32_t pts_us;
    uint8_t flags;
    uint16_t frag_total;
    uint16_t frag_received;
    uint16_t max_frag_len;
    uint32_t total_bytes;
    uint8_t *buf;
    size_t buf_cap;
    uint32_t *frag_lens;
    uint8_t *frag_seen;
} VideoReassembler;

/* Little-endian serialization helpers */
static inline void wl_put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
}
static inline void wl_put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffU);
    p[1] = (uint8_t)((v >> 8) & 0xffU);
    p[2] = (uint8_t)((v >> 16) & 0xffU);
    p[3] = (uint8_t)((v >> 24) & 0xffU);
}
static inline void wl_put_u64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)((v >> (i * 8)) & 0xffU);
}
static inline uint16_t wl_get_u16(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline uint32_t wl_get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline uint64_t wl_get_u64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 0; i < 8; i++) v |= ((uint64_t)p[i] << (i * 8));
    return v;
}

void replay_window_init(ReplayWindow *rw);
bool replay_window_check(const ReplayWindow *rw, uint64_t seq);
void replay_window_accept(ReplayWindow *rw, uint64_t seq);

/* Beacon encode/decode */
void proto_encode_beacon(uint8_t out[BEACON_SIZE], uint8_t flags, uint16_t tcp_port,
                         const uint8_t pubkey_prefix[8]);
bool proto_decode_beacon(const uint8_t in[BEACON_SIZE], uint8_t *out_flags,
                         uint16_t *out_tcp_port, uint8_t out_prefix[8]);

/* CamParams pack/unpack (10 bytes) */
void proto_pack_cam_params(uint8_t out[10], const CamParams *cp);
void proto_unpack_cam_params(const uint8_t in[10], CamParams *cp);

/* Video frame reassembler */
void video_reasm_init(VideoReassembler *vr);
void video_reasm_free(VideoReassembler *vr);
/* Push one CH_VIDEO_UP payload. Returns:
 *   0 = incomplete, waiting for more fragments
 *   1 = complete frame ready in (*out_data, *out_len)
 *   2 = complete frame ready, AND a preceding frame/fragment gap occurred
 *  -1 = frame dropped / invalid (caller should send CTRL_CAM_PLI & wait for IDR) */
int video_reasm_push(VideoReassembler *vr, const uint8_t *pkt, size_t pkt_len,
                     const uint8_t **out_data, size_t *out_len,
                     uint32_t *out_pts_us, uint8_t *out_flags);

#endif

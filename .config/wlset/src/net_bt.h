#ifndef WLSET_NET_BT_H
#define WLSET_NET_BT_H

#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>

#define MAX_WIFI_NETS  32
#define MAX_VPN_PROFS  24
#define MAX_BT_DEVS    24

typedef struct {
    char obj_path[256];
    char known_path[256];
    char ssid[64];
    char security[24];
    int rssi_dbm;
    int bars;       /* 1..4 */
    bool secured;
    bool connected;
    bool known;
    bool autoconnect;
} WifiNet;

typedef struct {
    char name[32];
    char cc[16];
    char label[64];
    char ip[48];
    bool active;
} VpnProf;

typedef struct {
    char obj_path[256];
    char addr[32];
    char alias[64];
    bool connected;
    bool paired;
    bool trusted;
    int battery; /* -1 if unknown */
} BtDev;

typedef enum {
    BT_PAIR_NONE = 0,
    BT_PAIR_CONFIRM, /* Confirm 6-digit passkey */
    BT_PAIR_DISPLAY, /* Display passkey/PIN to type on device */
    BT_PAIR_INPUT,   /* Enter PIN/passkey into wlset */
} BtPairKind;

typedef struct {
    BtPairKind kind;
    char dev_name[64];
    char code[32];
} BtPairPrompt;

typedef struct {
    bool loaded;
    int efd;
    pthread_mutex_t mu;
    pthread_cond_t pair_cv;
    bool need_refresh;
    bool need_audio_refresh;

    /* Wi-Fi */
    char wifi_dev[32];
    char station_path[256];
    char device_path[256];
    bool wifi_powered;
    bool wifi_scanning;
    bool wifi_connected;
    char wifi_ssid[64];
    char wifi_ipv4[32];
    char wifi_freq[32];
    char wifi_security[32];
    char wifi_bitrate[32];
    int wifi_rssi;
    WifiNet nets[MAX_WIFI_NETS];
    int n_nets;

    /* Async Wi-Fi status/error */
    char wifi_busy_ssid[64];
    char wifi_err[96];

    /* WireGuard VPN */
    bool vpn_connected;
    char vpn_iface[32];
    char vpn_cc[16];
    char vpn_label[64];
    VpnProf vpns[MAX_VPN_PROFS];
    int n_vpns;

    /* Bluetooth */
    char bt_adapter_path[256];
    bool bt_powered;
    bool bt_discoverable;
    bool bt_discovering;
    BtDev bt_devs[MAX_BT_DEVS];
    int n_bt_devs;
    char bt_busy_addr[32];
    char bt_err[96];

    /* Native BlueZ Agent1 (started lazily on PAGE_BLUETOOTH only) */
    bool agent_running;
    pthread_t agent_tid;
    BtPairPrompt bt_pair;
    int pair_reply;      /* 0=waiting, 1=accept, -1=reject */
    char pair_input[32];

    /* Bluetooth Audio Quality (51-bluez-lhdc.conf) */
    int lhdc_quality;   /* 0=auto, 1=high, 2=mid, 3=low */
    bool avrcp_hw_vol;  /* false recommended to prevent +-1% drift */
} NetBtState;

void net_bt_init(NetBtState *nb);
void net_bt_destroy(NetBtState *nb);
int  net_bt_get_fd(const NetBtState *nb);
bool net_bt_drain_done(NetBtState *nb, bool *out_audio_dirty);

void net_bt_refresh(NetBtState *nb);
void net_bt_refresh_wifi(NetBtState *nb);
void net_bt_refresh_vpn(NetBtState *nb);
void net_bt_refresh_bt(NetBtState *nb);
void net_bt_load_lhdc_conf(NetBtState *nb);

/* Wi-Fi actions (non-blocking) */
void net_wifi_set_powered(NetBtState *nb, bool on);
void net_wifi_scan(NetBtState *nb);
void net_wifi_connect_ssid(NetBtState *nb, const char *ssid, const char *passphrase, bool hidden);
void net_wifi_disconnect(NetBtState *nb);
void net_wifi_toggle_autoconnect(NetBtState *nb, int idx);
void net_wifi_forget(NetBtState *nb, int idx);

/* WireGuard VPN actions (non-blocking, argv-safe) */
void net_vpn_up(NetBtState *nb, int idx);
void net_vpn_down(NetBtState *nb);
void net_vpn_fastest(NetBtState *nb);
void net_vpn_remove(NetBtState *nb, int idx);

/* Bluetooth actions & native Agent1 pairing */
void bt_agent_set_active(NetBtState *nb, bool active);
bool bt_get_pair_prompt(NetBtState *nb, BtPairPrompt *out);
void bt_pair_respond(NetBtState *nb, bool accept, const char *pin);

void bt_set_powered(NetBtState *nb, bool on);
void bt_set_discoverable(NetBtState *nb, bool on);
void bt_set_scanning(NetBtState *nb, bool on);
void bt_toggle_connect(NetBtState *nb, int idx);
void bt_toggle_trust(NetBtState *nb, int idx);
void bt_unpair(NetBtState *nb, int idx);
bool bt_save_lhdc_conf(NetBtState *nb, int lhdc_quality, bool avrcp_hw_vol);

#endif

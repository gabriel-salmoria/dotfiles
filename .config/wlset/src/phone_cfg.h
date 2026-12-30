#ifndef WLSET_PHONE_CFG_H
#define WLSET_PHONE_CFG_H

#include <stdbool.h>

typedef struct {
    bool loaded;
    bool daemon_ok;
    bool connected;
    char peer_name[64];
    char transport[32];
    int battery;
    bool charging;
    int rtt_ms;
    bool mic;
    bool relay;
    bool cam;
    int cam_w;
    int cam_h;
    int cam_fps;
    int cam_lens;  /* 0=Back, 1=Front */
    bool cam_torch;
    bool pairing;
    int pair_ttl;
    char pair_pin[16];
    char pair_host[64];
    int pair_port;
    int paired_count;
} PhoneState;

void phone_cfg_refresh(PhoneState *ps);
void phone_set_relay(PhoneState *ps, bool on);
void phone_set_mic(PhoneState *ps, bool on);
void phone_set_cam(PhoneState *ps, bool on, int w, int h, int fps, int lens, bool torch);
void phone_toggle_pair(PhoneState *ps);
void phone_disconnect(PhoneState *ps);
void phone_unpair(PhoneState *ps);

#endif

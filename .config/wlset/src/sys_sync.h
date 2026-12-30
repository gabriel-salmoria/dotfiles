#ifndef WLSET_SYS_SYNC_H
#define WLSET_SYS_SYNC_H

#include <stdbool.h>
#include <stddef.h>

typedef enum {
    SYS_EV_NONE       = 0,
    SYS_EV_POWER      = 1 << 0,
    SYS_EV_NET        = 1 << 1,
    SYS_EV_BT         = 1 << 2,
    SYS_EV_NOTIF      = 1 << 3,
    SYS_EV_THEME      = 1 << 4,
    SYS_EV_LOCK       = 1 << 5,
    SYS_EV_WALLPAPER  = 1 << 6,
    SYS_EV_WLSET_CFG  = 1 << 7,
    SYS_EV_MANGO_MAIN = 1 << 8,
    SYS_EV_PHONE_CFG  = 1 << 9,
    SYS_EV_SWAYIDLE   = 1 << 10,
    SYS_EV_QUIT       = 1 << 11,
} SysEvents;

typedef enum {
    PROF_AUTO = 0,
    PROF_SAVER,
    PROF_BALANCED,
    PROF_PERF,
} PowerProfSel;

#define MAX_NOTIF_HIST 24

typedef struct {
    unsigned int id;
    char app[64];
    char summary[128];
    char body[160];
    long long ts_ms;
    int urgency;
} NotifHistItem;

typedef struct {
    /* Backlight */
    bool has_backlight;
    int brightness_pct;

    /* Battery & Power */
    bool has_battery;
    bool ac_online;
    int bat_pct;
    double bat_watts;
    int bat_cycles;
    int bat_health_pct;
    char bat_status[32];
    PowerProfSel power_prof;
    bool gamemode_active;

    /* Idle (swayidle) */
    bool keep_awake;
    int dim_preset;  /* 0=1m, 1=3m, 2=5m, 3=Off */
    int lock_preset; /* 0=2m, 1=5m, 2=10m, 3=Off */

    /* Connectivity & Alerts (synced 1:1 with wlbar & wlnotify) */
    bool wifi_powered;
    bool wifi_connected;
    char wifi_ssid[64];

    bool vpn_connected;
    char vpn_cc[16];
    char vpn_iface[32];

    bool bt_powered;
    bool bt_connected;
    char bt_alias[64];
    char bt_codec[32];
    int bt_battery;

    bool dnd;
    NotifHistItem notif_hist[MAX_NOTIF_HIST];
    int n_notif_hist;

    /* System & Time */
    char os_name[64];
    char kernel[64];
    char mango_ver[48];
    char host_model[96];
    char cpu_model[96];
    char gpu_model[64];
    double ram_gib;
    double zram_gib;
    double disk_used_gib;
    double disk_total_gib;
    char timezone[64];
    bool ntp_enabled;
    char locale[64];
} SysSnapshot;

typedef struct SysSync SysSync;

SysSync *sys_sync_create(void);
void sys_sync_destroy(SysSync *s);

int sys_sync_udev_fd(const SysSync *s);
int sys_sync_sysbus_fd(const SysSync *s);
int sys_sync_sessbus_fd(const SysSync *s);
int sys_sync_inotify_fd(const SysSync *s);
int sys_sync_sig_fd(const SysSync *s);

unsigned sys_sync_on_udev(SysSync *s);
unsigned sys_sync_on_sysbus(SysSync *s);
unsigned sys_sync_on_sessbus(SysSync *s);
unsigned sys_sync_on_inotify(SysSync *s);
unsigned sys_sync_on_sig(SysSync *s);

const SysSnapshot *sys_sync_snap(const SysSync *s);

/* Synchronized live mutators (update OS + signal wlbar/wlnotify in lockstep) */
void sys_sync_set_brightness(SysSync *s, int pct);
void sys_sync_set_power_profile(SysSync *s, PowerProfSel p);
void sys_sync_set_keep_awake(SysSync *s, bool on);
void sys_sync_set_idle_presets(SysSync *s, int dim_preset, int lock_preset);
void sys_sync_set_wifi_powered(SysSync *s, bool on);
void sys_sync_toggle_vpn(SysSync *s);
void sys_sync_set_bt_powered(SysSync *s, bool on);
void sys_sync_set_dnd(SysSync *s, bool on);
void sys_sync_refresh_notif_history(SysSync *s);
void sys_sync_notif_remove(SysSync *s, unsigned int id);
void sys_sync_notif_clear(SysSync *s);
void sys_sync_notif_send_test(void);
bool sys_sync_set_ntp(SysSync *s, bool on);
bool sys_sync_set_timezone(SysSync *s, const char *tz);
void sys_sync_format_about(const SysSync *s, char *out, size_t sz);

#endif

#ifndef WLFM_UDISKS_H
#define WLFM_UDISKS_H

#include <limits.h>
#include <stdbool.h>
#include <stdint.h>

#define MAX_UDISKS_DEVS 32

typedef struct {
    char obj_path[256];
    char drive_path[256];
    char crypto_backing[256];
    char device_node[128];
    char label[128];
    char fstype[64];
    char mount_point[PATH_MAX];
    char display_name[160];

    uint64_t size;
    uint64_t avail_bytes;
    bool is_root;
    bool is_removable;
    bool is_system;
    bool hint_ignore;
    bool is_mounted;
    bool is_encrypted;
    bool is_unlocked;
    bool can_power_off;
    bool busy; /* async operation in flight */
} UdisksDev;

typedef void (*UdisksActionCb)(bool ok, const char *mount_or_msg, void *ud);
typedef void (*UdisksChangedCb)(void *ud);

typedef struct UdisksClient UdisksClient;

UdisksClient *udisks_create(UdisksChangedCb on_change, void *ud);
void udisks_destroy(UdisksClient *uc);

int udisks_get_fd(UdisksClient *uc);
void udisks_process(UdisksClient *uc);

int udisks_count(const UdisksClient *uc);
const UdisksDev *udisks_get(const UdisksClient *uc, int idx);
const UdisksDev *udisks_find_by_path(const UdisksClient *uc, const char *obj_path);

bool udisks_mount_async(UdisksClient *uc, const char *obj_path, UdisksActionCb cb, void *ud);
bool udisks_unlock_and_mount_async(UdisksClient *uc, const char *obj_path, const char *passphrase,
                                   UdisksActionCb cb, void *ud);
bool udisks_eject_async(UdisksClient *uc, const char *obj_path, UdisksActionCb cb, void *ud);

#endif

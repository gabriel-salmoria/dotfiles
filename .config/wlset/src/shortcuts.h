#ifndef WLSET_SHORTCUTS_H
#define WLSET_SHORTCUTS_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_MANGO_BINDS   160
#define MAX_PHONE_BINDS   32

typedef struct {
    int line_no;          /* 1-based line number in ~/.config/mango/config.conf */
    char section[48];
    char mods[48];        /* e.g. SUPER+SHIFT, NONE */
    char key[48];         /* e.g. comma, Return, Left */
    char action[64];      /* e.g. spawn, killclient, view */
    char args[256];       /* e.g. /home/gabs/.local/bin/wlfm */
    char label[96];       /* human-readable summary */
} MangoBind;

typedef struct {
    char label[48];
    char target[96];      /* e.g. SUPER+a or mmsg:tagtoleft,0 */
} PhoneBind;

typedef struct {
    bool loaded;
    MangoBind binds[MAX_MANGO_BINDS];
    int n_binds;
    PhoneBind phone[MAX_PHONE_BINDS];
    int n_phone;
} ShortcutStore;

void shortcuts_load(ShortcutStore *ss);

/* Returns conflicting bind index >= 0 if (mods, key) is already used by another row, else -1 */
int shortcuts_find_conflict(const ShortcutStore *ss, int ignore_idx, const char *mods, const char *key);

/* Updates exact bind line in ~/.config/mango/config.conf, validates with mango -p, reloads */
bool shortcuts_update_mango_bind(ShortcutStore *ss, int idx, const char *new_mods, const char *new_key);

/* Phone Link shortcuts (~/.config/wllink/shortcuts.conf + wllink-ctl reload) */
bool shortcuts_phone_move(ShortcutStore *ss, int idx, int delta);
bool shortcuts_phone_remove(ShortcutStore *ss, int idx);
bool shortcuts_phone_add(ShortcutStore *ss, const char *label, const char *target);

#endif

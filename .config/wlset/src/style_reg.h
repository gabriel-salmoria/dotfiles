#ifndef WLSET_STYLE_REG_H
#define WLSET_STYLE_REG_H

#include <stdbool.h>
#include <stddef.h>

#define MAX_THEME_PRESETS   16
#define MAX_STYLE_OPTIONS   8
#define MAX_STYLE_VARIANTS  6
#define MAX_STYLE_SURFACES  8
#define MAX_SURFACE_TOGGLES 4
#define MAX_ICON_THEMES     48
#define MAX_CURSOR_THEMES   48
#define MAX_GTK_THEMES      32

typedef struct {
    char id[48];
    char name[64];
    char bg[16];
    char surface[16];
    char surface_hover[16];
    char border[16];
    char border_hover[16];
    char fg[16];
    char fg_bright[16];
    char muted[16];
    char accent[16];
    char accent_fg[16];
    char warn[16];
    int radius;
    int popover_radius;
    int inner_radius;
    int border_width;
} ThemeTokens;

typedef enum {
    SCHEM_LOCK_CENTER = 0,
    SCHEM_LOCK_SWISS,
    SCHEM_LOCK_OBSIDIAN,
    SCHEM_GENERIC,
} StyleSchematic;

typedef struct {
    const char *value;
    const char *label;
    StyleSchematic schematic;
} StyleVariant;

typedef struct {
    const char *label;
    const char *key;
    const char *opt_vals[MAX_STYLE_OPTIONS];
    const char *opt_labels[MAX_STYLE_OPTIONS];
    int n_opts;
    int active_opt;
} SurfaceOption;

/*
 * Extensible desktop surface style descriptor (Appearance -> Desktop Style).
 * New widget styling layouts (e.g. wlbar top-pills vs bottom-panel, apppick
 * spotlight vs grid drawer, wlnotify anchor) register here without UI refactors.
 */
typedef struct {
    const char *id;
    const char *name;
    const char *rel_conf_path; /* relative to ~/.config */
    const char *variant_key;
    StyleVariant variants[MAX_STYLE_VARIANTS];
    int n_variants;
    int active_variant;

    SurfaceOption opts[MAX_SURFACE_TOGGLES];
    int n_opts;

    const char *preview_label; /* optional, e.g. "Preview Lock Screen" */
} StyleSurface;

typedef struct {
    ThemeTokens cur;
    ThemeTokens presets[MAX_THEME_PRESETS];
    int n_presets;

    StyleSurface surfaces[MAX_STYLE_SURFACES];
    int n_surfaces;

    /* Lock screen companion state (lock.conf, mirrored by surfaces[0]) */
    int lock_style;      /* 1=Center Minimal, 2=Swiss Left, 3=Obsidian Card */
    bool lock_solid_bg;  /* false=wallpaper, true=solid */

    /* Installed cursor & icon themes */
    char cursor_themes[MAX_CURSOR_THEMES][64];
    int n_cursor_themes;
    char cur_cursor_theme[64];
    int cur_cursor_size;

    char icon_themes[MAX_ICON_THEMES][64];
    int n_icon_themes;
    char cur_icon_theme[64];

    char gtk_themes[MAX_GTK_THEMES][64];
    int n_gtk_themes;
    char gtk_theme[64];
    char ui_font[96];
    char mono_font[96];
} StyleRegistry;

void style_reg_init(StyleRegistry *sr);
void style_reg_reload(StyleRegistry *sr);

/* Atomically syncs theme tokens across theme.conf, mango, foot, fuzzel & live daemons */
bool style_reg_apply_theme(StyleRegistry *sr, const ThemeTokens *tokens);
bool style_reg_apply_preset(StyleRegistry *sr, int preset_idx);
bool style_reg_set_accent(StyleRegistry *sr, const char *hex_accent);
bool style_reg_set_radius(StyleRegistry *sr, int radius);
bool style_reg_set_border_width(StyleRegistry *sr, int width);

/* Extensible desktop surface styles (Lock Screen today; wlbar/apppick plug in cleanly) */
bool style_reg_set_surface_variant(StyleRegistry *sr, int surf_idx, int var_idx);
bool style_reg_set_surface_opt(StyleRegistry *sr, int surf_idx, int opt_idx, int val_idx);
bool style_reg_set_lock(StyleRegistry *sr, int style_1_to_3, bool solid_bg);

/* Cursor, Icon & GTK themes (syncs mango, gtk-3.0, gtk-4.0, qt6ct, fuzzel) */
bool style_reg_set_cursor(StyleRegistry *sr, const char *theme, int size);
bool style_reg_set_icon_theme(StyleRegistry *sr, const char *theme);
bool style_reg_set_gtk_theme(StyleRegistry *sr, const char *theme);

#endif

#ifndef WLNOTIFY_ICONS_H
#define WLNOTIFY_ICONS_H

#include <stdbool.h>
#include <string.h>
#include <strings.h>

static inline bool wln_icontains(const char *hay, const char *needle) {
    return hay && hay[0] && needle && strcasestr(hay, needle) != NULL;
}

static inline const char *wln_match_glyph_str(const char *s, bool critical) {
    if (!s || !s[0]) return NULL;
    if (wln_icontains(s, "screenshot") || wln_icontains(s, "shotpick") ||
        wln_icontains(s, "shotdraw") || wln_icontains(s, "camera") ||
        wln_icontains(s, "snapshot"))
        return "\xf3\xb0\x84\x80"; /* 󰄀 */
    if (wln_icontains(s, "bluetooth") || wln_icontains(s, "bt-notify"))
        return "\xf3\xb0\x82\xaf"; /* 󰂯 */
    if (wln_icontains(s, "usb") || wln_icontains(s, "removable") ||
        wln_icontains(s, "flash"))
        return "\xf3\xb0\x95\x93"; /* 󰕓 */
    if (wln_icontains(s, "battery") || wln_icontains(s, "ac-adapter"))
        return critical ? "\xf3\xb0\x82\x83" : "\xf3\xb0\x81\xb9"; /* 󰂃 / 󰁹 */
    if (wln_icontains(s, "phone") || wln_icontains(s, "wllink") ||
        wln_icontains(s, "android"))
        return "\xf3\xb0\x84\x9c"; /* 󰄜 */
    if (wln_icontains(s, "vpn") || wln_icontains(s, "wireguard") ||
        wln_icontains(s, "security") || wln_icontains(s, "shield"))
        return "\xf3\xb0\x96\x82"; /* 󰖂 */
    if (wln_icontains(s, "wifi") || wln_icontains(s, "wi-fi") ||
        wln_icontains(s, "wireless") || wln_icontains(s, "network"))
        return "\xf3\xb0\x96\xa9"; /* 󰖩 */
    if (wln_icontains(s, "voice") || wln_icontains(s, "wlrec") ||
        wln_icontains(s, "record") || wln_icontains(s, "microphone") ||
        wln_icontains(s, "audio-input"))
        return "\xf3\xb0\x8d\xac"; /* 󰍬 */
    if (wln_icontains(s, "audio") || wln_icontains(s, "volume") ||
        wln_icontains(s, "sound") || wln_icontains(s, "pipewire"))
        return "\xf3\xb0\x95\xbe"; /* 󰕾 */
    if (wln_icontains(s, "display") || wln_icontains(s, "monitor") ||
        wln_icontains(s, "screen"))
        return "\xf3\xb0\x8d\xb9"; /* 󰍹 */
    if (wln_icontains(s, "power") || wln_icontains(s, "caffeine") ||
        wln_icontains(s, "awake") || wln_icontains(s, "sleep") ||
        wln_icontains(s, "suspend"))
        return "\xf3\xb0\x90\xa5"; /* 󰐥 */
    if (wln_icontains(s, "clipboard") || wln_icontains(s, "copy"))
        return "\xf3\xb0\x85\x8c"; /* 󰅌 */
    if (wln_icontains(s, "music") || wln_icontains(s, "spotify") ||
        wln_icontains(s, "ncspot") || wln_icontains(s, "mpv"))
        return "\xf3\xb0\x8e\x88"; /* 󰎈 */
    if (wln_icontains(s, "file") || wln_icontains(s, "wlfm") ||
        wln_icontains(s, "folder") || wln_icontains(s, "download"))
        return "\xf3\xb0\x89\x8b"; /* 󰉋 */
    if (wln_icontains(s, "mail") || wln_icontains(s, "email"))
        return "\xf3\xb0\x87\xae"; /* 󰇮 */
    if (wln_icontains(s, "chat") || wln_icontains(s, "discord") ||
        wln_icontains(s, "telegram") || wln_icontains(s, "slack") ||
        wln_icontains(s, "message"))
        return "\xf3\xb0\x8d\xa1"; /* 󰍡 */
    if (wln_icontains(s, "helium") || wln_icontains(s, "browser") ||
        wln_icontains(s, "firefox") || wln_icontains(s, "chromium") ||
        wln_icontains(s, "web"))
        return "\xf3\xb0\x96\x9f"; /* 󰖟 */
    if (wln_icontains(s, "update") || wln_icontains(s, "pacman") ||
        wln_icontains(s, "package"))
        return "\xf3\xb0\x8f\x97"; /* 󰏗 */
    if (wln_icontains(s, "error") || wln_icontains(s, "warning") ||
        wln_icontains(s, "alert") || wln_icontains(s, "critical"))
        return "\xf3\xb0\x80\xa6"; /* 󰀦 */
    return NULL;
}

static inline const char *wln_category_glyph(const char *icon_name, const char *app_name,
                                             const char *summary, bool critical) {
    bool is_path = icon_name && (icon_name[0] == '/' || strncmp(icon_name, "file://", 7) == 0);
    const char *g = NULL;
    if (!is_path) {
        g = wln_match_glyph_str(icon_name, critical);
        if (g) return g;
    }
    g = wln_match_glyph_str(app_name, critical);
    if (g) return g;
    g = wln_match_glyph_str(summary, critical);
    if (g) return g;
    if (is_path) {
        g = wln_match_glyph_str(icon_name, critical);
        if (g) return g;
    }
    return critical ? "\xf3\xb0\x80\xa6" : "\xf3\xb0\x82\x9a"; /* 󰀦 / 󰂚 */
}

#endif

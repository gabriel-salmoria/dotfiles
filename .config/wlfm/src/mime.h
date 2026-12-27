#ifndef WLFM_MIME_H
#define WLFM_MIME_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>

typedef struct MimeDB MimeDB;

typedef struct {
    char desktop_id[128];
    char name[128];
    char exec[512];
    bool terminal;
} DesktopApp;

MimeDB *mime_create(void);
void mime_destroy(MimeDB *mdb);

/* Fast extension hash lookup + optional magic-byte sniff for extensionless files. */
const char *mime_detect(MimeDB *mdb, const char *full_path, const char *basename, bool allow_sniff);

/* Returns up to max_apps DesktopApps suitable for opening mime (default first). */
int mime_apps_for_type(MimeDB *mdb, const char *mime, DesktopApp *out, int max_apps);

/* Returns the current default DesktopApp for mime, if configured/matched. */
bool mime_default_app(MimeDB *mdb, const char *mime, DesktopApp *out);

/* Lists all installed DesktopApps matching optional search query (alphabetical). */
int mime_all_apps(MimeDB *mdb, const char *query, DesktopApp *out, int max_apps);

/* Persists desktop_id as the default handler for mime in ~/.config/mimeapps.list
 * (follows symlink target cleanly so dotfiles symlinks remain intact). */
bool mime_set_default(MimeDB *mdb, const char *mime, const char *desktop_id);

/* Launches default app for file (or falls back to xdg-open). */
bool mime_open_file(MimeDB *mdb, const char *path, const char *mime);

/* Launches a specific DesktopApp with paths[0..count-1]. */
bool mime_launch_app(const DesktopApp *app, const char **paths, int count);

/* Spawns foot terminal in dir_path. */
void mime_open_terminal(const char *dir_path);

#endif

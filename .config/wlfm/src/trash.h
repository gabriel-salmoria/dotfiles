#ifndef WLFM_TRASH_H
#define WLFM_TRASH_H

#include "fs.h"
#include <stdbool.h>
#include <stddef.h>

/* Moves path to FreeDesktop Trash (home Trash or per-mount .Trash-$UID for USB drives).
 * If out_trash_info is non-NULL, writes the created .trashinfo path (for Undo). */
bool trash_move(const char *path, char *out_trash_info, size_t info_sz,
                char *err, size_t err_sz);

/* Populates dl with all trashed items from ~/.local/share/Trash + mounted drives' .Trash-$UID. */
bool trash_list(DirList *dl, MimeDB *mdb);

/* Restores a single trashed item (given its .trashinfo path) back to original location. */
bool trash_restore_by_info(const char *trash_info_path, char *out_restored, size_t out_sz,
                           char *err, size_t err_sz);

/* Permanently removes a single trashed item (files + info). */
bool trash_delete_item(const char *trash_info_path, char *err, size_t err_sz);

/* Empties home Trash and mounted drives' .Trash-$UID directories. */
bool trash_empty_all(char *err, size_t err_sz);

/* Returns ~/.local/share/Trash/files path (for inotify watching in Trash view). */
void trash_home_files_dir(char *out, size_t out_sz);

#endif

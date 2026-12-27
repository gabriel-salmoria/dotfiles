#ifndef WLFM_ARC_H
#define WLFM_ARC_H

#include "fs.h"
#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct ArcArchive ArcArchive;

bool arc_is_archive_path(const char *path, const char *mime);
bool arc_is_writable_path(const char *path);

ArcArchive *arc_open(const char *arc_path, const char *passphrase,
                     bool *needs_pass, char *err, size_t err_sz);
void arc_close(ArcArchive *arc);

const char *arc_path(const ArcArchive *arc);
const char *arc_format_tag(const ArcArchive *arc);
bool arc_is_writable(const ArcArchive *arc);
size_t arc_total_entries(const ArcArchive *arc);
uint64_t arc_total_bytes(const ArcArchive *arc);

/* Populates dl with the direct children of subpath ("" for archive root, "dir/sub" for nested). */
void arc_populate_dirlist(const ArcArchive *arc, const char *subpath, DirList *dl, MimeDB *mdb);

/* Extracts a single archive member to $XDG_RUNTIME_DIR/wlfm-preview-<pid>/ for instant opening. */
bool arc_extract_member_preview(const char *arc_path, const char *member_path,
                                const char *passphrase, char *out_tmp_path, size_t out_sz,
                                bool *needs_pass, char *err, size_t err_sz);

/* Extracts selected archive members (files or folder prefixes) into dest_dir safely. */
bool arc_extract_selected(const char *arc_path, char **members, int member_count,
                          const char *dest_dir, const char *passphrase,
                          const bool *cancel, int *done_out, char *err, size_t err_sz);

/* Streams existing entries + newly added host paths into atomic sibling temp archive. */
bool arc_modify_add(const char *arc_path, const char *target_subpath,
                    char **host_paths, int host_count, const char *passphrase,
                    const bool *cancel, char *err, size_t err_sz);

/* Streams all entries NOT matching deleted members/prefixes into atomic sibling temp archive. */
bool arc_modify_delete(const char *arc_path, char **members, int member_count,
                       const char *passphrase, const bool *cancel, char *err, size_t err_sz);

/* Removes temporary preview directory on app exit. */
void arc_cleanup_previews(void);

#endif

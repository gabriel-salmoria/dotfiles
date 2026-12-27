#ifndef WLFM_OPS_H
#define WLFM_OPS_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
    OP_NONE = 0,
    OP_COPY,
    OP_MOVE,
    OP_TRASH,
    OP_DELETE_PERM,
    OP_RESTORE_TRASH,
    OP_EMPTY_TRASH,
    OP_EXTRACT,
    OP_COMPRESS_ZIP,
    OP_COMPRESS_TARZST,
    OP_ARC_EXTRACT_SEL,
    OP_ARC_ADD,
    OP_ARC_DELETE,
} OpKind;

typedef enum {
    CONFLICT_PENDING = 0,
    CONFLICT_OVERWRITE,
    CONFLICT_RENAME,
    CONFLICT_SKIP,
    CONFLICT_CANCEL,
} ConflictChoice;

typedef struct {
    bool active;
    OpKind kind;
    char label[160];
    int items_done;
    int items_total;
    uint64_t bytes_done;
    uint64_t bytes_total;
    double speed_bps;

    bool waiting_conflict;
    char conflict_src[PATH_MAX];
    char conflict_dst[PATH_MAX];

    bool finished;
    bool had_error;
    char status_msg[256];
} OpProgress;

typedef struct OpsManager OpsManager;

OpsManager *ops_create(void);
void ops_destroy(OpsManager *om);

int ops_get_eventfd(const OpsManager *om);
void ops_drain_eventfd(OpsManager *om);

bool ops_start(OpsManager *om, OpKind kind, char **src_paths, int src_count, const char *dst_dir);
bool ops_start_arc(OpsManager *om, OpKind kind, const char *arc_path, const char *arc_subpath,
                   const char *passphrase, char **items, int count, const char *dst_dir);
void ops_cancel(OpsManager *om);
void ops_resolve_conflict(OpsManager *om, ConflictChoice choice, bool apply_all);
void ops_get_progress(OpsManager *om, OpProgress *out);
void ops_clear_finished(OpsManager *om);

/* Synchronous quick operations with Undo recording */
bool ops_rename_sync(OpsManager *om, const char *old_path, const char *new_name,
                     char *out_new_path, size_t out_sz, char *err, size_t err_sz);
bool ops_mkdir_sync(const char *parent_dir, const char *name,
                    char *out_path, size_t out_sz, char *err, size_t err_sz);
bool ops_mkfile_sync(const char *parent_dir, const char *name,
                     char *out_path, size_t out_sz, char *err, size_t err_sz);
bool ops_toggle_exec_sync(const char *path, bool make_exec, char *err, size_t err_sz);
bool ops_undo(OpsManager *om, char *msg, size_t msg_sz);
bool ops_can_undo(OpsManager *om);

/* Recursive directory size helpers (for Properties; stays on starting filesystem st_dev) */
typedef struct {
    uint64_t bytes;
    uint64_t disk_bytes;
    int files;
    int dirs;
    bool running;
    bool finished;
} DirStatsProgress;

void ops_dir_stats(const char *path, uint64_t *bytes_out, uint64_t *disk_bytes_out,
                   int *files_out, int *dirs_out);
bool ops_dir_stats_start(OpsManager *om, char **paths, int count);
void ops_dir_stats_cancel(OpsManager *om);
bool ops_dir_stats_get(OpsManager *om, DirStatsProgress *out);

#endif

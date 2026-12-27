#ifndef WLFM_FS_H
#define WLFM_FS_H

#include <limits.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>
#include <time.h>

typedef enum {
    SORT_NAME = 0,
    SORT_MODIFIED,
    SORT_SIZE,
    SORT_TYPE,
} SortMode;

typedef struct {
    char name[NAME_MAX + 1];
    char full_path[PATH_MAX];
    char mime[96];
    char icon_name[96];

    off_t size;
    time_t mtime;
    long mtime_nsec;
    mode_t mode;
    int dir_items; /* -1 if unknown / not a dir */

    bool is_dir;
    bool is_symlink;
    bool is_broken_link;
    bool is_hidden;
    bool is_exec;
    bool selected;
    bool is_trash_entry;
    bool is_archive_entry;

    /* Populated only in trash:/ view or Desktop Link entries */
    char trash_info_path[PATH_MAX];
    char orig_path[PATH_MAX];
    char del_date[32];
    char link_url[PATH_MAX];
} FileEntry;

typedef struct {
    char path[PATH_MAX];
    bool is_trash;
    bool is_search;

    FileEntry *all;
    size_t all_count;
    size_t all_cap;

    size_t *vis;       /* indices into all[] after hidden/filter & sort */
    size_t vis_count;
    size_t vis_cap;

    SortMode sort_mode;
    bool sort_asc;
    bool dirs_first;
    bool show_hidden;
    char filter[256];
} DirList;

typedef struct {
    int inotify_fd;
    int wd;
    char watched_path[PATH_MAX];
} FsWatcher;

typedef struct MimeDB MimeDB;

void dirlist_init(DirList *dl);
void dirlist_free(DirList *dl);
void dirlist_clear_entries(DirList *dl);
bool dirlist_push(DirList *dl, const FileEntry *e);

bool fs_load_dir(DirList *dl, const char *path, MimeDB *mdb, char *err, size_t err_sz);
bool fs_run_recursive_search(DirList *dl, const char *root_path, const char *query, MimeDB *mdb);
void dirlist_rebuild_view(DirList *dl);

typedef struct {
    char fstype[32];
    char mount_point[PATH_MAX];
    char device[256];
    uint64_t total_bytes;
    uint64_t free_bytes;
    uint64_t used_bytes;
    double used_frac;
    bool valid;
} FsVolumeInfo;

void fs_format_size(off_t bytes, char *out, size_t out_sz);
void fs_format_time(time_t t, char *out, size_t out_sz);
void fs_format_time_full(time_t t, char *out, size_t out_sz);
void fs_format_perms(mode_t mode, char *out, size_t out_sz);
bool fs_stat_times(const char *path, time_t *btime_out, time_t *mtime_out,
                   time_t *atime_out, uint64_t *disk_bytes_out);
bool fs_volume_info(const char *path, FsVolumeInfo *out);

/* Live directory auto-refresh via inotify */
bool fs_watch_init(FsWatcher *w);
void fs_watch_set(FsWatcher *w, const char *path);
void fs_watch_clear(FsWatcher *w);
bool fs_watch_drain(FsWatcher *w);
void fs_watch_destroy(FsWatcher *w);

#endif

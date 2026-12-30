#ifndef WLSET_UTIL_H
#define WLSET_UTIL_H

#include <stdbool.h>
#include <stddef.h>

void util_trim_ws(char *s);
void util_strip_ansi(char *s);
void util_cfg_path(char *out, size_t sz, const char *rel);
void util_bin_path(char *out, size_t sz, const char *bin);

bool util_write_atomic(const char *path, const char *data, size_t len);
bool util_write_temp_file(const char *prefix, const char *data, size_t len,
                          char *out_path, size_t out_sz);

void util_spawn_bg(char *const argv[]);
int  util_run_wait_rc(char *const argv[]);
char *util_run_capture_argv(char *const argv[]);

#endif

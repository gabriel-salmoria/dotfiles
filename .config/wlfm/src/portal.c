/*
 * wlfm-portal — Pure-C D-Bus FileChooser backend for xdg-desktop-portal.
 *
 * Implements org.freedesktop.impl.portal.FileChooser (OpenFile, SaveFile, SaveFiles)
 * and org.freedesktop.impl.portal.Request (Close) using libsystemd sd-bus.
 *
 * Zero extra dependencies. D-Bus auto-activated on demand; exits cleanly after 60s
 * with no open dialogs (0 MB idle).
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <systemd/sd-bus.h>
#include <time.h>
#include <unistd.h>

#define PORTAL_BUS_NAME "org.freedesktop.impl.portal.desktop.wlfm"
#define PORTAL_OBJ_PATH "/org/freedesktop/portal/desktop"
#define PORTAL_IFACE    "org.freedesktop.impl.portal.FileChooser"
#define REQUEST_IFACE   "org.freedesktop.impl.portal.Request"
#define FM1_BUS_NAME    "org.freedesktop.FileManager1"
#define FM1_OBJ_PATH    "/org/freedesktop/FileManager1"
#define FM1_IFACE       "org.freedesktop.FileManager1"
#define MAX_ACTIVE_REQS 16
#define IDLE_EXIT_MS    60000

typedef struct {
    bool active;
    char handle[256];
    sd_bus_message *call_msg;
    sd_bus_slot *req_slot;
    pid_t pid;
    int pipe_fd;
    char *out_buf;
    size_t out_len;
    size_t out_cap;
    /* For SaveFiles: base filenames to join with chosen directory */
    bool is_save_files;
    char **save_names;
    int save_name_count;
} ActiveReq;

static sd_bus *g_bus = NULL;
static ActiveReq g_reqs[MAX_ACTIVE_REQS];
static volatile sig_atomic_t g_running = 1;

static void on_sig(int s) { (void)s; g_running = 0; }

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;
}

static void percent_encode_file_uri(const char *path, char *out, size_t out_sz) {
    static const char hex[] = "0123456789ABCDEF";
    size_t j = 0;
    const char *pfx = "file://";
    for (size_t k = 0; pfx[k] && j + 1 < out_sz; k++) out[j++] = pfx[k];
    for (size_t i = 0; path[i] && j + 4 < out_sz; i++) {
        unsigned char c = (unsigned char)path[i];
        if (isalnum(c) || c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out[j++] = (char)c;
        } else {
            out[j++] = '%';
            out[j++] = hex[(c >> 4) & 0xf];
            out[j++] = hex[c & 0xf];
        }
    }
    out[j] = '\0';
}

static void strip_mnemonic(const char *in, char *out, size_t out_sz) {
    size_t j = 0;
    for (size_t i = 0; in && in[i] && j + 1 < out_sz; i++) {
        if (in[i] == '_') {
            if (in[i + 1] == '_') { out[j++] = '_'; i++; }
            continue;
        }
        out[j++] = in[i];
    }
    out[j] = '\0';
}

static void free_req(ActiveReq *r) {
    if (!r->active) return;
    if (r->req_slot) sd_bus_slot_unref(r->req_slot);
    if (r->call_msg) sd_bus_message_unref(r->call_msg);
    if (r->pipe_fd >= 0) close(r->pipe_fd);
    free(r->out_buf);
    for (int i = 0; i < r->save_name_count; i++) free(r->save_names[i]);
    free(r->save_names);
    memset(r, 0, sizeof(*r));
    r->pipe_fd = -1;
}

static void send_portal_reply(ActiveReq *r, uint32_t response, char **paths, int count) {
    sd_bus_message *reply = NULL;
    if (sd_bus_message_new_method_return(r->call_msg, &reply) < 0) return;

    sd_bus_message_append(reply, "u", response);
    sd_bus_message_open_container(reply, 'a', "{sv}");

    if (response == 0 && count > 0) {
        sd_bus_message_open_container(reply, 'e', "sv");
        sd_bus_message_append(reply, "s", "uris");
        sd_bus_message_open_container(reply, 'v', "as");
        sd_bus_message_open_container(reply, 'a', "s");
        char uri[PATH_MAX * 3];
        for (int i = 0; i < count; i++) {
            percent_encode_file_uri(paths[i], uri, sizeof(uri));
            sd_bus_message_append(reply, "s", uri);
        }
        sd_bus_message_close_container(reply);
        sd_bus_message_close_container(reply);
        sd_bus_message_close_container(reply);

        sd_bus_message_open_container(reply, 'e', "sv");
        sd_bus_message_append(reply, "s", "writable");
        sd_bus_message_open_container(reply, 'v', "b");
        int tr = 1;
        sd_bus_message_append(reply, "b", tr);
        sd_bus_message_close_container(reply);
        sd_bus_message_close_container(reply);
    }

    sd_bus_message_close_container(reply);
    sd_bus_send(g_bus, reply, NULL);
    sd_bus_message_unref(reply);
}

static int on_request_close(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)err;
    ActiveReq *r = ud;
    if (r->active && r->pid > 0) {
        kill(r->pid, SIGTERM);
        waitpid(r->pid, NULL, 0);
        r->pid = -1;
        send_portal_reply(r, 2, NULL, 0);
        free_req(r);
    }
    return sd_bus_reply_method_return(m, "");
}

static const sd_bus_vtable request_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Close", "", "", on_request_close, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static bool read_ay_string(sd_bus_message *m, char *out, size_t out_sz) {
    const void *ptr = NULL;
    size_t len = 0;
    if (sd_bus_message_read_array(m, 'y', &ptr, &len) <= 0) return false;
    while (len > 0 && ((const char *)ptr)[len - 1] == '\0') len--;
    if (len >= out_sz) len = out_sz - 1;
    memcpy(out, ptr, len);
    out[len] = '\0';
    return true;
}

static bool parse_one_filter(sd_bus_message *m, char *out, size_t out_sz) {
    if (sd_bus_message_enter_container(m, 'r', "sa(us)") <= 0) return false;
    const char *label = NULL;
    if (sd_bus_message_read(m, "s", &label) < 0) {
        sd_bus_message_exit_container(m);
        return false;
    }
    char pats[512] = {0};
    size_t plen = 0;
    if (sd_bus_message_enter_container(m, 'a', "(us)") > 0) {
        while (sd_bus_message_enter_container(m, 'r', "us") > 0) {
            uint32_t kind = 0;
            const char *pat = NULL;
            if (sd_bus_message_read(m, "us", &kind, &pat) >= 0 && pat && *pat) {
                (void)kind;
                size_t l = strlen(pat);
                if (plen + l + 2 < sizeof(pats)) {
                    if (plen > 0) pats[plen++] = ';';
                    memcpy(pats + plen, pat, l);
                    plen += l;
                    pats[plen] = '\0';
                }
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }
    sd_bus_message_exit_container(m);
    if (label && *label && pats[0]) {
        snprintf(out, out_sz, "%.90s|%.450s", label, pats);
        return true;
    }
    return false;
}

static void find_wlfm_bin(char *out, size_t out_sz) {
    char exe[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    if (n > 0) {
        exe[n] = '\0';
        char *sl = strrchr(exe, '/');
        if (sl) {
            *sl = '\0';
            snprintf(out, out_sz, "%.3900s/wlfm", exe);
            if (access(out, X_OK) == 0) return;
        }
    }
    const char *home = getenv("HOME");
    if (home) {
        snprintf(out, out_sz, "%.3900s/.local/bin/wlfm", home);
        if (access(out, X_OK) == 0) return;
    }
    snprintf(out, out_sz, "wlfm");
}

static int handle_chooser_call(sd_bus_message *m, int call_kind) {
    /* call_kind: 0=OpenFile, 1=SaveFile, 2=SaveFiles */
    const char *handle = NULL, *app_id = NULL, *parent_win = NULL, *title = NULL;
    if (sd_bus_message_read(m, "osss", &handle, &app_id, &parent_win, &title) < 0) {
        return sd_bus_reply_method_errnof(m, EINVAL, "Bad arguments");
    }
    (void)app_id; (void)parent_win;

    char accept_lbl[64] = {0}, cur_dir[PATH_MAX] = {0}, cur_name[NAME_MAX + 1] = {0};
    bool multiple = false, directory = (call_kind == 2);
    char filters[16][600];
    int nfilters = 0;
    char **save_names = NULL;
    int save_name_cnt = 0;

    if (sd_bus_message_enter_container(m, 'a', "{sv}") > 0) {
        while (sd_bus_message_enter_container(m, 'e', "sv") > 0) {
            const char *k = NULL;
            if (sd_bus_message_read(m, "s", &k) < 0) break;

            if (strcmp(k, "accept_label") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s) strip_mnemonic(s, accept_lbl, sizeof(accept_lbl));
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "multiple") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0) multiple = (b != 0);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "directory") == 0) {
                int b = 0;
                if (sd_bus_message_read(m, "v", "b", &b) >= 0) directory = (b != 0);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "current_name") == 0) {
                const char *s = NULL;
                if (sd_bus_message_read(m, "v", "s", &s) >= 0 && s) snprintf(cur_name, sizeof(cur_name), "%.255s", s);
                else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "current_folder") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "ay") > 0) {
                    read_ay_string(m, cur_dir, sizeof(cur_dir));
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "current_file") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "ay") > 0) {
                    char cf[PATH_MAX];
                    if (read_ay_string(m, cf, sizeof(cf)) && cf[0]) {
                        char *sl = strrchr(cf, '/');
                        if (sl) {
                            if (!cur_name[0] && sl[1]) snprintf(cur_name, sizeof(cur_name), "%.255s", sl + 1);
                            if (!cur_dir[0]) {
                                if (sl == cf) snprintf(cur_dir, sizeof(cur_dir), "/");
                                else { *sl = '\0'; snprintf(cur_dir, sizeof(cur_dir), "%s", cf); }
                            }
                        }
                    }
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "filters") == 0) {
                if (sd_bus_message_enter_container(m, 'v', "a(sa(us))") > 0) {
                    if (sd_bus_message_enter_container(m, 'a', "(sa(us))") > 0) {
                        while (nfilters < 16 && parse_one_filter(m, filters[nfilters], sizeof(filters[0]))) {
                            nfilters++;
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else if (strcmp(k, "files") == 0 && call_kind == 2) {
                if (sd_bus_message_enter_container(m, 'v', "aay") > 0) {
                    if (sd_bus_message_enter_container(m, 'a', "ay") > 0) {
                        char fn[NAME_MAX + 1];
                        while (read_ay_string(m, fn, sizeof(fn))) {
                            if (fn[0]) {
                                char **nn = realloc(save_names, (size_t)(save_name_cnt + 1) * sizeof(char *));
                                if (!nn) break;
                                save_names = nn;
                                save_names[save_name_cnt++] = strdup(fn);
                            }
                        }
                        sd_bus_message_exit_container(m);
                    }
                    sd_bus_message_exit_container(m);
                } else sd_bus_message_skip(m, "v");
            } else {
                sd_bus_message_skip(m, "v");
            }
            sd_bus_message_exit_container(m);
        }
        sd_bus_message_exit_container(m);
    }

    ActiveReq *slot = NULL;
    for (int i = 0; i < MAX_ACTIVE_REQS; i++) {
        if (!g_reqs[i].active) { slot = &g_reqs[i]; break; }
    }
    if (!slot) {
        for (int i = 0; i < save_name_cnt; i++) free(save_names[i]);
        free(save_names);
        return sd_bus_reply_method_errnof(m, EBUSY, "Too many active chooser dialogs");
    }

    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) {
        for (int i = 0; i < save_name_cnt; i++) free(save_names[i]);
        free(save_names);
        return sd_bus_reply_method_errnof(m, errno, "pipe failed");
    }

    const char *mode_arg = "open";
    if (call_kind == 1) mode_arg = "save";
    else if (directory) mode_arg = "dir";
    else if (multiple) mode_arg = "multi";

    char wlfm_bin[PATH_MAX];
    find_wlfm_bin(wlfm_bin, sizeof(wlfm_bin));

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        for (int i = 0; i < save_name_cnt; i++) free(save_names[i]);
        free(save_names);
        return sd_bus_reply_method_errnof(m, errno, "fork failed");
    }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[0]);
        close(pfd[1]);

        const char *argv[64];
        int argc = 0;
        argv[argc++] = wlfm_bin;
        argv[argc++] = "--chooser";
        argv[argc++] = mode_arg;
        argv[argc++] = "--null";
        if (title && *title) { argv[argc++] = "--title"; argv[argc++] = title; }
        if (accept_lbl[0])   { argv[argc++] = "--accept"; argv[argc++] = accept_lbl; }
        if (cur_dir[0])      { argv[argc++] = "--dir"; argv[argc++] = cur_dir; }
        if (cur_name[0])     { argv[argc++] = "--name"; argv[argc++] = cur_name; }
        for (int i = 0; i < nfilters && argc + 2 < 63; i++) {
            argv[argc++] = "--filter";
            argv[argc++] = filters[i];
        }
        argv[argc] = NULL;
        execvp(wlfm_bin, (char *const *)argv);
        _exit(127);
    }

    close(pfd[1]);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);

    slot->active = true;
    snprintf(slot->handle, sizeof(slot->handle), "%.255s", handle);
    slot->call_msg = sd_bus_message_ref(m);
    slot->pid = pid;
    slot->pipe_fd = pfd[0];
    slot->is_save_files = (call_kind == 2);
    slot->save_names = save_names;
    slot->save_name_count = save_name_cnt;

    sd_bus_add_object_vtable(g_bus, &slot->req_slot, slot->handle, REQUEST_IFACE, request_vtable, slot);
    return 1; /* reply will be sent asynchronously when child exits */
}

static int m_open_file(sd_bus_message *m, void *ud, sd_bus_error *err)  { (void)ud; (void)err; return handle_chooser_call(m, 0); }
static int m_save_file(sd_bus_message *m, void *ud, sd_bus_error *err)  { (void)ud; (void)err; return handle_chooser_call(m, 1); }
static int m_save_files(sd_bus_message *m, void *ud, sd_bus_error *err) { (void)ud; (void)err; return handle_chooser_call(m, 2); }

static const sd_bus_vtable chooser_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("OpenFile",  "osssa{sv}", "ua{sv}", m_open_file,  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFile",  "osssa{sv}", "ua{sv}", m_save_file,  SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SaveFiles", "osssa{sv}", "ua{sv}", m_save_files, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

/* ---------- org.freedesktop.FileManager1 ("Show in Folder") ---------- */

static void spawn_wlfm_detached(const char *arg_uri, bool open_props) {
    if (!arg_uri || !*arg_uri) return;
    char wlfm_bin[PATH_MAX];
    find_wlfm_bin(wlfm_bin, sizeof(wlfm_bin));

    pid_t p1 = fork();
    if (p1 < 0) return;
    if (p1 == 0) {
        pid_t p2 = fork();
        if (p2 == 0) {
            setsid();
            if (open_props) execl(wlfm_bin, wlfm_bin, "--props", arg_uri, (char *)NULL);
            else execl(wlfm_bin, wlfm_bin, arg_uri, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    waitpid(p1, NULL, 0);
}

static int handle_fm1_call(sd_bus_message *m, bool open_props) {
    char first_uri[PATH_MAX * 2] = {0};
    if (sd_bus_message_enter_container(m, 'a', "s") > 0) {
        const char *u = NULL;
        while (sd_bus_message_read(m, "s", &u) > 0) {
            if (!first_uri[0] && u && *u) snprintf(first_uri, sizeof(first_uri), "%.8000s", u);
        }
        sd_bus_message_exit_container(m);
    }
    const char *startup_id = NULL;
    sd_bus_message_read(m, "s", &startup_id);
    (void)startup_id;

    if (first_uri[0]) spawn_wlfm_detached(first_uri, open_props);
    return sd_bus_reply_method_return(m, "");
}

static int m_fm1_show_folders(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return handle_fm1_call(m, false);
}

static int m_fm1_show_items(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return handle_fm1_call(m, false);
}

static int m_fm1_show_props(sd_bus_message *m, void *ud, sd_bus_error *err) {
    (void)ud; (void)err;
    return handle_fm1_call(m, true);
}

static const sd_bus_vtable fm1_vtable[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("ShowFolders",        "ass", "", m_fm1_show_folders, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ShowItems",          "ass", "", m_fm1_show_items,   SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("ShowItemProperties", "ass", "", m_fm1_show_props,   SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END
};

static void finish_req(ActiveReq *r) {
    int status = 0;
    if (r->pid > 0) {
        waitpid(r->pid, &status, 0);
        r->pid = -1;
    }

    if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && r->out_len > 0) {
        /* Parse NUL-separated paths from wlfm stdout */
        int cap = 16, cnt = 0;
        char **paths = malloc((size_t)cap * sizeof(char *));
        size_t pos = 0;
        while (pos < r->out_len) {
            const char *s = r->out_buf + pos;
            size_t l = strnlen(s, r->out_len - pos);
            if (l > 0 && s[0] == '/') {
                if (cnt == cap) {
                    cap *= 2;
                    paths = realloc(paths, (size_t)cap * sizeof(char *));
                }
                paths[cnt++] = strndup(s, l);
            }
            pos += l + 1;
        }

        if (r->is_save_files && cnt >= 1 && r->save_name_count > 0) {
            char **joined = calloc((size_t)r->save_name_count, sizeof(char *));
            for (int i = 0; i < r->save_name_count; i++) {
                char full[PATH_MAX];
                snprintf(full, sizeof(full), "%.3800s/%.255s", paths[0], r->save_names[i]);
                joined[i] = strdup(full);
            }
            send_portal_reply(r, 0, joined, r->save_name_count);
            for (int i = 0; i < r->save_name_count; i++) free(joined[i]);
            free(joined);
        } else if (cnt > 0) {
            send_portal_reply(r, 0, paths, cnt);
        } else {
            send_portal_reply(r, 1, NULL, 0);
        }
        for (int i = 0; i < cnt; i++) free(paths[i]);
        free(paths);
    } else {
        send_portal_reply(r, 1, NULL, 0);
    }
    free_req(r);
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    for (int i = 0; i < MAX_ACTIVE_REQS; i++) g_reqs[i].pipe_fd = -1;

    if (sd_bus_open_user(&g_bus) < 0) {
        fprintf(stderr, "wlfm-portal: failed to open user bus\n");
        return 1;
    }

    sd_bus_slot *vslot = NULL;
    sd_bus_slot *fm1_slot = NULL;
    if (sd_bus_add_object_vtable(g_bus, &vslot, PORTAL_OBJ_PATH, PORTAL_IFACE, chooser_vtable, NULL) < 0 ||
        sd_bus_request_name(g_bus, PORTAL_BUS_NAME, SD_BUS_NAME_REPLACE_EXISTING) < 0) {
        fprintf(stderr, "wlfm-portal: failed to claim %s\n", PORTAL_BUS_NAME);
        sd_bus_unref(g_bus);
        return 1;
    }
    if (sd_bus_add_object_vtable(g_bus, &fm1_slot, FM1_OBJ_PATH, FM1_IFACE, fm1_vtable, NULL) >= 0) {
        sd_bus_request_name(g_bus, FM1_BUS_NAME, SD_BUS_NAME_REPLACE_EXISTING);
    }

    uint64_t last_active_ms = now_ms();

    while (g_running) {
        while (sd_bus_process(g_bus, NULL) > 0) {
            last_active_ms = now_ms();
        }
        sd_bus_flush(g_bus);

        struct pollfd fds[1 + MAX_ACTIVE_REQS];
        int map[1 + MAX_ACTIVE_REQS];
        int nfds = 0;

        fds[nfds].fd = sd_bus_get_fd(g_bus);
        fds[nfds].events = POLLIN;
        map[nfds++] = -1;

        int active_cnt = 0;
        for (int i = 0; i < MAX_ACTIVE_REQS; i++) {
            if (g_reqs[i].active && g_reqs[i].pipe_fd >= 0) {
                fds[nfds].fd = g_reqs[i].pipe_fd;
                fds[nfds].events = POLLIN;
                map[nfds++] = i;
                active_cnt++;
            }
        }

        int timeout_ms = 5000;
        if (active_cnt == 0) {
            uint64_t idle = now_ms() - last_active_ms;
            if (idle >= IDLE_EXIT_MS) break; /* Auto-exit cleanly for 0 MB idle! */
            uint64_t rem = IDLE_EXIT_MS - idle;
            timeout_ms = (rem < 5000) ? (int)rem : 5000;
        }

        int pr = poll(fds, (nfds_t)nfds, timeout_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;

        for (int k = 1; k < nfds; k++) {
            if (fds[k].revents & (POLLIN | POLLHUP | POLLERR)) {
                ActiveReq *r = &g_reqs[map[k]];
                bool eof = false;
                for (;;) {
                    if (r->out_len + 1024 >= r->out_cap) {
                        size_t nc = r->out_cap ? r->out_cap * 2 : 2048;
                        char *nb = realloc(r->out_buf, nc);
                        if (!nb) { eof = true; break; }
                        r->out_buf = nb;
                        r->out_cap = nc;
                    }
                    ssize_t n = read(r->pipe_fd, r->out_buf + r->out_len, r->out_cap - r->out_len - 1);
                    if (n > 0) {
                        r->out_len += (size_t)n;
                        r->out_buf[r->out_len] = '\0';
                    } else if (n == 0) {
                        eof = true;
                        break;
                    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
                        break;
                    } else {
                        eof = true;
                        break;
                    }
                }
                if (eof) {
                    last_active_ms = now_ms();
                    finish_req(r);
                }
            }
        }
    }

    for (int i = 0; i < MAX_ACTIVE_REQS; i++) {
        if (g_reqs[i].active) {
            if (g_reqs[i].pid > 0) kill(g_reqs[i].pid, SIGTERM);
            free_req(&g_reqs[i]);
        }
    }
    if (fm1_slot) sd_bus_slot_unref(fm1_slot);
    sd_bus_slot_unref(vslot);
    sd_bus_unref(g_bus);
    return 0;
}

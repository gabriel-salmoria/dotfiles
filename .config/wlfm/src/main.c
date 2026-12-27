/*
 * wlfm — Pure-Wayland File Explorer & XDG Portal File Chooser (Void Rose / DESIGN.md)
 */
#define _GNU_SOURCE
#include "arc.h"
#include "ui.h"
#include "wl_win.h"
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t g_running = 1;

static void on_sig(int sig) {
    (void)sig;
    g_running = 0;
}

static void parse_filter_arg(ChooserConfig *cc, const char *arg) {
    if (!arg || !*arg || cc->filter_count >= MAX_CHOOSER_FILTERS) return;
    ChooserFilter *f = &cc->filters[cc->filter_count++];
    const char *bar = strchr(arg, '|');
    if (bar) {
        size_t ll = (size_t)(bar - arg);
        if (ll >= sizeof(f->label)) ll = sizeof(f->label) - 1;
        memcpy(f->label, arg, ll);
        f->label[ll] = '\0';
        snprintf(f->patterns, sizeof(f->patterns), "%.511s", bar + 1);
    } else {
        snprintf(f->label, sizeof(f->label), "%.95s", arg);
        snprintf(f->patterns, sizeof(f->patterns), "%.511s", arg);
    }
}

int main(int argc, char **argv) {
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN);
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);

    /* Offscreen render mode for deterministic pixel audits:
     *   wlfm --render-shot <dir|file> <out.png> [grid|list|menu|props|apps|hidden|settings|symlinks|archive|typeahead|chooser-open|chooser-save] [W] [H] */
    if (argc >= 4 && strcmp(argv[1], "--render-shot") == 0) {
        const char *dir = argv[2];
        const char *out = argv[3];
        const char *mode = (argc >= 5) ? argv[4] : "grid";
        bool is_ch = (strncmp(mode, "chooser-", 8) == 0);
        bool is_arc = (strcmp(mode, "archive") == 0);
        int w = (argc >= 6) ? atoi(argv[5]) : (is_ch ? 920 : (is_arc ? 880 : (strcmp(mode, "grid") == 0 ? 762 : 1040)));
        int h = (argc >= 7) ? atoi(argv[6]) : (is_ch ? 600 : (is_arc ? 560 : (strcmp(mode, "grid") == 0 ? 824 : 680)));

        ChooserConfig cc = {0};
        const ChooserConfig *ccp = NULL;
        if (strcmp(mode, "chooser-open") == 0) {
            cc.mode = CHOOSER_OPEN;
            snprintf(cc.title, sizeof(cc.title), "Open File");
            snprintf(cc.accept_label, sizeof(cc.accept_label), "Open");
            parse_filter_arg(&cc, "Images|*.png;*.jpg;*.webp");
            parse_filter_arg(&cc, "All Files|*");
            ccp = &cc;
        } else if (strcmp(mode, "chooser-save") == 0) {
            cc.mode = CHOOSER_SAVE;
            snprintf(cc.title, sizeof(cc.title), "Save File");
            snprintf(cc.accept_label, sizeof(cc.accept_label), "Save");
            snprintf(cc.init_name, sizeof(cc.init_name), "audit_report.pdf");
            parse_filter_arg(&cc, "PDF Documents|*.pdf");
            parse_filter_arg(&cc, "All Files|*");
            ccp = &cc;
        }

        AppUI *ui = is_arc ? ui_create_archive(dir) : ui_create_ex(dir, ccp);
        if (!ui) return 1;
        bool ok = ui_render_offscreen_png(ui, w, h, 1.25, mode, out);
        ui_destroy(ui);
        arc_cleanup_previews();
        return ok ? 0 : 1;
    }

    ChooserConfig cc = {0};
    const char *start_dir = NULL;
    bool null_delim = false;
    bool open_props = false;
    bool force_archive = false;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--chooser") == 0 && i + 1 < argc) {
            const char *m = argv[++i];
            if (strcmp(m, "open") == 0) cc.mode = CHOOSER_OPEN;
            else if (strcmp(m, "multi") == 0) cc.mode = CHOOSER_OPEN_MULTI;
            else if (strcmp(m, "dir") == 0) cc.mode = CHOOSER_OPEN_DIR;
            else if (strcmp(m, "save") == 0) cc.mode = CHOOSER_SAVE;
        } else if (strcmp(argv[i], "--title") == 0 && i + 1 < argc) {
            snprintf(cc.title, sizeof(cc.title), "%.127s", argv[++i]);
        } else if (strcmp(argv[i], "--accept") == 0 && i + 1 < argc) {
            snprintf(cc.accept_label, sizeof(cc.accept_label), "%.63s", argv[++i]);
        } else if (strcmp(argv[i], "--dir") == 0 && i + 1 < argc) {
            start_dir = argv[++i];
        } else if (strcmp(argv[i], "--name") == 0 && i + 1 < argc) {
            snprintf(cc.init_name, sizeof(cc.init_name), "%.255s", argv[++i]);
        } else if (strcmp(argv[i], "--filter") == 0 && i + 1 < argc) {
            parse_filter_arg(&cc, argv[++i]);
        } else if (strcmp(argv[i], "--null") == 0) {
            null_delim = true;
        } else if (strcmp(argv[i], "--props") == 0) {
            open_props = true;
        } else if (strcmp(argv[i], "--archive") == 0) {
            force_archive = true;
            if (i + 1 < argc && argv[i + 1][0] != '-') start_dir = argv[++i];
        } else if (argv[i][0] != '-' && !start_dir) {
            start_dir = argv[i];
        }
    }

    bool is_chooser = (cc.mode != CHOOSER_NONE);
    if (is_chooser && cc.filter_count > 0) {
        /* Always ensure "All Files" escape hatch is available */
        bool has_all = false;
        for (int i = 0; i < cc.filter_count; i++) {
            if (strcmp(cc.filters[i].patterns, "*") == 0 || strstr(cc.filters[i].patterns, "*.*")) {
                has_all = true;
            }
        }
        if (!has_all) parse_filter_arg(&cc, "All Files|*");
    }

    AppUI *ui = (!is_chooser && force_archive && start_dir)
                ? ui_create_archive(start_dir)
                : ui_create_ex(start_dir, is_chooser ? &cc : NULL);
    if (!ui) {
        fprintf(stderr, "wlfm: failed to initialize UI\n");
        return 1;
    }
    if (open_props && !is_chooser) ui_open_properties(ui);

    bool is_arc_win = ui_is_archive_window(ui);
    const char *app_id = is_chooser ? "wlfm-chooser" : (is_arc_win ? "wlfm-archive" : "wlfm");
    int init_w = is_chooser ? 920 : (is_arc_win ? 880 : 1040);
    int init_h = is_chooser ? 600 : (is_arc_win ? 560 : 680);

    WlWinCallbacks cb = ui_window_callbacks();
    WlWin *win = wl_win_create(app_id,
                               (is_chooser && cc.title[0]) ? cc.title : "wlfm",
                               init_w, init_h, &cb, ui);
    if (!win) {
        fprintf(stderr, "wlfm: failed to connect to Wayland compositor\n");
        ui_destroy(ui);
        arc_cleanup_previews();
        return 1;
    }
    ui_attach_window(ui, win);

    enum {
        FD_WL = 0,
        FD_REPEAT,
        FD_INOTIFY,
        FD_UDISKS,
        FD_OPS,
        FD_THUMBS,
        FD_ANIM,
        FD_PICKER,
        FD_COUNT
    };

    while (g_running && wl_win_is_open(win)) {
        wl_win_maybe_render(win);
        wl_win_flush(win);

        struct pollfd fds[FD_COUNT] = {
            [FD_WL]      = { .fd = wl_win_get_fd(win),         .events = POLLIN },
            [FD_REPEAT]  = { .fd = wl_win_get_repeat_fd(win),  .events = POLLIN },
            [FD_INOTIFY] = { .fd = ui_get_inotify_fd(ui),      .events = POLLIN },
            [FD_UDISKS]  = { .fd = ui_get_udisks_fd(ui),       .events = POLLIN },
            [FD_OPS]     = { .fd = ui_get_ops_fd(ui),          .events = POLLIN },
            [FD_THUMBS]  = { .fd = ui_get_thumbs_fd(ui),       .events = POLLIN },
            [FD_ANIM]    = { .fd = ui_get_anim_fd(ui),         .events = POLLIN },
            [FD_PICKER]  = { .fd = ui_get_picker_fd(ui),       .events = POLLIN },
        };

        int pr = poll(fds, FD_COUNT, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (fds[FD_WL].revents & (POLLIN | POLLERR | POLLHUP)) {
            if (!wl_win_dispatch(win)) break;
        }
        if (fds[FD_REPEAT].revents & POLLIN)  wl_win_handle_repeat(win);
        if (fds[FD_INOTIFY].revents & POLLIN) ui_on_inotify(ui);
        if (fds[FD_UDISKS].revents & POLLIN)  ui_on_udisks(ui);
        if (fds[FD_OPS].revents & POLLIN)     ui_on_ops(ui);
        if (fds[FD_THUMBS].revents & POLLIN)  ui_on_thumbs(ui);
        if (fds[FD_ANIM].revents & POLLIN)    ui_on_anim_tick(ui);
        if (fds[FD_PICKER].revents & (POLLIN | POLLHUP | POLLERR)) ui_on_picker(ui);
    }

    int exit_code = 0;
    if (is_chooser) {
        char **res = NULL;
        int n = ui_get_chooser_results(ui, &res);
        if (n > 0) {
            for (int i = 0; i < n; i++) {
                fputs(res[i], stdout);
                fputc(null_delim ? '\0' : '\n', stdout);
                free(res[i]);
            }
            free(res);
            fflush(stdout);
            exit_code = 0;
        } else {
            exit_code = 1;
        }
    }

    wl_win_destroy(win);
    ui_destroy(ui);
    arc_cleanup_previews();
    return exit_code;
}

/*
 * polkit-wl — Minimal native Polkit authentication agent (~4 MB RSS idle vs 52 MB Qt6 agents).
 *
 * Uses official libpolkit-agent-1 (handles Arch polkit 125+ /run/polkit/agent-helper.socket natively),
 * zero GTK/Qt/Wayland loaded while idle. On auth request, spawns our Void Rose pure-Wayland
 * `syspick --askpass` prompt and immediately zeroes the password buffer after PAM handoff.
 */

#define _GNU_SOURCE
#define POLKIT_AGENT_I_KNOW_API_IS_SUBJECT_TO_CHANGE

#include <errno.h>
#include <polkit/polkit.h>
#include <polkitagent/polkitagent.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static GMainLoop *g_loop = NULL;

/* Spawn `syspick --askpass <message> <user> [--retry]` and read secret over pipe */
static bool prompt_password(const char *message, const char *user, bool retry,
                            char *out, size_t out_sz, bool *cancelled) {
    *cancelled = false;
    out[0] = '\0';

    int pfd[2];
    if (pipe(pfd) < 0) return false;

    const char *home = getenv("HOME");
    char bin[512];
    snprintf(bin, sizeof(bin), "%s/.local/bin/syspick", home ? home : "/home/gabs");

    pid_t pid = fork();
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        if (retry) {
            char *argv[] = { bin, "--askpass", (char *)message, (char *)user, "--retry", NULL };
            execv(bin, argv);
        } else {
            char *argv[] = { bin, "--askpass", (char *)message, (char *)user, NULL };
            execv(bin, argv);
        }
        _exit(127);
    }

    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); return false; }

    size_t pos = 0;
    ssize_t n;
    while (pos + 1 < out_sz && (n = read(pfd[0], out + pos, out_sz - 1 - pos)) > 0) {
        pos += (size_t)n;
    }
    out[pos] = '\0';
    close(pfd[0]);

    int st = 0;
    waitpid(pid, &st, 0);
    while (pos > 0 && (out[pos - 1] == '\n' || out[pos - 1] == '\r')) out[--pos] = '\0';

    if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) {
        explicit_bzero(out, out_sz);
        *cancelled = true;
        return false;
    }
    return true;
}

typedef struct {
    GTask *task;
    PolkitAgentSession *session;
    PolkitIdentity *identity;
    char *cookie;
    char *message;
    char *user;
    GCancellable *cancellable;
    gulong cancel_id;
    int attempts;
    bool retry_next;
    bool finished;
} AuthCtx;

static void auth_ctx_free(AuthCtx *ctx) {
    if (!ctx) return;
    if (ctx->cancellable && ctx->cancel_id) {
        g_cancellable_disconnect(ctx->cancellable, ctx->cancel_id);
    }
    if (ctx->session) g_object_unref(ctx->session);
    if (ctx->identity) g_object_unref(ctx->identity);
    if (ctx->cancellable) g_object_unref(ctx->cancellable);
    g_free(ctx->cookie);
    g_free(ctx->message);
    g_free(ctx->user);
    g_free(ctx);
}

static void start_session(AuthCtx *ctx);

static void on_session_request(PolkitAgentSession *session, gchar *request, gboolean echo_on, gpointer ud) {
    (void)request; (void)echo_on;
    AuthCtx *ctx = (AuthCtx *)ud;
    if (ctx->finished) return;

    char pass[256];
    bool cancelled = false;
    bool ok = prompt_password(ctx->message, ctx->user, ctx->retry_next, pass, sizeof(pass), &cancelled);
    if (!ok || cancelled) {
        explicit_bzero(pass, sizeof(pass));
        polkit_agent_session_cancel(session);
        if (!ctx->finished) {
            ctx->finished = true;
            g_task_return_new_error(ctx->task, POLKIT_ERROR, POLKIT_ERROR_CANCELLED, "Authentication cancelled");
            g_object_unref(ctx->task);
            auth_ctx_free(ctx);
        }
        return;
    }
    polkit_agent_session_response(session, pass);
    explicit_bzero(pass, sizeof(pass));
}

static void on_session_completed(PolkitAgentSession *session, gboolean gained_auth, gpointer ud) {
    (void)session;
    AuthCtx *ctx = (AuthCtx *)ud;
    if (ctx->finished) return;

    if (gained_auth) {
        ctx->finished = true;
        g_task_return_boolean(ctx->task, TRUE);
        g_object_unref(ctx->task);
        auth_ctx_free(ctx);
        return;
    }

    ctx->attempts++;
    if (ctx->attempts < 3 && !g_cancellable_is_cancelled(ctx->cancellable)) {
        ctx->retry_next = true;
        g_clear_object(&ctx->session);
        start_session(ctx);
        return;
    }

    ctx->finished = true;
    g_task_return_new_error(ctx->task, POLKIT_ERROR, POLKIT_ERROR_FAILED, "Authentication failed");
    g_object_unref(ctx->task);
    auth_ctx_free(ctx);
}

static void on_cancelled(GCancellable *c, gpointer ud) {
    (void)c;
    AuthCtx *ctx = (AuthCtx *)ud;
    if (ctx->session) polkit_agent_session_cancel(ctx->session);
}

static void start_session(AuthCtx *ctx) {
    ctx->session = polkit_agent_session_new(ctx->identity, ctx->cookie);
    g_signal_connect(ctx->session, "request",   G_CALLBACK(on_session_request), ctx);
    g_signal_connect(ctx->session, "completed", G_CALLBACK(on_session_completed), ctx);
    polkit_agent_session_initiate(ctx->session);
}

/* Custom PolkitAgentListener subclass */
#define POLKIT_WL_TYPE_LISTENER (polkit_wl_listener_get_type())
G_DECLARE_FINAL_TYPE(PolkitWlListener, polkit_wl_listener, POLKIT_WL, LISTENER, PolkitAgentListener)

struct _PolkitWlListener {
    PolkitAgentListener parent_instance;
};

G_DEFINE_TYPE(PolkitWlListener, polkit_wl_listener, POLKIT_AGENT_TYPE_LISTENER)

static void wl_initiate_authentication(PolkitAgentListener *listener,
                                       const gchar *action_id,
                                       const gchar *message,
                                       const gchar *icon_name,
                                       PolkitDetails *details,
                                       const gchar *cookie,
                                       GList *identities,
                                       GCancellable *cancellable,
                                       GAsyncReadyCallback callback,
                                       gpointer user_data) {
    (void)action_id; (void)icon_name; (void)details;
    GTask *task = g_task_new(listener, cancellable, callback, user_data);

    PolkitIdentity *chosen = NULL;
    const char *env_user = getenv("USER");
    for (GList *l = identities; l != NULL; l = l->next) {
        PolkitIdentity *id = POLKIT_IDENTITY(l->data);
        if (POLKIT_IS_UNIX_USER(id)) {
            if (!chosen) chosen = id;
            const gchar *uname = polkit_unix_user_get_name(POLKIT_UNIX_USER(id));
            if (env_user && uname && strcmp(uname, env_user) == 0) {
                chosen = id;
                break;
            }
        }
    }

    if (!chosen) {
        g_task_return_new_error(task, POLKIT_ERROR, POLKIT_ERROR_FAILED, "No Unix user identity available");
        g_object_unref(task);
        return;
    }

    AuthCtx *ctx = g_new0(AuthCtx, 1);
    ctx->task = task;
    ctx->identity = g_object_ref(chosen);
    ctx->cookie = g_strdup(cookie);
    ctx->message = g_strdup((message && message[0]) ? message : "Authentication required");
    const gchar *uname = POLKIT_IS_UNIX_USER(chosen) ? polkit_unix_user_get_name(POLKIT_UNIX_USER(chosen)) : "root";
    ctx->user = g_strdup(uname ? uname : "root");
    if (cancellable) {
        ctx->cancellable = g_object_ref(cancellable);
        ctx->cancel_id = g_cancellable_connect(cancellable, G_CALLBACK(on_cancelled), ctx, NULL);
    }
    start_session(ctx);
}

static gboolean wl_initiate_authentication_finish(PolkitAgentListener *listener,
                                                  GAsyncResult *res,
                                                  GError **error) {
    (void)listener;
    return g_task_propagate_boolean(G_TASK(res), error);
}

static void polkit_wl_listener_class_init(PolkitWlListenerClass *klass) {
    PolkitAgentListenerClass *lc = POLKIT_AGENT_LISTENER_CLASS(klass);
    lc->initiate_authentication = wl_initiate_authentication;
    lc->initiate_authentication_finish = wl_initiate_authentication_finish;
}

static void polkit_wl_listener_init(PolkitWlListener *self) {
    (void)self;
}

static void handle_sig(int sig) {
    (void)sig;
    if (g_loop) g_main_loop_quit(g_loop);
}

int main(void) {
    signal(SIGTERM, handle_sig);
    signal(SIGINT, handle_sig);

    GError *err = NULL;
    PolkitSubject *subject = polkit_unix_session_new_for_process_sync(getpid(), NULL, &err);
    if (!subject) {
        if (err) g_clear_error(&err);
        subject = polkit_unix_process_new_for_owner(getpid(), 0, getuid());
    }

    PolkitAgentListener *listener = g_object_new(POLKIT_WL_TYPE_LISTENER, NULL);
    gpointer handle = polkit_agent_listener_register(
        listener, POLKIT_AGENT_REGISTER_FLAGS_NONE, subject,
        "/org/voidrose/PolkitAgent", NULL, &err);
    g_object_unref(subject);

    if (!handle) {
        fprintf(stderr, "polkit-wl: failed to register agent: %s\n", err ? err->message : "unknown");
        if (err) g_error_free(err);
        g_object_unref(listener);
        return 1;
    }

    g_loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(g_loop);

    polkit_agent_listener_unregister(handle);
    g_main_loop_unref(g_loop);
    g_object_unref(listener);
    return 0;
}

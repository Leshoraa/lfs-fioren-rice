/*
 * fioren-portal — Ultra-lightweight on-demand XDG Desktop Portal
 * (FileChooser + OpenURI).
 * D-Bus activated for org.freedesktop.portal.Desktop, delegates file dialogs
 * to kdialog (Qt6, honoring qt6ct) with zenity fallback, opens directories in
 * pcmanfm-qt, opens HTTP/HTTPS URLs and custom OAuth schemes cleanly under
 * Wayland, and auto-exits after 60s idle (0 RAM when unused).
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <glib.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PORTAL_BUS_NAME   "org.freedesktop.portal.Desktop"
#define PORTAL_OBJ_PATH   "/org/freedesktop/portal/desktop"
#define PORTAL_FC_IFACE   "org.freedesktop.portal.FileChooser"
#define PORTAL_URI_IFACE  "org.freedesktop.portal.OpenURI"
#define PORTAL_REQ_IFACE  "org.freedesktop.portal.Request"
#define IDLE_EXIT_SEC     60

static const char *PORTAL_XML =
    "<node>"
    "  <interface name='org.freedesktop.portal.FileChooser'>"
    "    <method name='OpenFile'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='s' name='title' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <method name='SaveFile'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='s' name='title' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <method name='SaveFiles'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='s' name='title' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <property type='u' name='version' access='read'/>"
    "  </interface>"
    "  <interface name='org.freedesktop.portal.OpenURI'>"
    "    <method name='OpenURI'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='s' name='uri' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <method name='OpenFile'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='h' name='fd' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <method name='OpenDirectory'>"
    "      <arg type='s' name='parent_window' direction='in'/>"
    "      <arg type='h' name='fd' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='o' name='handle' direction='out'/>"
    "    </method>"
    "    <method name='SchemeSupported'>"
    "      <arg type='s' name='scheme' direction='in'/>"
    "      <arg type='a{sv}' name='options' direction='in'/>"
    "      <arg type='b' name='supported' direction='out'/>"
    "    </method>"
    "    <property type='u' name='version' access='read'/>"
    "  </interface>"
    "</node>";

static const char *REQ_XML =
    "<node>"
    "  <interface name='org.freedesktop.portal.Request'>"
    "    <method name='Close'/>"
    "    <signal name='Response'>"
    "      <arg type='u' name='response'/>"
    "      <arg type='a{sv}' name='results'/>"
    "    </signal>"
    "  </interface>"
    "</node>";

typedef struct {
    char *handle_path;
    char *sender;
    GIOChannel *stdout_ch;
    GString *out_buf;
    guint stdout_watch;
    guint reg_id;
    guint watch_id;
    guint idle_id;
    guint kill_id;
    guint stdout_grace_id;
    guint owner_watch_id;
    guint32 idle_code;
    GPid pid;
    int exit_status;
    bool child_done;
    bool stdout_done;
    bool finished;
    bool closed;
} PortalReq;

static GMainLoop *g_loop = NULL;
static GDBusConnection *g_conn = NULL;
static GDBusNodeInfo *g_portal_node = NULL;
static GDBusNodeInfo *g_req_node = NULL;
static guint g_fc_reg = 0;
static guint g_uri_reg = 0;
static guint g_owner_id = 0;
static guint g_active_reqs = 0;
static guint g_idle_timer = 0;
static guint g_sig_int = 0;
static guint g_sig_term = 0;
static guint64 g_seq = 1;
static GList *g_reqs = NULL;

static gboolean on_idle_exit(gpointer data) {
    (void)data;
    g_idle_timer = 0;
    if (g_active_reqs == 0 && g_loop)
        g_main_loop_quit(g_loop);
    return G_SOURCE_REMOVE;
}

static void schedule_idle_exit(void) {
    if (g_idle_timer) {
        g_source_remove(g_idle_timer);
        g_idle_timer = 0;
    }
    if (g_active_reqs == 0)
        g_idle_timer = g_timeout_add_seconds(IDLE_EXIT_SEC, on_idle_exit, NULL);
}

static void cancel_idle_exit(void) {
    if (g_idle_timer) {
        g_source_remove(g_idle_timer);
        g_idle_timer = 0;
    }
}

static char *sanitize_token(const char *s) {
    GString *gs = g_string_new("");
    for (const char *p = s ? s : ""; *p; p++) {
        if (g_ascii_isalnum(*p) || *p == '_')
            g_string_append_c(gs, *p);
        else
            g_string_append_c(gs, '_');
    }
    if (gs->len == 0) g_string_append(gs, "req");
    return g_string_free(gs, FALSE);
}

/* Strip any directory traversal from caller-provided save file names. */
static char *sanitize_save_name(const char *raw) {
    if (!raw || !raw[0]) return NULL;
    char *base = g_path_get_basename(raw);
    if (!base || !base[0] || !strcmp(base, ".") || !strcmp(base, "..") || !strcmp(base, "/")) {
        g_free(base);
        return NULL;
    }
    return base;
}

static char *make_handle_path(const char *sender, GVariant *opts) {
    char *tok = NULL;
    if (opts) {
        GVariant *vt = g_variant_lookup_value(opts, "handle_token", G_VARIANT_TYPE_STRING);
        if (vt) {
            tok = sanitize_token(g_variant_get_string(vt, NULL));
            g_variant_unref(vt);
        }
    }
    if (!tok)
        tok = g_strdup_printf("fioren_%llu", (unsigned long long)g_seq++);

    const char *raw_sender = (sender && sender[0] == ':') ? sender + 1 : (sender ? sender : "client");
    char *clean_sender = sanitize_token(raw_sender);
    char *path = g_strdup_printf("/org/freedesktop/portal/desktop/request/%s/%s", clean_sender, tok);
    g_free(clean_sender);
    g_free(tok);
    return path;
}

static char *variant_bytestring_dup(GVariant *opts, const char *key) {
    if (!opts) return NULL;
    GVariant *v = g_variant_lookup_value(opts, key, G_VARIANT_TYPE_BYTESTRING);
    if (!v) return NULL;
    gsize len = 0;
    const char *data = g_variant_get_fixed_array(v, &len, 1);
    char *out = NULL;
    if (data && len > 0) {
        size_t slen = strnlen(data, len);
        if (slen > 0) out = g_strndup(data, slen);
    }
    g_variant_unref(v);
    return out;
}

static void req_free(PortalReq *r) {
    if (!r) return;
    g_reqs = g_list_remove(g_reqs, r);
    if (r->idle_id) {
        g_source_remove(r->idle_id);
        r->idle_id = 0;
    }
    if (r->kill_id) {
        g_source_remove(r->kill_id);
        r->kill_id = 0;
    }
    if (r->stdout_grace_id) {
        g_source_remove(r->stdout_grace_id);
        r->stdout_grace_id = 0;
    }
    if (r->owner_watch_id) {
        g_bus_unwatch_name(r->owner_watch_id);
        r->owner_watch_id = 0;
    }
    if (r->watch_id) {
        g_source_remove(r->watch_id);
        r->watch_id = 0;
    }
    if (r->pid > 0) {
        kill(r->pid, SIGTERM);
        g_spawn_close_pid(r->pid);
        r->pid = 0;
    }
    if (r->reg_id && g_conn && !g_dbus_connection_is_closed(g_conn)) {
        g_dbus_connection_unregister_object(g_conn, r->reg_id);
    }
    r->reg_id = 0;
    if (r->stdout_watch) {
        g_source_remove(r->stdout_watch);
        r->stdout_watch = 0;
    }
    if (r->stdout_ch) {
        g_io_channel_unref(r->stdout_ch);
        r->stdout_ch = NULL;
    }
    if (r->out_buf) {
        g_string_free(r->out_buf, TRUE);
        r->out_buf = NULL;
    }
    g_free(r->handle_path);
    g_free(r->sender);
    g_free(r);
}

static void emit_response(PortalReq *r, guint32 code, char **uris, gsize nuris) {
    if (!g_conn || g_dbus_connection_is_closed(g_conn) || r->closed) return;
    GVariantBuilder res;
    g_variant_builder_init(&res, G_VARIANT_TYPE_VARDICT);
    if (code == 0 && uris && nuris > 0) {
        GVariantBuilder ub;
        g_variant_builder_init(&ub, G_VARIANT_TYPE_STRING_ARRAY);
        for (gsize i = 0; i < nuris; i++)
            g_variant_builder_add(&ub, "s", uris[i]);
        g_variant_builder_add(&res, "{sv}", "uris", g_variant_builder_end(&ub));
    }
    g_dbus_connection_emit_signal(
        g_conn,
        r->sender,
        r->handle_path,
        PORTAL_REQ_IFACE,
        "Response",
        g_variant_new("(ua{sv})", code, &res),
        NULL
    );
    g_dbus_connection_flush(g_conn, NULL, NULL, NULL);
}

static gboolean on_kill_escalate(gpointer user_data) {
    PortalReq *r = user_data;
    r->kill_id = 0;
    if (!r->finished && r->pid > 0)
        kill(r->pid, SIGKILL);
    return G_SOURCE_REMOVE;
}

static void cancel_picker_req(PortalReq *r) {
    if (!r || r->closed) return;
    r->closed = true;
    if (!r->finished && r->pid > 0) {
        kill(r->pid, SIGTERM);
        if (!r->kill_id)
            r->kill_id = g_timeout_add_seconds(2, on_kill_escalate, r);
    }
}

static void on_req_owner_vanished(GDBusConnection *conn, const char *name, gpointer user_data) {
    (void)conn; (void)name;
    PortalReq *r = user_data;
    cancel_picker_req(r);
}

static void on_req_method(GDBusConnection *conn, const char *sender, const char *path,
                          const char *iface, const char *method, GVariant *params,
                          GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)path; (void)iface; (void)params;
    PortalReq *r = user_data;
    if (!strcmp(method, "Close")) {
        /* Only the bus client that opened this request may close/cancel it. */
        if (!sender || !r->sender || strcmp(sender, r->sender) != 0) {
            g_dbus_method_invocation_return_error(
                inv, G_DBUS_ERROR, G_DBUS_ERROR_ACCESS_DENIED, "Not request owner");
            return;
        }
        cancel_picker_req(r);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
}

static const GDBusInterfaceVTable g_req_vtable = {
    .method_call = on_req_method,
};

static void maybe_finish_picker(PortalReq *r) {
    if (!r->child_done || !r->stdout_done || r->finished) return;
    r->finished = true;

    GPtrArray *uris = g_ptr_array_new_with_free_func(g_free);
    guint32 code = 1;
    if (!r->closed && g_spawn_check_wait_status(r->exit_status, NULL) &&
        r->out_buf && r->out_buf->len > 0) {
        char **lines = g_strsplit(r->out_buf->str, "\n", -1);
        for (int i = 0; lines && lines[i]; i++) {
            char *line = lines[i];
            gsize ln = strlen(line);
            while (ln > 0 && (line[ln - 1] == '\r' || line[ln - 1] == '\n'))
                line[--ln] = '\0';
            if (!line[0]) continue;
            char *uri = g_filename_to_uri(line, NULL, NULL);
            if (uri) g_ptr_array_add(uris, uri);
        }
        g_strfreev(lines);
        if (uris->len > 0) code = 0;
    }

    emit_response(r, code, (char **)uris->pdata, uris->len);
    g_ptr_array_free(uris, TRUE);
    req_free(r);
    if (g_active_reqs > 0) g_active_reqs--;
    schedule_idle_exit();
}

static gboolean on_picker_stdout(GIOChannel *ch, GIOCondition cond, gpointer user_data) {
    PortalReq *r = user_data;
    char chunk[4096];
    gsize nread = 0;
    for (;;) {
        GError *err = NULL;
        GIOStatus st = g_io_channel_read_chars(ch, chunk, sizeof(chunk), &nread, &err);
        g_clear_error(&err);
        if (nread > 0 && r->out_buf && r->out_buf->len < 4 * 1024 * 1024)
            g_string_append_len(r->out_buf, chunk, (gssize)nread);
        if (st == G_IO_STATUS_NORMAL) continue;
        if (st == G_IO_STATUS_AGAIN && !(cond & (G_IO_HUP | G_IO_ERR | G_IO_NVAL)))
            return G_SOURCE_CONTINUE;
        break;
    }
    r->stdout_watch = 0;
    g_io_channel_unref(r->stdout_ch);
    r->stdout_ch = NULL;
    r->stdout_done = true;
    maybe_finish_picker(r);
    return G_SOURCE_REMOVE;
}

static gboolean on_stdout_grace_timeout(gpointer user_data) {
    PortalReq *r = user_data;
    r->stdout_grace_id = 0;
    if (r->finished) return G_SOURCE_REMOVE;
    /* A grandchild inherited kdialog stdout: detach watch so PortalReq & idle exit never leak. */
    if (r->stdout_watch) {
        g_source_remove(r->stdout_watch);
        r->stdout_watch = 0;
    }
    if (r->stdout_ch) {
        g_io_channel_unref(r->stdout_ch);
        r->stdout_ch = NULL;
    }
    r->stdout_done = true;
    maybe_finish_picker(r);
    return G_SOURCE_REMOVE;
}

static void on_child_exit(GPid pid, gint status, gpointer user_data) {
    PortalReq *r = user_data;
    r->watch_id = 0;
    if (r->kill_id) {
        g_source_remove(r->kill_id);
        r->kill_id = 0;
    }
    g_spawn_close_pid(pid);
    r->pid = 0;
    r->exit_status = status;
    r->child_done = true;
    if (!r->stdout_done && !r->stdout_grace_id)
        r->stdout_grace_id = g_timeout_add(500, on_stdout_grace_timeout, r);
    maybe_finish_picker(r);
}

static gboolean emit_deferred_response_idle(gpointer user_data) {
    PortalReq *r = user_data;
    r->idle_id = 0;
    r->finished = true;
    emit_response(r, r->idle_code, NULL, 0);
    req_free(r);
    if (g_active_reqs > 0) g_active_reqs--;
    schedule_idle_exit();
    return G_SOURCE_REMOVE;
}

static char *find_binary_with_fallbacks(const char *name, const char *const *extra) {
    if (extra) {
        for (int i = 0; extra[i]; i++) {
            if (access(extra[i], X_OK) == 0) return g_strdup(extra[i]);
        }
    }
    const char *home = g_get_home_dir();
    if (home && home[0]) {
        char *local = g_build_filename(home, ".local", "bin", name, NULL);
        if (access(local, X_OK) == 0) return local;
        g_free(local);
    }
    char *p = g_find_program_in_path(name);
    if (p) return p;
    if (home && home[0]) {
        char *nixp = g_build_filename(home, ".nix-profile", "bin", name, NULL);
        if (access(nixp, X_OK) == 0) return nixp;
        g_free(nixp);
    }
    return NULL;
}

static char *find_pcmanfm_qt(void) {
    static const char *const cands[] = { "/usr/bin/pcmanfm-qt", "/usr/local/bin/pcmanfm-qt", NULL };
    char *p = find_binary_with_fallbacks("pcmanfm-qt", cands);
    return p ? p : g_strdup("pcmanfm-qt");
}

static char *find_file_picker(bool *out_is_kdialog) {
    static const char *const kd_cands[] = { "/usr/bin/kdialog", "/usr/local/bin/kdialog", NULL };
    char *kd = find_binary_with_fallbacks("kdialog", kd_cands);
    if (kd) {
        *out_is_kdialog = true;
        return kd;
    }
    static const char *const zn_cands[] = { "/usr/bin/zenity", "/usr/local/bin/zenity", NULL };
    char *zn = find_binary_with_fallbacks("zenity", zn_cands);
    *out_is_kdialog = false;
    return zn;
}

static char *find_fioren_view(void) {
    static const char *const cands[] = { "/usr/bin/fioren-view", "/usr/local/bin/fioren-view", NULL };
    return find_binary_with_fallbacks("fioren-view", cands);
}

static char *find_xdg_open(void) {
    static const char *const cands[] = { "/usr/local/bin/xdg-open", "/usr/bin/xdg-open", NULL };
    return find_binary_with_fallbacks("xdg-open", cands);
}

static void detach_child_setup(gpointer user_data) {
    (void)user_data;
    setsid();
}

static bool spawn_detached_argv(char **argv) {
    if (!argv || !argv[0]) return false;
    GError *err = NULL;
    gboolean ok = g_spawn_async(
        NULL, argv, NULL,
        G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
        detach_child_setup, NULL, NULL, &err);
    g_clear_error(&err);
    return ok == TRUE;
}

/* Resolve a Wayland-ready browser, prioritizing ~/.local/bin/falkon. */
static char *find_wayland_browser(void) {
    const char *home = g_get_home_dir();
    const char *env_b = g_getenv("BROWSER");
    if (env_b && env_b[0]) {
        char **parts = g_strsplit(env_b, ":", -1);
        for (int i = 0; parts && parts[i]; i++) {
            const char *cand = parts[i];
            if (!cand[0] || !strcmp(cand, "xdg-open")) continue;
            if (cand[0] == '/') {
                if (access(cand, X_OK) == 0) {
                    char *res = g_strdup(cand);
                    g_strfreev(parts);
                    return res;
                }
                continue;
            }
            char *found = find_binary_with_fallbacks(cand, NULL);
            if (found) {
                g_strfreev(parts);
                return found;
            }
        }
        g_strfreev(parts);
    }
    if (home && home[0]) {
        static const char *const local_wrappers[] = { "falkon", NULL };
        for (int i = 0; local_wrappers[i]; i++) {
            char *wrap = g_build_filename(home, ".local", "bin", local_wrappers[i], NULL);
            if (access(wrap, X_OK) == 0) return wrap;
            g_free(wrap);
        }
    }
    static const char *const browsers[] = {
        "falkon", "chromium", "google-chrome", "brave", "librewolf", NULL
    };
    for (int i = 0; browsers[i]; i++) {
        char *found = find_binary_with_fallbacks(browsers[i], NULL);
        if (found) return found;
    }
    return NULL;
}

static bool has_media_ext(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot || !dot[1]) return false;
    static const char *const exts[] = {
        "png", "jpg", "jpeg", "webp", "gif", "bmp", "avif", "svg", "ico",
        "mp4", "mkv", "webm", "mov", "avi", "m4v", NULL
    };
    for (int i = 0; exts[i]; i++) {
        if (g_ascii_strcasecmp(dot + 1, exts[i]) == 0) return true;
    }
    return false;
}

static bool has_html_ext(const char *path) {
    const char *dot = strrchr(path, '.');
    if (!dot || !dot[1]) return false;
    return g_ascii_strcasecmp(dot + 1, "html") == 0 ||
           g_ascii_strcasecmp(dot + 1, "htm") == 0 ||
           g_ascii_strcasecmp(dot + 1, "xhtml") == 0;
}

/* Scan all desktop entries for x-scheme-handler/<scheme> so custom OAuth callbacks
 * work even on minimal LFS systems without update-desktop-database / mimeinfo.cache. */
static GAppInfo *find_app_for_scheme(const char *scheme) {
    if (!scheme || !scheme[0]) return NULL;
    GAppInfo *def = g_app_info_get_default_for_uri_scheme(scheme);
    if (def) return def;

    char *mime = g_strdup_printf("x-scheme-handler/%s", scheme);
    GList *all = g_app_info_get_all();
    GAppInfo *match = NULL;
    for (GList *l = all; l && !match; l = l->next) {
        GAppInfo *app = G_APP_INFO(l->data);
        const char *const *types = g_app_info_get_supported_types(app);
        for (int i = 0; types && types[i]; i++) {
            if (g_ascii_strcasecmp(types[i], mime) == 0) {
                match = g_object_ref(app);
                break;
            }
        }
    }
    g_list_free_full(all, g_object_unref);
    g_free(mime);
    return match;
}

static bool open_local_path(const char *path, bool force_dir) {
    if (!path || path[0] != '/') return false;
    struct stat st;
    if (stat(path, &st) != 0) return false;

    if (force_dir) {
        char *dir = S_ISDIR(st.st_mode) ? g_strdup(path) : g_path_get_dirname(path);
        char *fm = find_pcmanfm_qt();
        char *argv[] = { fm, dir, NULL };
        bool ok = spawn_detached_argv(argv);
        g_free(fm);
        g_free(dir);
        return ok;
    }
    if (S_ISDIR(st.st_mode)) {
        char *fm = find_pcmanfm_qt();
        char *argv[] = { fm, (char *)path, NULL };
        bool ok = spawn_detached_argv(argv);
        g_free(fm);
        return ok;
    }
    if (has_media_ext(path)) {
        char *viewer = find_fioren_view();
        if (viewer) {
            char *argv[] = { viewer, (char *)path, NULL };
            bool ok = spawn_detached_argv(argv);
            g_free(viewer);
            if (ok) return true;
        }
    }
    if (has_html_ext(path)) {
        char *browser = find_wayland_browser();
        if (browser) {
            char *uri = g_filename_to_uri(path, NULL, NULL);
            char *argv[] = { browser, uri ? uri : (char *)path, NULL };
            bool ok = spawn_detached_argv(argv);
            g_free(uri);
            g_free(browser);
            if (ok) return true;
        }
    }
    char *uri = g_filename_to_uri(path, NULL, NULL);
    if (uri) {
        GError *err = NULL;
        gboolean ok = g_app_info_launch_default_for_uri(uri, NULL, &err);
        g_clear_error(&err);
        g_free(uri);
        if (ok) return true;
    }
    char *xo = find_xdg_open();
    if (xo) {
        char *argv[] = { xo, (char *)path, NULL };
        bool ok = spawn_detached_argv(argv);
        g_free(xo);
        return ok;
    }
    return false;
}

static bool extract_valid_scheme(const char *uri, char *scheme_out, size_t cap) {
    if (!uri || !uri[0]) return false;
    size_t len = strlen(uri);
    if (len == 0 || len > 8192) return false;
    for (size_t i = 0; i < len; i++) {
        unsigned char c = (unsigned char)uri[i];
        if (c < 0x20 || c == 0x7f) return false;
    }
    const char *colon = strchr(uri, ':');
    if (!colon || colon == uri) return false;
    size_t slen = (size_t)(colon - uri);
    if (slen >= cap || !g_ascii_isalpha(uri[0])) return false;
    for (size_t i = 0; i < slen; i++) {
        char c = uri[i];
        if (!(g_ascii_isalnum(c) || c == '+' || c == '-' || c == '.'))
            return false;
        scheme_out[i] = g_ascii_tolower(c);
    }
    scheme_out[slen] = 0;
    return true;
}

static bool open_uri_target(const char *uri) {
    char scheme[64];
    if (!extract_valid_scheme(uri, scheme, sizeof(scheme)))
        return false;

    if (!strcmp(scheme, "http") || !strcmp(scheme, "https")) {
        char *browser = find_wayland_browser();
        if (browser) {
            char *argv[] = { browser, (char *)uri, NULL };
            bool ok = spawn_detached_argv(argv);
            g_free(browser);
            if (ok) return true;
        }
        char *xo = find_xdg_open();
        if (xo) {
            char *argv[] = { xo, (char *)uri, NULL };
            bool ok = spawn_detached_argv(argv);
            g_free(xo);
            return ok;
        }
        return false;
    }

    if (!strcmp(scheme, "file")) {
        char *path = g_filename_from_uri(uri, NULL, NULL);
        if (!path) return false;
        bool ok = open_local_path(path, false);
        g_free(path);
        return ok;
    }

    GAppInfo *app = find_app_for_scheme(scheme);
    if (app) {
        GList uris = { .data = (gpointer)uri, .next = NULL, .prev = NULL };
        GError *err = NULL;
        gboolean ok = g_app_info_launch_uris(app, &uris, NULL, &err);
        g_clear_error(&err);
        g_object_unref(app);
        if (ok) return true;
    }

    char *xo = find_xdg_open();
    if (xo) {
        char *argv[] = { xo, (char *)uri, NULL };
        bool ok = spawn_detached_argv(argv);
        g_free(xo);
        return ok;
    }
    return false;
}

static bool finish_uri_request(GDBusConnection *conn, const char *sender,
                               GVariant *opts, GDBusMethodInvocation *inv,
                               bool launched) {
    PortalReq *r = g_new0(PortalReq, 1);
    r->handle_path = make_handle_path(sender, opts);
    r->sender = g_strdup(sender);
    r->idle_code = launched ? 0 : 2;

    GError *err = NULL;
    r->reg_id = g_dbus_connection_register_object(
        conn, r->handle_path, g_req_node->interfaces[0], &g_req_vtable, r, NULL, &err);
    if (err || r->reg_id == 0) {
        g_clear_error(&err);
        req_free(r);
        g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "register handle failed");
        return false;
    }

    g_reqs = g_list_prepend(g_reqs, r);
    cancel_idle_exit();
    g_active_reqs++;
    g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", r->handle_path));
    r->idle_id = g_idle_add(emit_deferred_response_idle, r);
    return true;
}

static void on_open_uri_method(GDBusConnection *conn, const char *sender, const char *path,
                               const char *iface, const char *method, GVariant *params,
                               GDBusMethodInvocation *inv, gpointer user_data) {
    (void)path; (void)iface; (void)user_data;

    if (!strcmp(method, "SchemeSupported")) {
        const char *scheme_raw = NULL;
        GVariant *opts = NULL;
        g_variant_get(params, "(&s@a{sv})", &scheme_raw, &opts);
        if (opts) g_variant_unref(opts);

        gboolean supported = FALSE;
        if (scheme_raw && scheme_raw[0]) {
            char *lc = g_ascii_strdown(scheme_raw, -1);
            if (!strcmp(lc, "http") || !strcmp(lc, "https") || !strcmp(lc, "file")) {
                supported = TRUE;
            } else {
                GAppInfo *app = find_app_for_scheme(lc);
                if (app) {
                    supported = TRUE;
                    g_object_unref(app);
                }
            }
            g_free(lc);
        }
        g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", supported));
        return;
    }

    if (!strcmp(method, "OpenURI")) {
        const char *parent = NULL, *uri = NULL;
        GVariant *opts = NULL;
        g_variant_get(params, "(&s&s@a{sv})", &parent, &uri, &opts);
        (void)parent;
        bool ok = open_uri_target(uri);
        finish_uri_request(conn, sender, opts, inv, ok);
        if (opts) g_variant_unref(opts);
        return;
    }

    if (!strcmp(method, "OpenFile") || !strcmp(method, "OpenDirectory")) {
        const char *parent = NULL;
        gint32 fd_idx = -1;
        GVariant *opts = NULL;
        g_variant_get(params, "(&sh@a{sv})", &parent, &fd_idx, &opts);
        (void)parent;

        bool ok = false;
        GDBusMessage *msg = g_dbus_method_invocation_get_message(inv);
        GUnixFDList *fd_list = msg ? g_dbus_message_get_unix_fd_list(msg) : NULL;
        if (fd_list && fd_idx >= 0 && fd_idx < g_unix_fd_list_get_length(fd_list)) {
            int fd = g_unix_fd_list_get(fd_list, fd_idx, NULL);
            if (fd >= 0) {
                char proc_link[64], target[PATH_MAX];
                snprintf(proc_link, sizeof(proc_link), "/proc/self/fd/%d", fd);
                ssize_t n = readlink(proc_link, target, sizeof(target) - 1);
                close(fd);
                if (n > 0) {
                    target[n] = 0;
                    ok = open_local_path(target, !strcmp(method, "OpenDirectory"));
                }
            }
        }
        finish_uri_request(conn, sender, opts, inv, ok);
        if (opts) g_variant_unref(opts);
        return;
    }

    g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
}

static void on_portal_method(GDBusConnection *conn, const char *sender, const char *path,
                             const char *iface, const char *method, GVariant *params,
                             GDBusMethodInvocation *inv, gpointer user_data) {
    (void)path; (void)iface; (void)user_data;
    const char *parent = NULL, *title = NULL;
    GVariant *opts = NULL;
    g_variant_get(params, "(&s&s@a{sv})", &parent, &title, &opts);
    (void)parent;

    bool is_save = !strcmp(method, "SaveFile");
    bool is_save_files = !strcmp(method, "SaveFiles");
    bool multiple = false, directory = is_save_files;

    if (opts && !is_save && !is_save_files) {
        GVariant *vm = g_variant_lookup_value(opts, "multiple", G_VARIANT_TYPE_BOOLEAN);
        if (vm) { multiple = g_variant_get_boolean(vm); g_variant_unref(vm); }
        GVariant *vd = g_variant_lookup_value(opts, "directory", G_VARIANT_TYPE_BOOLEAN);
        if (vd) { directory = g_variant_get_boolean(vd); g_variant_unref(vd); }
    }

    char *start_dir = variant_bytestring_dup(opts, "current_folder");
    char *save_name = NULL;
    if (is_save) {
        if (opts) {
            GVariant *vn = g_variant_lookup_value(opts, "current_name", G_VARIANT_TYPE_STRING);
            if (vn) {
                save_name = sanitize_save_name(g_variant_get_string(vn, NULL));
                g_variant_unref(vn);
            }
        }
        char *cur_file = variant_bytestring_dup(opts, "current_file");
        if (cur_file) {
            if (!start_dir) {
                char *dir = g_path_get_dirname(cur_file);
                if (dir && strcmp(dir, ".") != 0) start_dir = dir;
                else g_free(dir);
            }
            if (!save_name) {
                save_name = sanitize_save_name(cur_file);
            }
            g_free(cur_file);
        }
    }

    bool is_kdialog = false;
    char *picker = find_file_picker(&is_kdialog);
    if (!picker) {
        if (opts) g_variant_unref(opts);
        g_free(start_dir);
        g_free(save_name);
        g_dbus_method_invocation_return_error(
            inv, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "no file picker found (install kdialog or zenity)");
        return;
    }

    PortalReq *r = g_new0(PortalReq, 1);
    r->handle_path = make_handle_path(sender, opts);
    r->sender = g_strdup(sender);
    r->out_buf = g_string_new(NULL);
    if (opts) g_variant_unref(opts);

    GError *err = NULL;
    r->reg_id = g_dbus_connection_register_object(
        conn, r->handle_path, g_req_node->interfaces[0], &g_req_vtable, r, NULL, &err);
    if (err || r->reg_id == 0) {
        g_clear_error(&err);
        g_free(picker);
        g_free(start_dir);
        g_free(save_name);
        req_free(r);
        g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "register handle failed");
        return;
    }

    g_reqs = g_list_prepend(g_reqs, r);
    cancel_idle_exit();
    g_active_reqs++;
    g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", r->handle_path));

    const char *base_dir = (start_dir && start_dir[0] && g_file_test(start_dir, G_FILE_TEST_IS_DIR))
                           ? start_dir : g_get_home_dir();
    char *target_path = (is_save && save_name && save_name[0])
                        ? g_build_filename(base_dir, save_name, NULL)
                        : g_strdup(base_dir);

    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(argv, picker);
    if (is_kdialog) {
        if (title && title[0]) {
            g_ptr_array_add(argv, g_strdup("--title"));
            g_ptr_array_add(argv, g_strdup(title));
        }
        if (is_save) {
            g_ptr_array_add(argv, g_strdup("--getsavefilename"));
            g_ptr_array_add(argv, target_path);
        } else if (directory) {
            g_ptr_array_add(argv, g_strdup("--getexistingdirectory"));
            g_ptr_array_add(argv, target_path);
        } else {
            if (multiple) {
                g_ptr_array_add(argv, g_strdup("--multiple"));
                g_ptr_array_add(argv, g_strdup("--separate-output"));
            }
            g_ptr_array_add(argv, g_strdup("--getopenfilename"));
            g_ptr_array_add(argv, target_path);
        }
    } else {
        g_ptr_array_add(argv, g_strdup("--file-selection"));
        if (title && title[0])
            g_ptr_array_add(argv, g_strdup_printf("--title=%s", title));
        if (is_save) {
            g_ptr_array_add(argv, g_strdup("--save"));
            g_ptr_array_add(argv, g_strdup("--confirm-overwrite"));
        } else if (directory) {
            g_ptr_array_add(argv, g_strdup("--directory"));
        } else if (multiple) {
            g_ptr_array_add(argv, g_strdup("--multiple"));
            g_ptr_array_add(argv, g_strdup("--separator=\n"));
        }
        g_ptr_array_add(argv, g_strdup_printf("--filename=%s", target_path));
        g_free(target_path);
    }
    g_ptr_array_add(argv, NULL);
    g_free(start_dir);
    g_free(save_name);

    int out_fd = -1;
    GError *serr = NULL;
    if (!g_spawn_async_with_pipes(NULL, (char **)argv->pdata, NULL,
                                  G_SPAWN_DO_NOT_REAP_CHILD | G_SPAWN_STDERR_TO_DEV_NULL,
                                  NULL, NULL, &r->pid, NULL, &out_fd, NULL, &serr)) {
        g_clear_error(&serr);
        g_ptr_array_free(argv, TRUE);
        r->idle_code = 2;
        r->idle_id = g_idle_add(emit_deferred_response_idle, r);
        return;
    }
    g_ptr_array_free(argv, TRUE);
    if (r->sender && r->sender[0]) {
        r->owner_watch_id = g_bus_watch_name_on_connection(
            conn, r->sender, G_BUS_NAME_WATCHER_FLAGS_NONE,
            NULL, on_req_owner_vanished, r, NULL);
    }
    int fl = fcntl(out_fd, F_GETFL, 0);
    if (fl >= 0) fcntl(out_fd, F_SETFL, fl | O_NONBLOCK);
    r->stdout_ch = g_io_channel_unix_new(out_fd);
    g_io_channel_set_encoding(r->stdout_ch, NULL, NULL);
    g_io_channel_set_buffered(r->stdout_ch, FALSE);
    g_io_channel_set_close_on_unref(r->stdout_ch, TRUE);
    r->stdout_watch = g_io_add_watch(r->stdout_ch, G_IO_IN | G_IO_HUP | G_IO_ERR | G_IO_NVAL,
                                     on_picker_stdout, r);
    r->watch_id = g_child_watch_add(r->pid, on_child_exit, r);
}

static GVariant *on_portal_get_prop(GDBusConnection *conn, const char *sender,
                                    const char *path, const char *iface,
                                    const char *prop, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)err; (void)user_data;
    if (!strcmp(prop, "version")) {
        if (iface && !strcmp(iface, PORTAL_URI_IFACE))
            return g_variant_new_uint32(4);
        return g_variant_new_uint32(3);
    }
    return NULL;
}

static const GDBusInterfaceVTable g_fc_vtable = {
    .method_call = on_portal_method,
    .get_property = on_portal_get_prop,
};

static const GDBusInterfaceVTable g_uri_vtable = {
    .method_call = on_open_uri_method,
    .get_property = on_portal_get_prop,
};

static void on_bus_acquired(GDBusConnection *conn, const char *name, gpointer user_data) {
    (void)name; (void)user_data;
    g_clear_object(&g_conn);
    g_conn = g_object_ref(conn);
    g_fc_reg = g_dbus_connection_register_object(
        conn, PORTAL_OBJ_PATH, g_portal_node->interfaces[0], &g_fc_vtable, NULL, NULL, NULL);
    g_uri_reg = g_dbus_connection_register_object(
        conn, PORTAL_OBJ_PATH, g_portal_node->interfaces[1], &g_uri_vtable, NULL, NULL, NULL);
}

static void on_name_lost(GDBusConnection *conn, const char *name, gpointer user_data) {
    (void)name; (void)user_data;
    if (!conn) {
        /* Bus disconnected; clear borrowed/owned ref safely to prevent UAF on teardown. */
        g_fc_reg = 0;
        g_uri_reg = 0;
        g_clear_object(&g_conn);
    }
    if (g_loop) g_main_loop_quit(g_loop);
}

static gboolean on_unix_signal(gpointer user_data) {
    guint *slot = user_data;
    if (slot) *slot = 0;
    if (g_loop) g_main_loop_quit(g_loop);
    return G_SOURCE_REMOVE;
}

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    g_portal_node = g_dbus_node_info_new_for_xml(PORTAL_XML, NULL);
    g_req_node = g_dbus_node_info_new_for_xml(REQ_XML, NULL);
    if (!g_portal_node || !g_req_node ||
        !g_portal_node->interfaces || !g_portal_node->interfaces[0] || !g_portal_node->interfaces[1])
        return 1;

    g_loop = g_main_loop_new(NULL, FALSE);
    g_sig_int = g_unix_signal_add(SIGINT, on_unix_signal, &g_sig_int);
    g_sig_term = g_unix_signal_add(SIGTERM, on_unix_signal, &g_sig_term);
    g_owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION, PORTAL_BUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired, NULL, on_name_lost, NULL, NULL);
    schedule_idle_exit();
    g_main_loop_run(g_loop);

    if (g_sig_int) { g_source_remove(g_sig_int); g_sig_int = 0; }
    if (g_sig_term) { g_source_remove(g_sig_term); g_sig_term = 0; }
    if (g_idle_timer) {
        g_source_remove(g_idle_timer);
        g_idle_timer = 0;
    }
    /* Clean up any in-flight dialogs and temp output files on shutdown. */
    while (g_reqs) {
        PortalReq *r = g_reqs->data;
        req_free(r);
    }
    if (g_conn && !g_dbus_connection_is_closed(g_conn)) {
        if (g_fc_reg) {
            g_dbus_connection_unregister_object(g_conn, g_fc_reg);
            g_fc_reg = 0;
        }
        if (g_uri_reg) {
            g_dbus_connection_unregister_object(g_conn, g_uri_reg);
            g_uri_reg = 0;
        }
    }
    if (g_owner_id) g_bus_unown_name(g_owner_id);
    g_clear_object(&g_conn);
    if (g_loop) g_main_loop_unref(g_loop);
    g_dbus_node_info_unref(g_portal_node);
    g_dbus_node_info_unref(g_req_node);
    return 0;
}

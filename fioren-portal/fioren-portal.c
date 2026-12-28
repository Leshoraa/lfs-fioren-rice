/*
 * fioren-portal — Ultra-lightweight on-demand XDG Desktop Portal FileChooser.
 * D-Bus activated for org.freedesktop.portal.Desktop, delegates dialogs to
 * fioren-fm picker mode, and auto-exits after 60s idle (0 RAM when unused).
 */
#define _GNU_SOURCE
#include <gio/gio.h>
#include <glib.h>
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
    char *out_file;
    guint reg_id;
    GPid pid;
    bool finished;
    bool closed;
} PortalReq;

static GMainLoop *g_loop = NULL;
static GDBusConnection *g_conn = NULL;
static GDBusNodeInfo *g_portal_node = NULL;
static GDBusNodeInfo *g_req_node = NULL;
static guint g_portal_reg = 0;
static guint g_owner_id = 0;
static guint g_active_reqs = 0;
static guint g_idle_timer = 0;
static guint64 g_seq = 1;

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
    if (r->reg_id && g_conn) {
        g_dbus_connection_unregister_object(g_conn, r->reg_id);
        r->reg_id = 0;
    }
    if (r->out_file) {
        unlink(r->out_file);
        g_free(r->out_file);
    }
    g_free(r->handle_path);
    g_free(r->sender);
    g_free(r);
}

static void emit_response(PortalReq *r, guint32 code, char **uris, gsize nuris) {
    if (!g_conn || r->closed) return;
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

static void on_req_method(GDBusConnection *conn, const char *sender, const char *path,
                          const char *iface, const char *method, GVariant *params,
                          GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)params;
    PortalReq *r = user_data;
    if (!strcmp(method, "Close")) {
        r->closed = true;
        if (!r->finished && r->pid > 0)
            kill(r->pid, SIGTERM);
        g_dbus_method_invocation_return_value(inv, NULL);
        return;
    }
    g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_METHOD, "Unknown method");
}

static const GDBusInterfaceVTable g_req_vtable = {
    .method_call = on_req_method,
};

static void on_child_exit(GPid pid, gint status, gpointer user_data) {
    PortalReq *r = user_data;
    g_spawn_close_pid(pid);
    r->pid = 0;
    r->finished = true;

    GPtrArray *uris = g_ptr_array_new_with_free_func(g_free);
    guint32 code = 1;
    if (!r->closed && g_spawn_check_wait_status(status, NULL) && r->out_file) {
        char *content = NULL;
        gsize len = 0;
        if (g_file_get_contents(r->out_file, &content, &len, NULL) && content) {
            char **lines = g_strsplit(content, "\n", -1);
            for (int i = 0; lines && lines[i]; i++) {
                if (!lines[i][0]) continue;
                char *uri = g_filename_to_uri(lines[i], NULL, NULL);
                if (uri) g_ptr_array_add(uris, uri);
            }
            g_strfreev(lines);
            g_free(content);
            if (uris->len > 0) code = 0;
        }
    }

    emit_response(r, code, (char **)uris->pdata, uris->len);
    g_ptr_array_free(uris, TRUE);
    req_free(r);
    if (g_active_reqs > 0) g_active_reqs--;
    schedule_idle_exit();
}

static char *find_fioren_fm(void) {
    const char *cands[] = { "/usr/bin/fioren-fm", "/usr/local/bin/fioren-fm", NULL };
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], X_OK) == 0) return g_strdup(cands[i]);
    }
    char *p = g_find_program_in_path("fioren-fm");
    return p ? p : g_strdup("fioren-fm");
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
                save_name = g_strdup(g_variant_get_string(vn, NULL));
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
                save_name = g_path_get_basename(cur_file);
            }
            g_free(cur_file);
        }
    }

    PortalReq *r = g_new0(PortalReq, 1);
    r->handle_path = make_handle_path(sender, opts);
    r->sender = g_strdup(sender);
    if (opts) g_variant_unref(opts);

    int tmp_fd = g_file_open_tmp("fioren-portal-XXXXXX", &r->out_file, NULL);
    if (tmp_fd >= 0) close(tmp_fd);

    GError *err = NULL;
    r->reg_id = g_dbus_connection_register_object(
        conn, r->handle_path, g_req_node->interfaces[0], &g_req_vtable, r, NULL, &err);
    if (err) {
        g_clear_error(&err);
        req_free(r);
        g_dbus_method_invocation_return_error(inv, G_DBUS_ERROR, G_DBUS_ERROR_FAILED, "register handle failed");
        return;
    }

    cancel_idle_exit();
    g_active_reqs++;
    g_dbus_method_invocation_return_value(inv, g_variant_new("(o)", r->handle_path));

    GPtrArray *argv = g_ptr_array_new_with_free_func(g_free);
    g_ptr_array_add(argv, find_fioren_fm());
    if (is_save) g_ptr_array_add(argv, g_strdup("--pick-save"));
    else if (directory) g_ptr_array_add(argv, g_strdup("--pick-dir"));
    else if (multiple) g_ptr_array_add(argv, g_strdup("--pick-multi"));
    else g_ptr_array_add(argv, g_strdup("--pick"));

    if (title && title[0]) {
        g_ptr_array_add(argv, g_strdup("--title"));
        g_ptr_array_add(argv, g_strdup(title));
    }
    if (start_dir && start_dir[0] && g_file_test(start_dir, G_FILE_TEST_IS_DIR)) {
        g_ptr_array_add(argv, g_strdup("--start-dir"));
        g_ptr_array_add(argv, g_strdup(start_dir));
    }
    if (is_save && save_name && save_name[0]) {
        g_ptr_array_add(argv, g_strdup("--save-name"));
        g_ptr_array_add(argv, g_strdup(save_name));
    }
    if (r->out_file) {
        g_ptr_array_add(argv, g_strdup("--out"));
        g_ptr_array_add(argv, g_strdup(r->out_file));
    }
    g_ptr_array_add(argv, NULL);
    g_free(start_dir);
    g_free(save_name);

    GError *serr = NULL;
    if (!g_spawn_async(NULL, (char **)argv->pdata, NULL, G_SPAWN_DO_NOT_REAP_CHILD,
                       NULL, NULL, &r->pid, &serr)) {
        g_clear_error(&serr);
        g_ptr_array_free(argv, TRUE);
        emit_response(r, 2, NULL, 0);
        req_free(r);
        if (g_active_reqs > 0) g_active_reqs--;
        schedule_idle_exit();
        return;
    }
    g_ptr_array_free(argv, TRUE);
    g_child_watch_add(r->pid, on_child_exit, r);
}

static GVariant *on_portal_get_prop(GDBusConnection *conn, const char *sender,
                                    const char *path, const char *iface,
                                    const char *prop, GError **err, gpointer user_data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)err; (void)user_data;
    if (!strcmp(prop, "version")) return g_variant_new_uint32(3);
    return NULL;
}

static const GDBusInterfaceVTable g_portal_vtable = {
    .method_call = on_portal_method,
    .get_property = on_portal_get_prop,
};

static void on_bus_acquired(GDBusConnection *conn, const char *name, gpointer user_data) {
    (void)name; (void)user_data;
    g_conn = conn;
    g_portal_reg = g_dbus_connection_register_object(
        conn, PORTAL_OBJ_PATH, g_portal_node->interfaces[0], &g_portal_vtable, NULL, NULL, NULL);
}

static void on_name_lost(GDBusConnection *conn, const char *name, gpointer user_data) {
    (void)conn; (void)name; (void)user_data;
    if (g_loop) g_main_loop_quit(g_loop);
}

int main(void) {
    g_portal_node = g_dbus_node_info_new_for_xml(PORTAL_XML, NULL);
    g_req_node = g_dbus_node_info_new_for_xml(REQ_XML, NULL);
    if (!g_portal_node || !g_req_node) return 1;

    g_loop = g_main_loop_new(NULL, FALSE);
    g_owner_id = g_bus_own_name(
        G_BUS_TYPE_SESSION, PORTAL_BUS_NAME, G_BUS_NAME_OWNER_FLAGS_NONE,
        on_bus_acquired, NULL, on_name_lost, NULL, NULL);
    schedule_idle_exit();
    g_main_loop_run(g_loop);

    if (g_idle_timer) g_source_remove(g_idle_timer);
    if (g_portal_reg && g_conn) g_dbus_connection_unregister_object(g_conn, g_portal_reg);
    if (g_owner_id) g_bus_unown_name(g_owner_id);
    if (g_loop) g_main_loop_unref(g_loop);
    g_dbus_node_info_unref(g_portal_node);
    g_dbus_node_info_unref(g_req_node);
    return 0;
}

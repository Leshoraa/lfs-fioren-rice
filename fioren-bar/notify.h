#ifndef FIOREN_NOTIFY_H
#define FIOREN_NOTIFY_H

#include <gio/gio.h>
#include <pthread.h>

/* OSD & Toast dimensions/timings come dynamically from g_cfg (config.h) */

typedef enum {
    OSD_NONE = 0,
    OSD_VOLUME,
    OSD_MIC,
    OSD_BRIGHTNESS,
    OSD_PROFILE,
} OsdKind;

typedef struct {
    OsdKind kind;
    bool active;
    bool muted;
    int pct;            /* 0..100 */
    char icon[16];
    char label[32];
    double shown_pct;
    double from_pct;
    double to_pct;
    double val_t0;
    double hide_at;
    double alpha;
    struct wl_surface *surface;
    struct zwlr_layer_surface_v1 *layer;
    struct wp_viewport *viewport;
    struct wp_fractional_scale_v1 *frac;
    bool configured;
    bool dirty;
    int cur_w, cur_h;
} OsdState;

typedef struct {
    uint32_t id;
    char app[48];
    char icon[64];
    char summary[1024];
    char body[2048];
    int urgency;        /* 0=low, 1=normal, 2=critical */
    bool has_default_action;
    double expire_at;
    double born_at;
    double duration;
    double y0, y1;      /* hitbox inside toast surface */
} ToastItem;

typedef struct {
    uint32_t id;
    uint32_t replaces_id;
    char app[48];
    char icon[64];
    char summary[1024];
    char body[2048];
    int urgency;
    bool has_default_action;
    int timeout_ms;
} PendingToast;

#define NT_HIST_MAX 48

typedef struct {
    uint32_t id;
    char app[48];
    char icon[64];
    char summary[1024];
    char body[2048];
    int urgency;
    int64_t ts;
} NotifHistItem;

static OsdState g_osd = {0};
static ToastItem g_toasts[TOAST_MAX_CAP];
static int g_ntoasts = 0;
static NotifHistItem g_nt_hist[NT_HIST_MAX];
static int g_nt_nhist = 0;
static bool g_nt_dnd = false;

static void nt_hist_push(const PendingToast *pt) {
    int64_t now_ts = (int64_t)time(NULL);
    int idx = -1;
    if (pt->replaces_id > 0) {
        for (int i = 0; i < g_nt_nhist; i++) {
            if (g_nt_hist[i].id == pt->replaces_id) { idx = i; break; }
        }
    }
    if (idx < 0) {
        if (g_nt_nhist < NT_HIST_MAX) {
            for (int i = g_nt_nhist; i > 0; i--) g_nt_hist[i] = g_nt_hist[i - 1];
            g_nt_nhist++;
        } else {
            for (int i = NT_HIST_MAX - 1; i > 0; i--) g_nt_hist[i] = g_nt_hist[i - 1];
        }
        idx = 0;
    } else if (idx > 0) {
        NotifHistItem tmp = g_nt_hist[idx];
        for (int i = idx; i > 0; i--) g_nt_hist[i] = g_nt_hist[i - 1];
        g_nt_hist[0] = tmp;
        idx = 0;
    }
    g_nt_hist[idx].id = pt->id;
    snprintf(g_nt_hist[idx].app, sizeof(g_nt_hist[idx].app), "%s", pt->app);
    snprintf(g_nt_hist[idx].icon, sizeof(g_nt_hist[idx].icon), "%s", pt->icon);
    snprintf(g_nt_hist[idx].summary, sizeof(g_nt_hist[idx].summary), "%s", pt->summary);
    snprintf(g_nt_hist[idx].body, sizeof(g_nt_hist[idx].body), "%s", pt->body);
    g_nt_hist[idx].urgency = pt->urgency;
    g_nt_hist[idx].ts = now_ts;
}

static void nt_hist_remove_id(uint32_t id) {
    for (int i = 0; i < g_nt_nhist; i++) {
        if (g_nt_hist[i].id == id) {
            for (int j = i; j + 1 < g_nt_nhist; j++) g_nt_hist[j] = g_nt_hist[j + 1];
            g_nt_nhist--;
            g_dirty = true;
            return;
        }
    }
}

static void nt_hist_clear_app(const char *app) {
    int w = 0;
    for (int i = 0; i < g_nt_nhist; i++) {
        if (strcasecmp(g_nt_hist[i].app, app) != 0)
            g_nt_hist[w++] = g_nt_hist[i];
    }
    g_nt_nhist = w;
    g_dirty = true;
}

static void nt_remove_toast_at(int idx, uint32_t reason);

static void nt_hist_clear_all(void) {
    g_nt_nhist = 0;
    while (g_ntoasts > 0) nt_remove_toast_at(0, 2);
    g_dirty = true;
}

static void nt_toggle_dnd(void) {
    g_nt_dnd = !g_nt_dnd;
    if (g_nt_dnd) {
        while (g_ntoasts > 0) nt_remove_toast_at(0, 2);
    }
    g_dirty = true;
}

typedef struct {
    double pos;
    double from;
    double target;
    double t0;
    double dur;
    bool closing;
    bool active;
} DockSpring;

static DockSpring g_dock_h_spr = {0};
static DockSpring g_dock_w_spr = {0};
static DockSpring g_dock_a_spr = {0};
static DockSpring g_dock_ghost_a = {0};
static bool g_dock_last_want = false;
static double g_dock_last_open_h = 0.0;
static ToastItem g_dock_ghost[TOAST_MAX_CAP];
static double g_dock_ghost_h[TOAST_MAX_CAP];
static double g_dock_last_card_h[TOAST_MAX_CAP];
static int g_dock_nghost = 0;
static bool g_dock_osd_ghost = false;
static OsdState g_dock_osd_snap = {0};
static double g_dock_osd_ghost_h = 0.0;

static void dock_spring_reset(DockSpring *s, double v) {
    s->pos = v;
    s->from = v;
    s->target = v;
    s->t0 = anim_now_sec();
    s->dur = 0.20;
    s->closing = false;
    s->active = false;
}

static void dock_spring_set_target(DockSpring *s, double target, double eps) {
    if (fabs(s->target - target) <= eps && (s->active || fabs(s->pos - target) <= eps))
        return;
    if (fabs(s->pos - target) <= eps) {
        s->pos = target;
        s->from = target;
        s->target = target;
        s->active = false;
        return;
    }
    s->from = s->pos;
    s->target = target;
    s->closing = (target < s->pos);
    s->dur = s->closing ? 0.20 : 0.22;
    s->t0 = anim_now_sec();
    s->active = true;
}

static bool dock_spring_tick(DockSpring *s, double now, double eps_x, double eps_v) {
    (void)eps_x; (void)eps_v;
    if (!s->active) return false;
    double p = (now - s->t0) / (s->dur > 0.01 ? s->dur : 0.20);
    if (p >= 1.0) {
        s->pos = s->target;
        s->from = s->target;
        s->active = false;
        return true;
    }
    if (p <= 0.0) {
        s->pos = s->from;
        return true;
    }
    double e = s->closing ? ease_in_out_quad(p) : ease_out_cubic(p);
    s->pos = s->from + (s->target - s->from) * e;
    return true;
}
static struct wl_surface *g_toast_surface = NULL;
static struct zwlr_layer_surface_v1 *g_toast_layer = NULL;
static struct wp_viewport *g_toast_viewport = NULL;
static struct wp_fractional_scale_v1 *g_toast_frac = NULL;
static bool g_toast_configured = false;
static bool g_toast_dirty = false;
static int g_toast_cur_w = 0, g_toast_cur_h = 0;

/* Track hovered surface for click-to-dismiss on toasts */
static struct wl_surface *g_ptr_surface = NULL;
static double g_toast_ptr_x = -1, g_toast_ptr_y = -1;

/* Thread-safe GDBus -> poll() queue */
#define NT_QUEUE_CAP 64
static int g_nt_pipe[2] = { -1, -1 };
static pthread_mutex_t g_nt_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_nt_cond = PTHREAD_COND_INITIALIZER;
static PendingToast g_nt_queue[NT_QUEUE_CAP];
static int g_nt_qhead = 0, g_nt_qtail = 0, g_nt_qcount = 0;
static uint32_t g_nt_close_q[NT_QUEUE_CAP];
static int g_nt_chead = 0, g_nt_ctail = 0, g_nt_ccount = 0;
static uint32_t g_nt_next_id = 1;
static double g_nt_last_drain_draw = 0.0;
static double g_nt_last_osd_draw = 0.0;
static double g_nt_last_toast_draw = 0.0;

static uint32_t nt_alloc_id_locked(void) {
    uint32_t id = g_nt_next_id++;
    if (g_nt_next_id == 0) g_nt_next_id = 1;
    if (id == 0) id = g_nt_next_id++;
    return id;
}
static guint g_nt_owner_id = 0;
static guint g_nt_reg_id = 0;
static GDBusConnection *g_nt_conn = NULL;
static GMainLoop *g_nt_loop = NULL;
static GMainContext *g_nt_ctx = NULL;
static bool g_nt_loop_ready = false;
static bool g_nt_stop_req = false;
static pthread_t g_nt_thread;
static bool g_nt_started = false;
static bool g_osd_armed = false;

static void nt_wake_main(void) {
    pthread_mutex_lock(&g_nt_lock);
    int fd = g_nt_pipe[1];
    if (fd >= 0) {
        char b = 1;
        ssize_t ignored = write(fd, &b, 1);
        (void)ignored;
    }
    pthread_mutex_unlock(&g_nt_lock);
}

static void nt_osd_destroy_surface(void) {
    if (g_osd.layer) { zwlr_layer_surface_v1_destroy(g_osd.layer); g_osd.layer = NULL; }
    if (g_osd.frac) { wp_fractional_scale_v1_destroy(g_osd.frac); g_osd.frac = NULL; }
    if (g_osd.viewport) { wp_viewport_destroy(g_osd.viewport); g_osd.viewport = NULL; }
    if (g_osd.surface) { wl_surface_destroy(g_osd.surface); g_osd.surface = NULL; }
    g_osd.configured = false;
    g_osd.cur_w = g_osd.cur_h = 0;
}

static void nt_toast_destroy_surface(void) {
    if (g_ptr_surface == g_toast_surface) g_ptr_surface = NULL;
    if (g_toast_layer) { zwlr_layer_surface_v1_destroy(g_toast_layer); g_toast_layer = NULL; }
    if (g_toast_frac) { wp_fractional_scale_v1_destroy(g_toast_frac); g_toast_frac = NULL; }
    if (g_toast_viewport) { wp_viewport_destroy(g_toast_viewport); g_toast_viewport = NULL; }
    if (g_toast_surface) { wl_surface_destroy(g_toast_surface); g_toast_surface = NULL; }
    g_toast_configured = false;
    g_toast_cur_w = g_toast_cur_h = 0;
}

static void osd_layer_configure(void *data, struct zwlr_layer_surface_v1 *surf,
                                uint32_t serial, uint32_t w, uint32_t h) {
    (void)data; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(surf, serial);
    g_osd.configured = true;
    g_osd.dirty = true;
}

static void osd_layer_closed(void *data, struct zwlr_layer_surface_v1 *surf) {
    (void)data; (void)surf;
    nt_osd_destroy_surface();
}

static const struct zwlr_layer_surface_v1_listener g_osd_layer_listener = {
    .configure = osd_layer_configure,
    .closed = osd_layer_closed,
};

static void toast_layer_configure(void *data, struct zwlr_layer_surface_v1 *surf,
                                  uint32_t serial, uint32_t w, uint32_t h) {
    (void)data;
    zwlr_layer_surface_v1_ack_configure(surf, serial);
    if (!g_toast_configured || (int)w != g_toast_cur_w || (int)h != g_toast_cur_h)
        g_toast_dirty = true;
    g_toast_configured = true;
}

static void toast_layer_closed(void *data, struct zwlr_layer_surface_v1 *surf) {
    (void)data; (void)surf;
    nt_toast_destroy_surface();
}

static const struct zwlr_layer_surface_v1_listener g_toast_layer_listener = {
    .configure = toast_layer_configure,
    .closed = toast_layer_closed,
};

static void osd_ensure_surface(void) {
    if (g_osd.surface || !g_comp || !g_layer_shell) return;
    g_osd.surface = wl_compositor_create_surface(g_comp);
    if (!g_osd.surface) return;
    if (g_viewporter)
        g_osd.viewport = wp_viewporter_get_viewport(g_viewporter, g_osd.surface);
    if (g_frac_mgr) {
        g_osd.frac = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_osd.surface);
        if (g_osd.frac) wp_fractional_scale_v1_add_listener(g_osd.frac, &g_frac_listener, NULL);
    }
    g_osd.layer = zwlr_layer_shell_v1_get_layer_surface(
        g_layer_shell, g_osd.surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "fioren-osd");
    if (!g_osd.layer) { nt_osd_destroy_surface(); return; }
    zwlr_layer_surface_v1_set_anchor(g_osd.layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
    zwlr_layer_surface_v1_set_margin(g_osd.layer, g_cfg.margin_top + g_cfg.bar_height + g_cfg.osd_margin_top, 0, 0, 0);
    zwlr_layer_surface_v1_set_size(g_osd.layer, (uint32_t)g_cfg.osd_w, (uint32_t)g_cfg.osd_h);
    zwlr_layer_surface_v1_set_exclusive_zone(g_osd.layer, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(g_osd.layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(g_osd.layer, &g_osd_layer_listener, NULL);
    /* Click-through so OSD never blocks clicks underneath */
    struct wl_region *empty = wl_compositor_create_region(g_comp);
    if (empty) {
        wl_surface_set_input_region(g_osd.surface, empty);
        wl_region_destroy(empty);
    }
    wl_surface_commit(g_osd.surface);
}

static void toast_ensure_surface(void) {
    if (g_toast_surface || !g_comp || !g_layer_shell) return;
    g_toast_surface = wl_compositor_create_surface(g_comp);
    if (!g_toast_surface) return;
    if (g_viewporter)
        g_toast_viewport = wp_viewporter_get_viewport(g_viewporter, g_toast_surface);
    if (g_frac_mgr) {
        g_toast_frac = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_toast_surface);
        if (g_toast_frac) wp_fractional_scale_v1_add_listener(g_toast_frac, &g_frac_listener, NULL);
    }
    g_toast_layer = zwlr_layer_shell_v1_get_layer_surface(
        g_layer_shell, g_toast_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY, "fioren-notify");
    if (!g_toast_layer) { nt_toast_destroy_surface(); return; }
    zwlr_layer_surface_v1_set_anchor(g_toast_layer,
        ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP | ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
    zwlr_layer_surface_v1_set_margin(g_toast_layer, g_cfg.margin_top + g_cfg.bar_height + g_cfg.toast_margin_top, g_cfg.margin_lr, 0, 0);
    zwlr_layer_surface_v1_set_size(g_toast_layer, (uint32_t)g_cfg.toast_w, 64);
    zwlr_layer_surface_v1_set_exclusive_zone(g_toast_layer, -1);
    zwlr_layer_surface_v1_set_keyboard_interactivity(g_toast_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(g_toast_layer, &g_toast_layer_listener, NULL);
    wl_surface_commit(g_toast_surface);
}

static void osd_show(OsdKind kind, const char *icon, int pct, bool muted, const char *label) {
    if (!g_osd_armed || !g_cfg.osd_enabled) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    double now = anim_now_sec();
    bool same = (g_osd.kind == kind && (g_osd.active || g_osd.surface != NULL));
    g_osd.kind = kind;
    g_osd.active = true;
    g_osd.muted = muted;
    g_osd.pct = pct;
    snprintf(g_osd.icon, sizeof(g_osd.icon), "%s", icon);
    snprintf(g_osd.label, sizeof(g_osd.label), "%s", label);
    bool rapid = (same && (now - g_osd.val_t0) < 0.085);
    g_osd.from_pct = rapid ? (double)pct : (same ? g_osd.shown_pct : (double)pct);
    g_osd.to_pct = (double)pct;
    if (rapid) g_osd.shown_pct = (double)pct;
    g_osd.val_t0 = now;
    g_osd.hide_at = now + g_cfg.osd_hold_sec;
    g_osd.alpha = 1.0;
    g_osd.dirty = true;
    if (g_cfg.dock_mode) {
        g_dirty = true;
    } else {
        osd_ensure_surface();
    }
}

static void osd_show_volume(int vol, bool muted) {
    const char *ico = muted ? "\U000f0581" : (vol >= 60 ? "\uf028" : (vol >= 20 ? "\uf027" : "\uf026"));
    char lbl[24];
    if (muted) snprintf(lbl, sizeof(lbl), "Mute");
    else snprintf(lbl, sizeof(lbl), "%d%%", vol);
    osd_show(OSD_VOLUME, ico, muted ? 0 : vol, muted, lbl);
}

static void osd_show_mic(int vol, bool muted) {
    const char *ico = muted ? "\uf131" : "\uf130";
    char lbl[24];
    if (muted) snprintf(lbl, sizeof(lbl), "Mute");
    else snprintf(lbl, sizeof(lbl), "%d%%", vol);
    osd_show(OSD_MIC, ico, muted ? 0 : vol, muted, lbl);
}

static void osd_show_brightness(int pct) {
    char lbl[24];
    snprintf(lbl, sizeof(lbl), "%d%%", pct);
    osd_show(OSD_BRIGHTNESS, backlight_icon(pct), pct, false, lbl);
}

static void osd_show_profile(const char *prof) {
    int pct = 66;
    const char *ico = "\uf24e";
    const char *lbl = "balanced";
    if (!strcmp(prof, "quiet") || !strcmp(prof, "low-power") || !strcmp(prof, "power")) {
        pct = 33; ico = "\uf06c"; lbl = "quiet";
    } else if (!strcmp(prof, "performance")) {
        pct = 100; ico = "\uf0e7"; lbl = "perf";
    }
    osd_show(OSD_PROFILE, ico, pct, false, lbl);
}

static void nt_render_osd(void) {
    if (!g_osd.surface || !g_osd.configured || !g_shm) return;
    g_osd.dirty = false;
    double ui_sc = bar_ui_scale();
    bool use_frac = (g_frac_scale > 0.0 && g_osd.viewport != NULL);
    int out_sc = g_output_scale > 0 ? g_output_scale : 1;
    double dev_sc = use_frac ? g_frac_scale : (double)out_sc;
    double sc = ui_sc * dev_sc;
    int bw = g_cfg.osd_w, bh = g_cfg.osd_h;
    int surf_w = (int)ceil(bw * ui_sc), surf_h = (int)ceil(bh * ui_sc);
    int buf_w = use_frac ? (int)ceil(surf_w * dev_sc) : surf_w * out_sc;
    int buf_h = use_frac ? (int)ceil(surf_h * dev_sc) : surf_h * out_sc;
    ShmBuf *sb = create_shm_buf(buf_w, buf_h);
    if (!sb) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        sb->data, CAIRO_FORMAT_ARGB32, sb->w, sb->h,
        cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, sb->w));
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, sc, sc);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    double a = g_osd.alpha;
    double ins = g_cfg.border_w * 0.5;
    rounded_rect(cr, ins, ins, bw - g_cfg.border_w, bh - g_cfg.border_w, 4.0);
    set_color(cr, with_alpha(g_pal.bg, a));
    cairo_fill_preserve(cr);
    if (g_cfg.border_w > 0.01) {
        set_color(cr, with_alpha(g_pal.border, a));
        cairo_set_line_width(cr, g_cfg.border_w);
        cairo_stroke(cr);
    } else {
        cairo_new_path(cr);
    }

    double cy = bh * 0.5;
    PangoLayout *l_ico = make_layout(cr, g_osd.icon, g_cfg.font_main, PANGO_WEIGHT_BOLD, 12.0, NULL, NULL);
    draw_layout_left_vcenter(cr, l_ico, 13.0, cy, with_alpha(g_pal.fg, a));
    g_object_unref(l_ico);

    PangoLayout *l_lbl = make_layout(cr, g_osd.label, g_cfg.font_main, PANGO_WEIGHT_BOLD, 9.2, NULL, NULL);
    PangoRectangle ink;
    pango_layout_get_extents(l_lbl, &ink, NULL);
    double lw = (double)ink.width / PANGO_SCALE;
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    set_color(cr, with_alpha(g_pal.fg, 0.90 * a));
    cairo_move_to(cr, bw - 12.0 - (ix + lw), cy - (iy + ih * 0.5));
    pango_cairo_show_layout(cr, l_lbl);
    g_object_unref(l_lbl);

    double bx = 36.0;
    double bar_len = bw - bx - 12.0 - fmax(lw, 30.0) - 10.0;
    double track_h = 5.0;
    rounded_rect(cr, bx, cy - track_h * 0.5, bar_len, track_h, 2.5);
    cairo_set_source_rgba(cr, 0.14, 0.14, 0.15, a);
    cairo_fill(cr);

    double frac = g_osd.shown_pct / 100.0;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    if (frac > 0.005) {
        double fw = bar_len * frac;
        if (fw < track_h) fw = track_h;
        rounded_rect(cr, bx, cy - track_h * 0.5, fw, track_h, 2.5);
        set_color(cr, with_alpha(g_osd.muted ? g_pal.secondary : g_pal.color12, a));
        cairo_fill(cr);
    }

    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    if (surf_w != g_osd.cur_w || surf_h != g_osd.cur_h) {
        g_osd.cur_w = surf_w;
        g_osd.cur_h = surf_h;
        zwlr_layer_surface_v1_set_size(g_osd.layer, (uint32_t)surf_w, (uint32_t)surf_h);
    }
    if (use_frac) {
        wl_surface_set_buffer_scale(g_osd.surface, 1);
        wp_viewport_set_destination(g_osd.viewport, surf_w, surf_h);
    } else {
        wl_surface_set_buffer_scale(g_osd.surface, out_sc);
    }
    wl_surface_attach(g_osd.surface, sb->buf, 0, 0);
    wl_surface_damage_buffer(g_osd.surface, 0, 0, sb->w, sb->h);
    wl_surface_commit(g_osd.surface);
}

static PangoLayout *nt_make_wrapped_cap(cairo_t *cr, const char *txt, const char *fam,
                                        PangoWeight wt, double px, double max_w, int max_lines, int *out_h) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, fam);
    pango_font_description_set_weight(fd, wt);
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    if (max_lines > 0) {
        pango_layout_set_height(l, -max_lines);
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    }
    pango_layout_set_text(l, txt, -1);
    if (out_h) {
        int w = 0, h = 0;
        pango_layout_get_pixel_size(l, &w, &h);
        *out_h = h;
    }
    return l;
}

static PangoLayout *nt_make_wrapped(cairo_t *cr, const char *txt, const char *fam,
                                    PangoWeight wt, double px, double max_w, int *out_h) {
    return nt_make_wrapped_cap(cr, txt, fam, wt, px, max_w, 2, out_h);
}

static void nt_render_toasts(void) {
    if (!g_toast_surface || !g_toast_configured || !g_shm || g_ntoasts <= 0) return;
    g_toast_dirty = false;

    /* Measure total height */
    cairo_surface_t *ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *mc = cairo_create(ms);
    double total_h = 0.0;
    double inner_w = g_cfg.toast_w - g_cfg.toast_pad_x * 2.0 - 4.0;
    double card_h[TOAST_MAX_CAP];
    for (int i = 0; i < g_ntoasts; i++) {
        int sh = 0, bh = 0;
        PangoLayout *ls = nt_make_wrapped(mc, g_toasts[i].summary, g_cfg.font_main, PANGO_WEIGHT_BOLD, 9.8, inner_w, &sh);
        g_object_unref(ls);
        if (g_toasts[i].body[0]) {
            PangoLayout *lb = nt_make_wrapped(mc, g_toasts[i].body, g_cfg.font_main, PANGO_WEIGHT_NORMAL, 8.8, inner_w, &bh);
            g_object_unref(lb);
        }
        card_h[i] = g_cfg.toast_pad_y * 2.0 + sh + (bh > 0 ? (3.0 + bh) : 0.0);
        if (card_h[i] < 40.0) card_h[i] = 40.0;
        g_toasts[i].y0 = total_h;
        g_toasts[i].y1 = total_h + card_h[i];
        total_h += card_h[i] + (i + 1 < g_ntoasts ? g_cfg.toast_gap : 0.0);
    }
    cairo_destroy(mc);
    cairo_surface_destroy(ms);

    int tw = g_cfg.toast_w;
    int th = (int)ceil(total_h);
    if (th < 1) th = 1;

    double ui_sc = bar_ui_scale();
    bool use_frac = (g_frac_scale > 0.0 && g_toast_viewport != NULL);
    int out_sc = g_output_scale > 0 ? g_output_scale : 1;
    double dev_sc = use_frac ? g_frac_scale : (double)out_sc;
    double sc = ui_sc * dev_sc;
    int surf_w = (int)ceil(tw * ui_sc), surf_h = (int)ceil(th * ui_sc);
    int buf_w = use_frac ? (int)ceil(surf_w * dev_sc) : surf_w * out_sc;
    int buf_h = use_frac ? (int)ceil(surf_h * dev_sc) : surf_h * out_sc;
    ShmBuf *sb = create_shm_buf(buf_w, buf_h);
    if (!sb) return;

    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        sb->data, CAIRO_FORMAT_ARGB32, sb->w, sb->h,
        cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, sb->w));
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, sc, sc);
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    double now = anim_now_sec();
    for (int i = 0; i < g_ntoasts; i++) {
        ToastItem *t = &g_toasts[i];
        double age = now - t->born_at;
        double a = age < 0.20 ? ease_out_cubic(age / 0.20) : 1.0;
        double rem = t->expire_at - now;
        if (rem < 0.20) a = fmin(a, rem > 0.0 ? ease_out_cubic(rem / 0.20) : 0.0);
        double y = t->y0;
        double h = card_h[i];
        double ins = g_cfg.border_w * 0.5;
        rounded_rect(cr, ins, y + ins, tw - g_cfg.border_w, h - g_cfg.border_w, 4.0);
        set_color(cr, with_alpha(g_pal.bg, a));
        cairo_fill_preserve(cr);
        if (g_cfg.border_w > 0.01) {
            set_color(cr, with_alpha(t->urgency == 2 ? g_pal.color12 : g_pal.border, a));
            cairo_set_line_width(cr, g_cfg.border_w);
            cairo_stroke(cr);
        } else {
            cairo_new_path(cr);
        }

        if (t->urgency == 2) {
            rounded_rect(cr, 4.0, y + 7.0, 2.5, h - 14.0, 1.2);
            set_color(cr, with_alpha(g_pal.fg, a));
            cairo_fill(cr);
        }

        double tx = g_cfg.toast_pad_x + (t->urgency == 2 ? 4.0 : 0.0);
        int sh = 0;
        PangoLayout *ls = nt_make_wrapped(cr, t->summary, g_cfg.font_main, PANGO_WEIGHT_BOLD, 9.8, inner_w, &sh);
        set_color(cr, with_alpha(g_pal.fg, a));
        cairo_move_to(cr, tx, y + g_cfg.toast_pad_y);
        pango_cairo_show_layout(cr, ls);
        g_object_unref(ls);

        if (t->body[0]) {
            PangoLayout *lb = nt_make_wrapped(cr, t->body, g_cfg.font_main, PANGO_WEIGHT_NORMAL, 8.8, inner_w, NULL);
            set_color(cr, with_alpha(g_pal.fg, 0.74 * a));
            cairo_move_to(cr, tx, y + g_cfg.toast_pad_y + sh + 3.0);
            pango_cairo_show_layout(cr, lb);
            g_object_unref(lb);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    if (surf_w != g_toast_cur_w || surf_h != g_toast_cur_h) {
        g_toast_cur_w = surf_w;
        g_toast_cur_h = surf_h;
        zwlr_layer_surface_v1_set_size(g_toast_layer, (uint32_t)surf_w, (uint32_t)surf_h);
    }
    if (use_frac) {
        wl_surface_set_buffer_scale(g_toast_surface, 1);
        wp_viewport_set_destination(g_toast_viewport, surf_w, surf_h);
    } else {
        wl_surface_set_buffer_scale(g_toast_surface, out_sc);
    }
    wl_surface_attach(g_toast_surface, sb->buf, 0, 0);
    wl_surface_damage_buffer(g_toast_surface, 0, 0, sb->w, sb->h);
    wl_surface_commit(g_toast_surface);
}

static void nt_emit_closed(uint32_t id, uint32_t reason) {
    pthread_mutex_lock(&g_nt_lock);
    GDBusConnection *conn = g_nt_conn;
    if (conn) g_object_ref(conn);
    pthread_mutex_unlock(&g_nt_lock);
    if (!conn || id == 0) {
        if (conn) g_object_unref(conn);
        return;
    }
    g_dbus_connection_emit_signal(conn, NULL, "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications", "NotificationClosed",
        g_variant_new("(uu)", id, reason), NULL);
    g_object_unref(conn);
}

static void nt_emit_action(uint32_t id, const char *action_key) {
    pthread_mutex_lock(&g_nt_lock);
    GDBusConnection *conn = g_nt_conn;
    if (conn) g_object_ref(conn);
    pthread_mutex_unlock(&g_nt_lock);
    if (!conn || id == 0 || !action_key || !action_key[0]) {
        if (conn) g_object_unref(conn);
        return;
    }
    g_dbus_connection_emit_signal(conn, NULL, "/org/freedesktop/Notifications",
        "org.freedesktop.Notifications", "ActionInvoked",
        g_variant_new("(us)", id, action_key), NULL);
    g_object_unref(conn);
}

static void nt_click_toast_at(int idx) {
    if (idx < 0 || idx >= g_ntoasts) return;
    if (g_toasts[idx].has_default_action)
        nt_emit_action(g_toasts[idx].id, "default");
    nt_remove_toast_at(idx, 2);
}

static void nt_remove_toast_at(int idx, uint32_t reason) {
    if (idx < 0 || idx >= g_ntoasts) return;
    if (g_cfg.dock_mode && g_ntoasts == 1 && g_ln_prog <= 0.001) {
        g_dock_ghost[0] = g_toasts[0];
        g_dock_ghost_h[0] = g_dock_last_card_h[idx] >= 58.0 ? g_dock_last_card_h[idx] : 58.0;
        g_dock_nghost = 1;
        dock_spring_reset(&g_dock_ghost_a, g_dock_a_spr.pos);
        dock_spring_set_target(&g_dock_ghost_a, 0.0, 0.005);
    }
    uint32_t id = g_toasts[idx].id;
    for (int i = idx; i < g_ntoasts - 1; i++) {
        g_toasts[i] = g_toasts[i + 1];
        g_dock_last_card_h[i] = g_dock_last_card_h[i + 1];
    }
    g_ntoasts--;
    nt_emit_closed(id, reason);
    if (g_cfg.dock_mode) {
        g_dirty = true;
    } else if (g_ntoasts == 0) {
        nt_toast_destroy_surface();
    } else {
        g_toast_dirty = true;
    }
}

static bool nt_has_critical_toast(void) {
    for (int i = 0; i < g_ntoasts; i++)
        if (g_toasts[i].urgency == 2) return true;
    return false;
}

static const char *nt_osd_title_for(const OsdState *os) {
    switch (os->kind) {
        case OSD_VOLUME: return os->muted ? "Muted" : "Volume";
        case OSD_MIC: return os->muted ? "Mic Muted" : "Mic";
        case OSD_BRIGHTNESS: return "Brightness";
        case OSD_PROFILE: return "Profile";
        default: return "";
    }
}

static const char *nt_app_display(const char *app) {
    if (!app || !app[0] || !strcasecmp(app, "notify-send"))
        return g_cfg.notify_app_fallback;
    return app;
}

static const char *nt_app_icon(const char *app, const char *icon, const char *summary, int urg) {
    char hay[256];
    snprintf(hay, sizeof(hay), "%.63s %.47s %.140s", icon ? icon : "", app ? app : "", summary ? summary : "");
    for (char *p = hay; *p; p++) *p = (char)tolower((unsigned char)*p);
    if (strstr(hay, "camera-video") || strstr(hay, "media-record") ||
        strstr(hay, "screen recorder") || strstr(hay, "fioren-rec") ||
        strstr(hay, "recording") || strstr(hay, "screencast") || strstr(hay, "video"))
        return "\uf03d";
    if (strstr(hay, "screenshot") || strstr(hay, "image") ||
        strstr(hay, "picture") || strstr(hay, "photo") || strstr(hay, "grim"))
        return "\uf03e";
    if (strstr(hay, "wi-fi") || strstr(hay, "wifi") || strstr(hay, "network") ||
        strstr(hay, "wlan") || strstr(hay, "dhcp") || strstr(hay, "wpa"))
        return "\U000f0928";
    if (strstr(hay, "batter") || strstr(hay, "baterai") || strstr(hay, "power") || strstr(hay, "charger"))
        return urg == 2 ? "\uf244" : "\uf241";
    if (strstr(hay, "volume") || strstr(hay, "audio") || strstr(hay, "sound") ||
        strstr(hay, "mute") || strstr(hay, "music") || strstr(hay, "pipewire"))
        return "\uf028";
    if (strstr(hay, "bright") || strstr(hay, "backlight") || strstr(hay, "kecerahan"))
        return "\U000f00de";
    if (urg == 2) return "\uf071";
    return NULL;
}

static void nt_dock_measure_rows(cairo_t *cr, int compact_w, int *out_w, int *out_h,
                                 double *out_osd_h, double card_h[TOAST_MAX_CAP]) {
    bool has_osd = (g_cfg.osd_enabled && g_osd.active);
    bool has_toast = (g_cfg.toast_enabled && g_ntoasts > 0);
    double tw = (double)compact_w;
    if (has_osd && g_cfg.osd_w > tw) tw = (double)g_cfg.osd_w;
    if (has_toast && g_cfg.toast_w > tw) tw = (double)g_cfg.toast_w;

    double osd_h = has_osd ? (double)g_cfg.osd_dock_h : 0.0;
    double th = osd_h;

    if (has_toast) {
        double pad_y = g_cfg.toast_pad_y + 2.0;
        for (int i = 0; i < g_ntoasts; i++) {
            const char *ico = nt_app_icon(g_toasts[i].app, g_toasts[i].icon,
                                          g_toasts[i].summary, g_toasts[i].urgency);
            double inner_w = tw - (ico ? 44.0 : 16.0) - 16.0;
            if (inner_w < 80.0) inner_w = 80.0;
            int sh = 0, bh = 0;
            PangoLayout *ls = nt_make_wrapped(cr, g_toasts[i].summary, g_cfg.font_main,
                                              PANGO_WEIGHT_BOLD, 10.8, inner_w, &sh);
            g_object_unref(ls);
            if (g_toasts[i].body[0]) {
                PangoLayout *lb = nt_make_wrapped(cr, g_toasts[i].body, g_cfg.font_main,
                                                  PANGO_WEIGHT_NORMAL, 9.8, inner_w, &bh);
                g_object_unref(lb);
            }
            /* header line (~16 px) + gap (4) + summary + optional body + vertical pad */
            double h = pad_y + 16.0 + 4.0 + sh + (bh > 0 ? (3.0 + bh) : 0.0) + pad_y;
            if (g_cfg.notify_drain_bar && g_toasts[i].duration < 3600.0)
                h += 2.5;
            if (h < 58.0) h = 58.0;
            card_h[i] = h;
            g_dock_last_card_h[i] = h;
            th += h;
        }
    }

    if (out_osd_h) *out_osd_h = osd_h;
    if (out_w) *out_w = (int)ceil(tw);
    if (out_h) *out_h = (int)ceil(th);
}

static double nt_dock_last_open_h(void) { return g_dock_last_open_h; }
static bool nt_dock_has_ghost(void) { return g_dock_nghost > 0 || g_dock_osd_ghost; }
static bool nt_dock_has_active_content(void) {
    return (g_cfg.toast_enabled && g_ntoasts > 0) || (g_cfg.osd_enabled && g_osd.active);
}
static bool nt_dock_geom_animating(void) {
    return g_cfg.dock_mode &&
           (g_dock_h_spr.active || (g_dock_h_spr.pos > 0.5 && g_dock_w_spr.active) || g_dock_ghost_a.active);
}
static void nt_dock_canvas_bounds(double cur_w, double cur_h, int *out_w, int *out_h) {
    double mw = fmax(cur_w, fmax(g_dock_w_spr.pos, g_dock_w_spr.target));
    double mh = fmax(cur_h, g_cfg.bar_height +
                     fmax(g_dock_h_spr.pos, fmax(g_dock_h_spr.target, g_dock_last_open_h)));
    if (out_w) *out_w = (int)ceil(mw);
    if (out_h) *out_h = (int)ceil(mh);
}
static bool nt_dock_take_open_state(double *out_w, double *out_ext_h) {
    if (!g_cfg.dock_mode || g_dock_h_spr.pos <= 0.5) return false;
    if (out_w) *out_w = g_dock_w_spr.pos;
    if (out_ext_h) *out_ext_h = g_dock_h_spr.pos;
    return true;
}
static void nt_dock_reset_all(void) {
    dock_spring_reset(&g_dock_h_spr, 0.0);
    dock_spring_reset(&g_dock_w_spr, 0.0);
    dock_spring_reset(&g_dock_a_spr, 0.0);
    dock_spring_reset(&g_dock_ghost_a, 0.0);
    g_dock_nghost = 0;
    g_dock_osd_ghost = false;
    g_dock_osd_ghost_h = 0.0;
    g_dock_last_want = false;
    g_dock_last_open_h = 0.0;
}
static bool g_dock_blend_active = false;
static void nt_dock_clear_blend(void) { g_dock_blend_active = false; }

static void nt_dock_set_blend_alpha(double a) {
    dock_spring_reset(&g_dock_a_spr, a);
    g_dock_blend_active = true;
}

static void nt_dock_handoff_from_panel(double cur_w, double cur_ext_h,
                                       double target_w, double target_h, double start_a) {
    dock_spring_reset(&g_dock_w_spr, cur_w);
    dock_spring_set_target(&g_dock_w_spr, target_w, 0.35);

    dock_spring_reset(&g_dock_h_spr, cur_ext_h < 0.0 ? 0.0 : cur_ext_h);
    dock_spring_set_target(&g_dock_h_spr, target_h, 0.35);

    double a0 = g_dock_blend_active ? g_dock_a_spr.pos : start_a;
    if (a0 < 0.0) a0 = 0.0;
    if (a0 > 1.0) a0 = 1.0;
    dock_spring_reset(&g_dock_a_spr, a0);
    dock_spring_set_target(&g_dock_a_spr, 1.0, 0.004);

    dock_spring_reset(&g_dock_ghost_a, 0.0);
    g_dock_nghost = 0;
    g_dock_osd_ghost = false;
    g_dock_last_want = true;
    g_dock_last_open_h = target_h;
    g_dock_blend_active = false;
    g_dirty = true;
}

static void nt_dock_sync_geom(int compact_w, int target_w, int target_h, bool update_state,
                              double *out_bar_w, double *out_bar_h, double *out_alpha) {
    if (update_state) {
        bool want = (g_cfg.dock_mode && g_ln_prog <= 0.001 && target_h > 0);
        double want_w = want ? (double)target_w : (double)compact_w;
        double want_h = want ? (double)target_h : 0.0;

        if (g_ln_prog > 0.001) {
            if (!g_dock_blend_active) {
                dock_spring_reset(&g_dock_h_spr, 0.0);
                dock_spring_reset(&g_dock_w_spr, (double)compact_w);
                dock_spring_reset(&g_dock_a_spr, 0.0);
            }
            dock_spring_reset(&g_dock_ghost_a, 0.0);
            g_dock_nghost = 0;
            g_dock_osd_ghost = false;
            g_dock_last_want = false;
            g_dock_last_open_h = 0.0;
        } else if (want) {
            g_dock_blend_active = false;
            if (g_osd.active) g_dock_osd_ghost = false;
            if (g_ntoasts > 0) g_dock_nghost = 0;
            if (!g_dock_h_spr.active && g_dock_h_spr.pos <= 0.5) {
                dock_spring_reset(&g_dock_w_spr, (double)compact_w);
                dock_spring_reset(&g_dock_h_spr, 0.0);
            }
            if (!g_dock_last_want) {
                dock_spring_reset(&g_dock_a_spr, 0.0);
            }
            dock_spring_set_target(&g_dock_h_spr, want_h, 0.35);
            dock_spring_set_target(&g_dock_w_spr, want_w, 0.35);
            dock_spring_set_target(&g_dock_a_spr, 1.0, 0.004);
            g_dock_last_want = true;
            g_dock_last_open_h = want_h;
        } else {
            if (!g_dock_h_spr.active && g_dock_h_spr.pos <= 0.5) {
                dock_spring_reset(&g_dock_h_spr, 0.0);
                dock_spring_reset(&g_dock_w_spr, (double)compact_w);
                dock_spring_reset(&g_dock_a_spr, 0.0);
                dock_spring_reset(&g_dock_ghost_a, 0.0);
                g_dock_last_open_h = 0.0;
                g_dock_nghost = 0;
                g_dock_osd_ghost = false;
            } else {
                dock_spring_set_target(&g_dock_h_spr, 0.0, 0.35);
                dock_spring_set_target(&g_dock_w_spr, (double)compact_w, 0.35);
                dock_spring_set_target(&g_dock_a_spr, 0.0, 0.004);
            }
            g_dock_last_want = false;
        }
    }

    double active_h = g_dock_h_spr.pos;
    double active_w = g_dock_w_spr.pos;
    if (active_h < 0.0) active_h = 0.0;
    if (active_w < (double)compact_w) active_w = (double)compact_w;

    if (active_h <= 0.5 && !g_dock_h_spr.active && g_dock_a_spr.pos <= 0.005) {
        *out_bar_w = (double)compact_w;
        *out_bar_h = (double)g_cfg.bar_height;
        *out_alpha = 0.0;
        return;
    }

    *out_bar_w = active_w;
    *out_bar_h = (double)g_cfg.bar_height + active_h;
    double ba = g_dock_a_spr.pos;
    if (ba < 0.0) ba = 0.0;
    if (ba > 1.0) ba = 1.0;
    *out_alpha = ba;
}

static void nt_dock_draw_toast_card(cairo_t *cr, ToastItem *t, int hit_idx,
                                    double x, double ry, double w, double h,
                                    double a, double pad_y, double now) {
    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, ry + 0.5, w - 28.0, 1.0);
    cairo_fill(cr);

    if (hit_idx >= 0 && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, ry, w, h, HIT_TOAST, hit_idx };

    const char *ico = nt_app_icon(t->app, t->icon, t->summary, t->urgency);
    double pad_l = ico ? 44.0 : 16.0;
    double inner_w = w - pad_l - 16.0;
    if (inner_w < 80.0) inner_w = 80.0;
    if (ico) {
        PangoLayout *li = make_layout(cr, ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, 14.5, NULL, NULL);
        draw_layout_center(cr, li, x + 22.0, ry + h * 0.5,
                           with_alpha(t->urgency == 2 ? g_pal.color12 : g_pal.fg, a));
        g_object_unref(li);
    }

    const char *app = nt_app_display(t->app);
    PangoLayout *la = make_layout_styled(cr, app, g_cfg.font_serif,
                                         PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 11.2, NULL, NULL);
    draw_layout_left_vcenter(cr, la, x + pad_l, ry + pad_y + 8.0,
                             with_alpha(g_pal.fg, (t->urgency == 2 ? 0.94 : 0.72) * a));
    g_object_unref(la);

    char meta[16];
    if (t->urgency == 2) {
        snprintf(meta, sizeof(meta), "crit");
    } else {
        double age = now - t->born_at;
        if (age < 1.0) snprintf(meta, sizeof(meta), "now");
        else if (age < 60.0) snprintf(meta, sizeof(meta), "%ds", (int)age);
        else snprintf(meta, sizeof(meta), "%dm", (int)(age / 60.0));
    }
    PangoLayout *lm = make_layout(cr, meta, g_cfg.font_main,
                                  t->urgency == 2 ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
                                  9.2, NULL, NULL);
    PangoRectangle mink;
    pango_layout_get_extents(lm, &mink, NULL);
    set_color(cr, with_alpha(t->urgency == 2 ? g_pal.color12 : g_pal.fg,
                             (t->urgency == 2 ? 0.95 : 0.52) * a));
    cairo_move_to(cr, x + w - 16.0 - ((double)mink.x + mink.width) / PANGO_SCALE,
                  ry + pad_y + 8.0 - ((double)mink.y + mink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, lm);
    g_object_unref(lm);

    int sh = 0;
    double sy = ry + pad_y + 16.0 + 4.0;
    PangoLayout *ls = nt_make_wrapped(cr, t->summary, g_cfg.font_main,
                                      PANGO_WEIGHT_BOLD, 10.8, inner_w, &sh);
    set_color(cr, with_alpha(g_pal.fg, a));
    cairo_move_to(cr, x + pad_l, sy);
    pango_cairo_show_layout(cr, ls);
    g_object_unref(ls);

    if (t->body[0]) {
        PangoLayout *lb = nt_make_wrapped(cr, t->body, g_cfg.font_main,
                                          PANGO_WEIGHT_NORMAL, 9.8, inner_w, NULL);
        set_color(cr, with_alpha(g_pal.fg, 0.78 * a));
        cairo_move_to(cr, x + pad_l, sy + sh + 3.0);
        pango_cairo_show_layout(cr, lb);
        g_object_unref(lb);
    }

    if (hit_idx >= 0 && g_cfg.notify_drain_bar && t->duration > 0.0 && t->duration < 3600.0) {
        double rem = t->expire_at - now;
        double frac = rem / t->duration;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        cairo_set_source_rgba(cr, 1, 1, 1, 0.08 * a);
        cairo_rectangle(cr, x, ry + h - 2.5, w, 2.5);
        cairo_fill(cr);
        set_color(cr, with_alpha(t->urgency == 2 ? g_pal.fg : g_pal.color12, a));
        cairo_rectangle(cr, x, ry + h - 2.5, w * frac, 2.5);
        cairo_fill(cr);
    }
}

static void nt_dock_draw_osd_row(cairo_t *cr, const OsdState *os, double x, double ry,
                                 double w, double osd_h, double a) {
    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 12.0, ry + 0.5, w - 24.0, 1.0);
    cairo_fill(cr);

    double cy = ry + osd_h * 0.5;
    PangoLayout *l_ico = make_layout(cr, os->icon, g_cfg.font_main, PANGO_WEIGHT_BOLD, 12.2, NULL, NULL);
    draw_layout_left_vcenter(cr, l_ico, x + 15.0, cy, with_alpha(g_pal.fg, a));
    g_object_unref(l_ico);

    const char *title = nt_osd_title_for(os);
    int tw = 0;
    PangoLayout *l_ttl = make_layout_styled(cr, title, g_cfg.font_serif,
                                            PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 10.8, &tw, NULL);
    draw_layout_left_vcenter(cr, l_ttl, x + 36.0, cy, with_alpha(g_pal.fg, 0.80 * a));
    g_object_unref(l_ttl);

    PangoLayout *l_lbl = make_layout(cr, os->label, g_cfg.font_main, PANGO_WEIGHT_BOLD, 10.2, NULL, NULL);
    PangoRectangle ink;
    pango_layout_get_extents(l_lbl, &ink, NULL);
    double lw = (double)ink.width / PANGO_SCALE;
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    set_color(cr, with_alpha(g_pal.fg, a));
    cairo_move_to(cr, x + w - 16.0 - (ix + lw), cy - (iy + ih * 0.5));
    pango_cairo_show_layout(cr, l_lbl);
    g_object_unref(l_lbl);

    double bx = x + 36.0 + tw + 10.0;
    double bx_end = x + w - 16.0 - fmax(lw, 30.0) - 10.0;
    double bar_len = bx_end - bx;
    if (bar_len >= 24.0) {
        double track_h = 4.0;
        rounded_rect(cr, bx, cy - track_h * 0.5, bar_len, track_h, 2.0);
        cairo_set_source_rgba(cr, 0.14, 0.14, 0.15, a);
        cairo_fill(cr);

        double frac = os->shown_pct / 100.0;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        if (frac > 0.005) {
            double fw = bar_len * frac;
            if (fw < track_h) fw = track_h;
            rounded_rect(cr, bx, cy - track_h * 0.5, fw, track_h, 2.0);
            set_color(cr, with_alpha(os->muted ? g_pal.secondary : g_pal.color12, a));
            cairo_fill(cr);
        }
    }
}

static void nt_dock_draw(cairo_t *cr, double x, double y, double w, double a,
                         double osd_h, const double card_h[TOAST_MAX_CAP]) {
    /* Lockstep ghost fade with retracting height so content never hard-pops to a blank box. */
    double ga = 0.0;
    if (g_dock_nghost > 0 || g_dock_osd_ghost) {
        if (!nt_dock_has_active_content() && g_dock_last_open_h > 1.0) {
            double hf = g_dock_h_spr.pos / g_dock_last_open_h;
            if (hf < 0.0) hf = 0.0;
            if (hf > 1.0) hf = 1.0;
            ga = hf * hf;
        } else {
            ga = g_dock_ghost_a.pos;
        }
    }
    if (ga < 0.0) ga = 0.0;
    if (ga > 1.0) ga = 1.0;
    if (a <= 0.01 && ga <= 0.01) return;
    double ry = y;
    double now = anim_now_sec();

    if (a > 0.01 && osd_h > 0.5 && g_cfg.osd_enabled && g_osd.active) {
        nt_dock_draw_osd_row(cr, &g_osd, x, ry, w, osd_h, a);
        ry += osd_h;
    } else if (g_dock_osd_ghost && ga > 0.01 && g_dock_osd_ghost_h > 0.5) {
        nt_dock_draw_osd_row(cr, &g_dock_osd_snap, x, ry, w, g_dock_osd_ghost_h, ga);
        ry += g_dock_osd_ghost_h;
    }

    double pad_y = g_cfg.toast_pad_y + 2.0;
    if (g_dock_nghost > 0 && ga > 0.01) {
        double gy = ry;
        for (int i = 0; i < g_dock_nghost; i++) {
            double gh = g_dock_ghost_h[i] >= 58.0 ? g_dock_ghost_h[i] : 58.0;
            nt_dock_draw_toast_card(cr, &g_dock_ghost[i], -1, x, gy, w, gh, ga, pad_y, now);
            gy += gh;
        }
    }
    if (a > 0.01 && g_cfg.toast_enabled && g_ntoasts > 0) {
        for (int i = 0; i < g_ntoasts; i++) {
            nt_dock_draw_toast_card(cr, &g_toasts[i], i, x, ry, w, card_h[i], a, pad_y, now);
            ry += card_h[i];
        }
    }
}

static bool nt_is_toast_surface(struct wl_surface *surf) {
    return (g_toast_surface != NULL && surf == g_toast_surface);
}

static void nt_set_ptr_surface(struct wl_surface *surf, double x, double y) {
    g_ptr_surface = surf;
    if (surf && surf == g_toast_surface) {
        g_toast_ptr_x = x;
        g_toast_ptr_y = y;
    }
}

static void nt_clear_ptr_surface(struct wl_surface *surf) {
    if (surf == g_ptr_surface) g_ptr_surface = NULL;
    if (surf == g_toast_surface) g_toast_ptr_x = g_toast_ptr_y = -1;
}

static bool nt_ptr_is_toast(void) {
    return (g_toast_surface != NULL && g_ptr_surface == g_toast_surface);
}

static void nt_toast_motion(double x, double y) {
    g_toast_ptr_x = x;
    g_toast_ptr_y = y;
}

static void nt_toast_click(double y) {
    for (int i = 0; i < g_ntoasts; i++) {
        if (y >= g_toasts[i].y0 && y <= g_toasts[i].y1) {
            nt_click_toast_at(i);
            return;
        }
    }
}

static void nt_apply_config_geom(void) {
    if (g_cfg.dock_mode) {
        nt_osd_destroy_surface();
        nt_toast_destroy_surface();
        g_dirty = true;
        return;
    }
    if (!g_cfg.osd_enabled && g_osd.surface)
        nt_osd_destroy_surface();
    if (g_cfg.osd_enabled && g_osd.active && !g_osd.surface)
        osd_ensure_surface();
    if (!g_cfg.toast_enabled && g_ntoasts > 0) {
        while (g_ntoasts > 0) nt_remove_toast_at(0, 3);
    } else if (g_cfg.toast_enabled && g_ntoasts > 0 && !g_toast_surface) {
        toast_ensure_surface();
        g_toast_dirty = true;
    }
    if (g_osd.layer) {
        zwlr_layer_surface_v1_set_margin(g_osd.layer, g_cfg.margin_top + g_cfg.bar_height + g_cfg.osd_margin_top, 0, 0, 0);
        g_osd.cur_w = g_osd.cur_h = 0;
        g_osd.dirty = true;
    }
    if (g_toast_layer) {
        zwlr_layer_surface_v1_set_margin(g_toast_layer, g_cfg.margin_top + g_cfg.bar_height + g_cfg.toast_margin_top, g_cfg.margin_lr, 0, 0);
        g_toast_cur_w = g_toast_cur_h = 0;
        g_toast_dirty = true;
    }
}

static void nt_toast_click_cur(void) {
    nt_toast_click(g_toast_ptr_y);
}

static void nt_drain_queue(void) {
    if (g_nt_pipe[0] >= 0) {
        char buf[64];
        while (read(g_nt_pipe[0], buf, sizeof(buf)) > 0) {}
    }
    double now = anim_now_sec();
    while (1) {
        PendingToast pt;
        bool has_pt = false;
        uint32_t cid = 0;
        bool has_cid = false;

        pthread_mutex_lock(&g_nt_lock);
        if (g_nt_qcount > 0) {
            pt = g_nt_queue[g_nt_qhead];
            g_nt_qhead = (g_nt_qhead + 1) % NT_QUEUE_CAP;
            g_nt_qcount--;
            has_pt = true;
        } else if (g_nt_ccount > 0) {
            cid = g_nt_close_q[g_nt_chead];
            g_nt_chead = (g_nt_chead + 1) % NT_QUEUE_CAP;
            g_nt_ccount--;
            has_cid = true;
        }
        pthread_mutex_unlock(&g_nt_lock);

        if (has_pt) {
            nt_hist_push(&pt);
            g_dirty = true;
            if (!g_cfg.toast_enabled || g_nt_dnd) {
                if (!g_cfg.toast_enabled) nt_emit_closed(pt.id, 3);
                continue;
            }
            int slot = -1;
            if (pt.replaces_id > 0) {
                for (int i = 0; i < g_ntoasts; i++)
                    if (g_toasts[i].id == pt.replaces_id) { slot = i; break; }
            }
            if (slot < 0) {
                while (g_ntoasts >= g_cfg.toast_max) nt_remove_toast_at(0, 1);
                slot = g_ntoasts++;
            }
            ToastItem *t = &g_toasts[slot];
            t->id = pt.id;
            snprintf(t->app, sizeof(t->app), "%s", pt.app);
            snprintf(t->icon, sizeof(t->icon), "%s", pt.icon);
            snprintf(t->summary, sizeof(t->summary), "%s", pt.summary);
            snprintf(t->body, sizeof(t->body), "%s", pt.body);
            t->urgency = pt.urgency;
            t->has_default_action = pt.has_default_action;
            double dur = pt.timeout_ms > 0 ? (double)pt.timeout_ms / 1000.0
                       : (pt.timeout_ms == 0 ? 3600.0 : (pt.urgency == 2 ? g_cfg.toast_timeout_critical_sec : g_cfg.toast_timeout_sec));
            t->born_at = now;
            t->duration = dur;
            t->expire_at = now + dur;
            if (g_cfg.dock_mode) {
                g_dirty = true;
            } else {
                toast_ensure_surface();
                g_toast_dirty = true;
            }
        } else if (has_cid) {
            for (int i = 0; i < g_ntoasts; i++) {
                if (g_toasts[i].id == cid) { nt_remove_toast_at(i, 3); break; }
            }
        } else {
            break;
        }
    }
}

static bool nt_dock_has_drain(void) {
    if (!g_cfg.dock_mode || !g_cfg.notify_drain_bar || g_ntoasts <= 0) return false;
    for (int i = 0; i < g_ntoasts; i++) {
        if (g_toasts[i].duration > 0.0 && g_toasts[i].duration < 3600.0)
            return true;
    }
    return false;
}

static bool nt_dock_has_fast_drain(void) {
    if (!g_cfg.dock_mode || !g_cfg.notify_drain_bar || g_ntoasts <= 0) return false;
    for (int i = 0; i < g_ntoasts; i++) {
        if (g_toasts[i].duration > 0.0 && g_toasts[i].duration <= 30.0)
            return true;
    }
    return false;
}

static bool nt_dock_needs_frame(void) {
    if (!g_cfg.dock_mode) return false;
    if (g_dock_h_spr.active || g_dock_w_spr.active ||
        g_dock_a_spr.active || g_dock_ghost_a.active) return true;
    if (g_osd.active && fabs(g_osd.shown_pct - g_osd.to_pct) > 0.05) return true;
    /* Smooth vsync-paced drain bar for normal toasts (<=30s); longer toasts tick at 4 Hz. */
    return nt_dock_has_fast_drain();
}

static int nt_poll_ms(void) {
    double now = anim_now_sec();
    if (g_cfg.dock_mode) {
        if (g_frame_cb) return 50;
        if (g_dock_h_spr.active || g_dock_w_spr.active ||
            g_dock_a_spr.active || g_dock_ghost_a.active)
            return 16;
        if (g_osd.active) {
            if (fabs(g_osd.shown_pct - g_osd.to_pct) > 0.05 || now >= g_osd.hide_at)
                return 16;
            int ms = (int)ceil((g_osd.hide_at - now) * 1000.0);
            if (ms < 16) ms = 16;
            if (ms > 500) ms = 500;
            return ms;
        }
        if (nt_dock_has_fast_drain())
            return 16;
        if (nt_dock_has_drain())
            return 250;
        if (g_ntoasts > 0) {
            int best = 500;
            for (int i = 0; i < g_ntoasts; i++) {
                double rem = g_toasts[i].expire_at - now;
                if (rem <= 0.0) return 16;
                int ms = (int)ceil(rem * 1000.0);
                if (ms < 16) ms = 16;
                if (ms < best) best = ms;
            }
            return best;
        }
        return 10000;
    }
    if (g_osd.surface != NULL) {
        if (g_osd.dirty || fabs(g_osd.shown_pct - g_osd.to_pct) > 0.05 || now >= g_osd.hide_at)
            return 16;
        double wait_s = g_osd.hide_at - now;
        int ms = (int)ceil(wait_s * 1000.0);
        if (ms < 16) ms = 16;
        if (ms > 500) ms = 500;
        return ms;
    }
    if (g_ntoasts > 0) {
        int best = 500;
        for (int i = 0; i < g_ntoasts; i++) {
            if (now - g_toasts[i].born_at < 0.22 || g_toasts[i].expire_at - now < 0.22)
                return 16;
            double until_fade = (g_toasts[i].expire_at - 0.22) - now;
            if (until_fade <= 0.0) return 16;
            int ms = (int)ceil(until_fade * 1000.0);
            if (ms < 16) ms = 16;
            if (ms < best) best = ms;
        }
        return best;
    }
    return 10000;
}

static void nt_tick_and_render(void) {
    nt_drain_queue();
    double now = anim_now_sec();

    if (g_cfg.dock_mode) {
        bool dock_ch = false;
        dock_ch |= dock_spring_tick(&g_dock_h_spr, now, 0.35, 4.0);
        dock_ch |= dock_spring_tick(&g_dock_w_spr, now, 0.35, 4.0);
        dock_ch |= dock_spring_tick(&g_dock_a_spr, now, 0.004, 0.05);
        dock_ch |= dock_spring_tick(&g_dock_ghost_a, now, 0.005, 0.05);
        if (!g_dock_h_spr.active && g_dock_h_spr.pos <= 0.5 && !nt_dock_has_active_content()) {
            g_dock_nghost = 0;
            g_dock_osd_ghost = false;
        } else if (!g_dock_ghost_a.active && g_dock_ghost_a.pos <= 0.01 && nt_dock_has_active_content()) {
            g_dock_nghost = 0;
            g_dock_osd_ghost = false;
        }
        if (dock_ch) g_dirty = true;

        if (g_osd.active) {
            double prev = g_osd.shown_pct;
            double vp = (now - g_osd.val_t0) / 0.10;
            if (vp >= 1.0) g_osd.shown_pct = g_osd.to_pct;
            else if (vp <= 0.0) g_osd.shown_pct = g_osd.from_pct;
            else g_osd.shown_pct = g_osd.from_pct + (g_osd.to_pct - g_osd.from_pct) * ease_out_cubic(vp);
            if (fabs(g_osd.shown_pct - prev) > 0.05) g_dirty = true;
            if (now >= g_osd.hide_at) {
                if (g_ln_prog <= 0.001) {
                    g_dock_osd_snap = g_osd;
                    g_dock_osd_ghost_h = (double)g_cfg.osd_dock_h;
                    g_dock_osd_ghost = true;
                    dock_spring_reset(&g_dock_ghost_a, g_dock_a_spr.pos);
                    dock_spring_set_target(&g_dock_ghost_a, 0.0, 0.005);
                }
                g_osd.active = false;
                g_dirty = true;
            }
        }
        if (g_ntoasts > 0) {
            for (int i = g_ntoasts - 1; i >= 0; i--) {
                if (now >= g_toasts[i].expire_at) nt_remove_toast_at(i, 1);
            }
            if (nt_dock_has_fast_drain()) {
                if (!g_frame_cb || now - g_last_render_ts >= 0.05) {
                    g_nt_last_drain_draw = now;
                    g_dirty = true;
                }
            } else if (nt_dock_has_drain() && (now - g_nt_last_drain_draw) >= 0.24) {
                g_nt_last_drain_draw = now;
                g_dirty = true;
            }
        }
        return;
    }

    if (g_osd.surface) {
        bool need = g_osd.dirty;
        double prev = g_osd.shown_pct;
        double vp = (now - g_osd.val_t0) / 0.10;
        if (vp >= 1.0) g_osd.shown_pct = g_osd.to_pct;
        else if (vp <= 0.0) g_osd.shown_pct = g_osd.from_pct;
        else g_osd.shown_pct = g_osd.from_pct + (g_osd.to_pct - g_osd.from_pct) * ease_out_cubic(vp);
        if (fabs(g_osd.shown_pct - prev) > 0.05) need = true;

        if (now >= g_osd.hide_at) {
            double fp = (now - g_osd.hide_at) / g_cfg.osd_fade_sec;
            if (fp >= 1.0) {
                g_osd.active = false;
                nt_osd_destroy_surface();
            } else {
                double na = 1.0 - ease_out_cubic(fp);
                if (fabs(na - g_osd.alpha) > 0.005) need = true;
                g_osd.alpha = na;
                if (need && (g_osd.dirty || now - g_nt_last_osd_draw >= 0.016)) {
                    g_nt_last_osd_draw = now;
                    nt_render_osd();
                }
            }
        } else {
            if (fabs(g_osd.alpha - 1.0) > 0.005) need = true;
            g_osd.alpha = 1.0;
            if (need && (g_osd.dirty || now - g_nt_last_osd_draw >= 0.016)) {
                g_nt_last_osd_draw = now;
                nt_render_osd();
            }
        }
    }

    if (g_ntoasts > 0) {
        for (int i = g_ntoasts - 1; i >= 0; i--) {
            if (now >= g_toasts[i].expire_at) nt_remove_toast_at(i, 1);
        }
        if (g_ntoasts > 0) {
            bool anim_t = g_toast_dirty;
            for (int i = 0; i < g_ntoasts && !anim_t; i++) {
                if (now - g_toasts[i].born_at < 0.22 || g_toasts[i].expire_at - now < 0.22)
                    anim_t = true;
            }
            if (anim_t && (g_toast_dirty || now - g_nt_last_toast_draw >= 0.016)) {
                g_nt_last_toast_draw = now;
                nt_render_toasts();
            }
        }
    }
}

/* ---- GDBus org.freedesktop.Notifications server ---- */

static const gchar g_nt_xml[] =
    "<node>"
    "  <interface name='org.freedesktop.Notifications'>"
    "    <method name='Notify'>"
    "      <arg type='s' name='app_name' direction='in'/>"
    "      <arg type='u' name='replaces_id' direction='in'/>"
    "      <arg type='s' name='app_icon' direction='in'/>"
    "      <arg type='s' name='summary' direction='in'/>"
    "      <arg type='s' name='body' direction='in'/>"
    "      <arg type='as' name='actions' direction='in'/>"
    "      <arg type='a{sv}' name='hints' direction='in'/>"
    "      <arg type='i' name='expire_timeout' direction='in'/>"
    "      <arg type='u' name='id' direction='out'/>"
    "    </method>"
    "    <method name='CloseNotification'>"
    "      <arg type='u' name='id' direction='in'/>"
    "    </method>"
    "    <method name='GetCapabilities'>"
    "      <arg type='as' name='capabilities' direction='out'/>"
    "    </method>"
    "    <method name='GetServerInformation'>"
    "      <arg type='s' name='name' direction='out'/>"
    "      <arg type='s' name='vendor' direction='out'/>"
    "      <arg type='s' name='version' direction='out'/>"
    "      <arg type='s' name='spec_version' direction='out'/>"
    "    </method>"
    "    <signal name='NotificationClosed'>"
    "      <arg type='u' name='id'/>"
    "      <arg type='u' name='reason'/>"
    "    </signal>"
    "    <signal name='ActionInvoked'>"
    "      <arg type='u' name='id'/>"
    "      <arg type='s' name='action_key'/>"
    "    </signal>"
    "  </interface>"
    "</node>";

static void nt_method_call(GDBusConnection *conn, const gchar *sender, const gchar *obj_path,
                           const gchar *iface, const gchar *method, GVariant *params,
                           GDBusMethodInvocation *inv, gpointer user_data) {
    (void)conn; (void)sender; (void)obj_path; (void)iface; (void)user_data;
    if (!strcmp(method, "GetCapabilities")) {
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
        g_variant_builder_add(&b, "s", "actions");
        g_variant_builder_add(&b, "s", "body");
        g_variant_builder_add(&b, "s", "body-markup");
        g_dbus_method_invocation_return_value(inv, g_variant_new("(as)", &b));
    } else if (!strcmp(method, "GetServerInformation")) {
        g_dbus_method_invocation_return_value(inv,
            g_variant_new("(ssss)", "fioren-bar", "Fioren", "1.0", "1.2"));
    } else if (!strcmp(method, "CloseNotification")) {
        guint32 id = 0;
        g_variant_get(params, "(u)", &id);
        pthread_mutex_lock(&g_nt_lock);
        if (g_nt_ccount < NT_QUEUE_CAP) {
            g_nt_close_q[g_nt_ctail] = id;
            g_nt_ctail = (g_nt_ctail + 1) % NT_QUEUE_CAP;
            g_nt_ccount++;
        }
        pthread_mutex_unlock(&g_nt_lock);
        nt_wake_main();
        g_dbus_method_invocation_return_value(inv, NULL);
    } else if (!strcmp(method, "Notify")) {
        const gchar *app = "", *icon = "", *sum = "", *body = "";
        guint32 repl = 0;
        gint32 timeout = -1;
        GVariantIter *acts = NULL, *hints = NULL;
        g_variant_get(params, "(&su&s&s&sasa{sv}i)", &app, &repl, &icon, &sum, &body, &acts, &hints, &timeout);
        int urgency = 1;
        if (hints) {
            gchar *hk = NULL;
            GVariant *hv = NULL;
            while (g_variant_iter_next(hints, "{sv}", &hk, &hv)) {
                if (!strcmp(hk, "urgency")) {
                    if (g_variant_is_of_type(hv, G_VARIANT_TYPE_BYTE))
                        urgency = g_variant_get_byte(hv);
                    else if (g_variant_is_of_type(hv, G_VARIANT_TYPE_INT32))
                        urgency = g_variant_get_int32(hv);
                }
                g_free(hk);
                g_variant_unref(hv);
            }
            g_variant_iter_free(hints);
        }
        bool has_default_action = false;
        if (acts) {
            const gchar *ak = NULL;
            gsize idx = 0;
            while (g_variant_iter_next(acts, "&s", &ak)) {
                if ((idx % 2 == 0) && ak && !strcmp(ak, "default"))
                    has_default_action = true;
                idx++;
            }
            g_variant_iter_free(acts);
        }

        pthread_mutex_lock(&g_nt_lock);
        uint32_t id = repl > 0 ? repl : nt_alloc_id_locked();
        if (g_nt_qcount < NT_QUEUE_CAP) {
            PendingToast *pt = &g_nt_queue[g_nt_qtail];
            pt->id = id;
            pt->replaces_id = repl;
            snprintf(pt->app, sizeof(pt->app), "%s", app ? app : "");
            snprintf(pt->icon, sizeof(pt->icon), "%s", icon ? icon : "");
            snprintf(pt->summary, sizeof(pt->summary), "%s", sum ? sum : "");
            snprintf(pt->body, sizeof(pt->body), "%s", body ? body : "");
            pt->urgency = urgency;
            pt->has_default_action = has_default_action;
            pt->timeout_ms = timeout;
            g_nt_qtail = (g_nt_qtail + 1) % NT_QUEUE_CAP;
            g_nt_qcount++;
        }
        pthread_mutex_unlock(&g_nt_lock);
        nt_wake_main();
        g_dbus_method_invocation_return_value(inv, g_variant_new("(u)", id));
    }
}

static const GDBusInterfaceVTable g_nt_vtable = {
    .method_call = nt_method_call,
    .get_property = NULL,
    .set_property = NULL,
};

static void nt_bus_acquired(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)name; (void)user_data;
    GDBusConnection *old_conn = NULL;
    guint old_reg = 0;
    pthread_mutex_lock(&g_nt_lock);
    old_conn = g_nt_conn;
    old_reg = g_nt_reg_id;
    g_nt_conn = conn ? g_object_ref(conn) : NULL;
    g_nt_reg_id = 0;
    pthread_mutex_unlock(&g_nt_lock);
    if (old_conn) {
        if (old_reg) g_dbus_connection_unregister_object(old_conn, old_reg);
        g_object_unref(old_conn);
    }
    if (!conn) return;
    GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(g_nt_xml, NULL);
    if (info) {
        GError *err = NULL;
        guint reg_id = g_dbus_connection_register_object(conn,
            "/org/freedesktop/Notifications", info->interfaces[0], &g_nt_vtable, NULL, NULL, &err);
        if (err) {
            fprintf(stderr, "fioren-bar: notify register failed: %s\n", err->message);
            g_error_free(err);
        } else {
            pthread_mutex_lock(&g_nt_lock);
            g_nt_reg_id = reg_id;
            pthread_mutex_unlock(&g_nt_lock);
        }
        g_dbus_node_info_unref(info);
    }
}

static void nt_name_lost(GDBusConnection *conn, const gchar *name, gpointer user_data) {
    (void)user_data;
    fprintf(stderr, "fioren-bar: lost dbus name %s (conn=%p)\n", name ? name : "", (void *)conn);
    if (!conn) {
        GDBusConnection *old_conn = NULL;
        guint old_reg = 0;
        pthread_mutex_lock(&g_nt_lock);
        old_conn = g_nt_conn;
        old_reg = g_nt_reg_id;
        g_nt_conn = NULL;
        g_nt_reg_id = 0;
        pthread_mutex_unlock(&g_nt_lock);
        if (old_conn) {
            if (old_reg) g_dbus_connection_unregister_object(old_conn, old_reg);
            g_object_unref(old_conn);
        }
    }
}

static gboolean nt_quit_loop_cb(gpointer data) {
    g_main_loop_quit((GMainLoop *)data);
    return G_SOURCE_REMOVE;
}

static void *nt_thread_main(void *arg) {
    (void)arg;
    GMainContext *ctx = g_main_context_new();
    g_main_context_push_thread_default(ctx);
    GMainLoop *loop = g_main_loop_new(ctx, FALSE);
    pthread_mutex_lock(&g_nt_lock);
    bool stop_already = g_nt_stop_req;
    if (!stop_already) {
        g_nt_loop = loop;
        g_nt_ctx = ctx;
    }
    g_nt_loop_ready = true;
    pthread_cond_broadcast(&g_nt_cond);
    pthread_mutex_unlock(&g_nt_lock);

    if (!stop_already) {
        g_nt_owner_id = g_bus_own_name(G_BUS_TYPE_SESSION,
            "org.freedesktop.Notifications", G_BUS_NAME_OWNER_FLAGS_NONE,
            nt_bus_acquired, NULL, nt_name_lost, NULL, NULL);
        g_main_loop_run(loop);
    }
    if (g_nt_owner_id) {
        g_bus_unown_name(g_nt_owner_id);
        g_nt_owner_id = 0;
    }
    GDBusConnection *old_conn = NULL;
    guint old_reg = 0;
    pthread_mutex_lock(&g_nt_lock);
    old_conn = g_nt_conn;
    old_reg = g_nt_reg_id;
    g_nt_conn = NULL;
    g_nt_reg_id = 0;
    g_nt_loop = NULL;
    g_nt_ctx = NULL;
    pthread_mutex_unlock(&g_nt_lock);
    if (old_conn) {
        if (old_reg) g_dbus_connection_unregister_object(old_conn, old_reg);
        g_object_unref(old_conn);
    }
    g_main_loop_unref(loop);
    g_main_context_pop_thread_default(ctx);
    g_main_context_unref(ctx);
    return NULL;
}

static void nt_push_internal(const char *app, const char *summary, const char *body,
                             int urgency, int timeout_ms) {
    pthread_mutex_lock(&g_nt_lock);
    uint32_t id = nt_alloc_id_locked();
    if (g_nt_qcount < NT_QUEUE_CAP) {
        PendingToast *pt = &g_nt_queue[g_nt_qtail];
        pt->id = id;
        pt->replaces_id = 0;
        snprintf(pt->app, sizeof(pt->app), "%s", app ? app : "System");
        pt->icon[0] = 0;
        snprintf(pt->summary, sizeof(pt->summary), "%s", summary ? summary : "");
        snprintf(pt->body, sizeof(pt->body), "%s", body ? body : "");
        pt->urgency = urgency;
        pt->has_default_action = false;
        pt->timeout_ms = timeout_ms;
        g_nt_qtail = (g_nt_qtail + 1) % NT_QUEUE_CAP;
        g_nt_qcount++;
    }
    pthread_mutex_unlock(&g_nt_lock);
    nt_wake_main();
}

static void nt_start(void) {
    if (pipe2(g_nt_pipe, O_CLOEXEC | O_NONBLOCK) < 0) {
        g_nt_pipe[0] = g_nt_pipe[1] = -1;
        return;
    }
    if (!getenv("DBUS_SESSION_BUS_ADDRESS")) return;
    pthread_mutex_lock(&g_nt_lock);
    g_nt_loop_ready = false;
    g_nt_stop_req = false;
    pthread_mutex_unlock(&g_nt_lock);
    if (pthread_create(&g_nt_thread, NULL, nt_thread_main, NULL) == 0)
        g_nt_started = true;
}

static void nt_stop(void) {
    nt_osd_destroy_surface();
    nt_toast_destroy_surface();
    if (g_nt_started) {
        pthread_mutex_lock(&g_nt_lock);
        g_nt_stop_req = true;
        while (!g_nt_loop_ready)
            pthread_cond_wait(&g_nt_cond, &g_nt_lock);
        if (g_nt_ctx && g_nt_loop) {
            /* Attach an idle source directly instead of g_main_context_invoke(), which
             * would execute synchronously on the caller thread if nt_thread_main() had
             * not entered g_main_loop_run() yet, deadlocking pthread_join(). */
            GSource *src = g_idle_source_new();
            g_source_set_callback(src, nt_quit_loop_cb, g_main_loop_ref(g_nt_loop),
                                  (GDestroyNotify)g_main_loop_unref);
            g_source_attach(src, g_nt_ctx);
            g_source_unref(src);
        }
        pthread_mutex_unlock(&g_nt_lock);
        pthread_join(g_nt_thread, NULL);
        g_nt_started = false;
    }
    pthread_mutex_lock(&g_nt_lock);
    if (g_nt_pipe[0] >= 0) close(g_nt_pipe[0]);
    if (g_nt_pipe[1] >= 0) close(g_nt_pipe[1]);
    g_nt_pipe[0] = g_nt_pipe[1] = -1;
    pthread_mutex_unlock(&g_nt_lock);
}

#endif

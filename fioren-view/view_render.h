#ifndef FIOREN_VIEW_RENDER_H
#define FIOREN_VIEW_RENDER_H

#include <cairo/cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define VIEW_THEME_COLORS "/tmp/fioren-theme/colors"
#define VIEW_MAX_HITS 64

typedef struct { double r, g, b, a; } VCol;
typedef struct {
    VCol bg, chrome, surface, fg, muted, accent, border;
} VPal;

typedef struct {
    bool exists;
    time_t mtime_sec;
    long mtime_nsec;
    off_t size;
} VStamp;

typedef enum {
    VHIT_NONE = 0,
    VHIT_CLOSE,
    VHIT_INFO,
    VHIT_PREV,
    VHIT_NEXT,
    VHIT_ZOOM_OUT,
    VHIT_ZOOM_IN,
    VHIT_FIT,
    VHIT_ACTUAL,
    VHIT_ROTATE,
    VHIT_FLIP,
    VHIT_FULLSCREEN,
    VHIT_SEEK_BAR,
    VHIT_SKIP_BACK,
    VHIT_SKIP_FWD,
    VHIT_PLAY_PAUSE,
    VHIT_STEP_BACK,
    VHIT_STEP_FWD,
    VHIT_MUTE,
    VHIT_VOL_BAR,
    VHIT_SPEED,
    VHIT_LOOP,
    VHIT_COPY_PATH,
    VHIT_SHOW_FM,
    VHIT_HUD_BG,
    VHIT_DRAWER_BG,
} VHitKind;

typedef struct {
    double x, y, w, h;
    VHitKind kind;
} VHitBox;

typedef struct { const char *k; const char *v; bool mono; } VRow;

typedef struct {
    bool is_video;
    bool fullscreen;
    bool info_open;
    bool playing;
    bool muted;
    bool loop;
    bool fit_mode;
    bool show_hover_ts;
    bool hud_active;
    bool toast_on;

    double hud_alpha;
    double win_w, win_h;
    double ui_scale;
    double zoom_pct;      /* actual visual zoom relative to source pixels */
    double pos_sec;
    double dur_sec;
    double buf_sec;
    double hov_sec;
    double hov_x;
    double volume;        /* 0.0 .. 1.0 */
    double speed;         /* 0.5 .. 2.0 */
    double fps;

    int file_idx;
    int file_count;
    int src_w, src_h;
    int rotate_deg;
    bool flip_h;

    char filename[256];
    char top_meta[256];
    char toast_msg[128];

    /* Image properties */
    char img_fmt[32];
    char img_color[48];
    char img_size[32];
    char img_mtime[32];
    char img_folder[96];

    /* Video metadata */
    char v_container[48];
    char v_total_br[32];
    char v_codec[48];
    char v_pix_fmt[32];
    char v_color[48];
    char v_bitrate[32];
    char a_codec[48];
    char a_rate[32];
    char a_chan[32];
    char a_bitrate[32];
    bool has_audio;

    /* Current decoded frame / image */
    cairo_surface_t *media_surf;
    double pan_x, pan_y;

    VHitBox hits[VIEW_MAX_HITS];
    int nhits;
} VRenderState;

static inline VCol v_hex(const char *s, double a) {
    unsigned r = 0, g = 0, b = 0;
    if (s && s[0] == '#') s++;
    if (s) sscanf(s, "%02x%02x%02x", &r, &g, &b);
    return (VCol){ r / 255.0, g / 255.0, b / 255.0, a };
}

static inline VCol v_with_a(VCol c, double a) { c.a = a; return c; }

static inline VCol v_mix(VCol a, VCol b, double t, double alpha) {
    return (VCol){
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        alpha,
    };
}

static inline void v_setc(cairo_t *cr, VCol c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static inline VStamp v_stat_stamp(const char *path) {
    VStamp st = {0};
    struct stat sb;
    if (path && stat(path, &sb) == 0) {
        st.exists = true;
        st.mtime_sec = sb.st_mtim.tv_sec;
        st.mtime_nsec = sb.st_mtim.tv_nsec;
        st.size = sb.st_size;
    }
    return st;
}

static inline bool v_stamp_eq(VStamp a, VStamp b) {
    return a.exists == b.exists && a.mtime_sec == b.mtime_sec &&
           a.mtime_nsec == b.mtime_nsec && a.size == b.size;
}

static inline VPal v_load_pal(VStamp *out_stamp) {
    VPal p;
    p.bg      = v_hex("#0b0b0c", 1.0);
    p.chrome  = v_hex("#0a0a0b", 0.90);
    p.surface = v_hex("#141416", 0.92);
    p.fg      = v_hex("#dbdcde", 1.0);
    p.muted   = v_hex("#8f9092", 1.0);
    p.accent  = v_hex("#959798", 1.0);
    p.border  = v_with_a(p.fg, 0.15);
    if (out_stamp) *out_stamp = v_stat_stamp(VIEW_THEME_COLORS);
    FILE *f = fopen(VIEW_THEME_COLORS, "r");
    if (!f) return p;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[64];
        int pi = -1;
        if (sscanf(line, " palette = %d = %63s", &pi, v) == 2) {
            if (pi == 12) p.accent = v_hex(v, 1.0);
        } else if (sscanf(line, " %63[^= \t] = %63s", k, v) == 2) {
            if (!strcmp(k, "background")) p.bg = v_hex(v, 1.0);
            else if (!strcmp(k, "foreground")) p.fg = v_hex(v, 1.0);
        }
    }
    fclose(f);
    p.chrome  = v_mix(p.bg, (VCol){0, 0, 0, 1}, 0.18, 0.90);
    p.surface = v_mix(p.bg, p.fg, 0.06, 0.92);
    p.muted   = v_mix(p.fg, p.bg, 0.38, 1.0);
    p.border  = v_with_a(p.fg, 0.15);
    return p;
}

static inline void v_hit_push(VRenderState *st, double x, double y, double w, double h, VHitKind k) {
    if (st->nhits >= VIEW_MAX_HITS) return;
    st->hits[st->nhits++] = (VHitBox){ x, y, w, h, k };
}

static inline void v_rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (w <= 0 || h <= 0) return;
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

static inline void v_capsule(cairo_t *cr, double x, double y, double w, double h, double r,
                             const VPal *p, double bg_a, double a) {
    cairo_new_path(cr);
    v_rrect(cr, x, y, w, h, r);
    v_setc(cr, v_with_a(p->chrome, bg_a * a));
    cairo_fill_preserve(cr);
    v_setc(cr, v_with_a(p->border, p->border.a * a));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

static inline PangoLayout *v_mk_lay(cairo_t *cr, const char *txt, const char *fam,
                                    PangoWeight wt, PangoStyle st, double px) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_new();
    pango_font_description_set_family(fd, fam);
    pango_font_description_set_weight(fd, wt);
    pango_font_description_set_style(fd, st);
    pango_font_description_set_absolute_size(fd, px * PANGO_SCALE);
    pango_layout_set_font_description(l, fd);
    pango_layout_set_text(l, txt ? txt : "", -1);
    pango_font_description_free(fd);
    return l;
}

static inline void v_txt_l_ellip(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                                 PangoStyle st, double px, double x, double cy, double max_w, VCol c) {
    PangoLayout *l = v_mk_lay(cr, s, fam, wt, st, px);
    if (max_w > 0.0) {
        pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
        pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_MIDDLE);
        pango_layout_set_single_paragraph_mode(l, TRUE);
    }
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    v_setc(cr, c);
    cairo_move_to(cr, x, cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static inline void v_txt_r(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                           double px, double rx, double cy, VCol c) {
    PangoLayout *l = v_mk_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    v_setc(cr, c);
    cairo_move_to(cr, rx - ((double)ink.x + ink.width) / PANGO_SCALE,
                  cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static inline void v_txt_c(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                           double px, double cx, double cy, VCol c) {
    PangoLayout *l = v_mk_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    v_setc(cr, c);
    cairo_move_to(cr, cx - ((double)ink.x + ink.width * 0.5) / PANGO_SCALE,
                  cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static inline void v_fmt_time(double sec, char *out, size_t cap) {
    if (sec < 0 || !isfinite(sec)) sec = 0;
    int s = (int)floor(sec + 0.0001);
    int h = s / 3600, m = (s % 3600) / 60, rem = s % 60;
    if (h > 0) snprintf(out, cap, "%d:%02d:%02d", h, m, rem);
    else snprintf(out, cap, "%02d:%02d", m, rem);
}

/* Crisp geometric vector icons (cairo_new_path prevents stray Pango links) */
static inline void v_ic_image(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    double w = sz, h = sz * 0.78;
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.5);
    v_rrect(cr, cx - w * 0.5, cy - h * 0.5, w, h, 2.5);
    cairo_stroke(cr);
    cairo_arc(cr, cx - w * 0.2, cy - h * 0.16, sz * 0.09, 0, M_PI * 2);
    cairo_fill(cr);
    cairo_move_to(cr, cx - w * 0.42, cy + h * 0.36);
    cairo_line_to(cr, cx - w * 0.12, cy + h * 0.02);
    cairo_line_to(cr, cx + w * 0.08, cy + h * 0.20);
    cairo_line_to(cr, cx + w * 0.24, cy - h * 0.04);
    cairo_line_to(cr, cx + w * 0.42, cy + h * 0.36);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_film(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    double w = sz, h = sz * 0.76;
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.5);
    v_rrect(cr, cx - w * 0.5, cy - h * 0.5, w, h, 2.2);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - w * 0.26, cy - h * 0.5); cairo_line_to(cr, cx - w * 0.26, cy + h * 0.5);
    cairo_move_to(cr, cx + w * 0.26, cy - h * 0.5); cairo_line_to(cr, cx + w * 0.26, cy + h * 0.5);
    cairo_move_to(cr, cx - w * 0.5, cy); cairo_line_to(cr, cx - w * 0.26, cy);
    cairo_move_to(cr, cx + w * 0.26, cy); cairo_line_to(cr, cx + w * 0.5, cy);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - sz * 0.08, cy - sz * 0.15);
    cairo_line_to(cr, cx + sz * 0.13, cy);
    cairo_line_to(cr, cx - sz * 0.08, cy + sz * 0.15);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_restore(cr);
}

static inline void v_ic_chev(cairo_t *cr, double cx, double cy, double sz, int dir, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.7);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double dx = dir * sz * 0.24, dy = sz * 0.36;
    cairo_move_to(cr, cx - dx, cy - dy);
    cairo_line_to(cr, cx + dx, cy);
    cairo_line_to(cr, cx - dx, cy + dy);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_pm(cairo_t *cr, double cx, double cy, double sz, bool plus, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    double r = sz * 0.36;
    cairo_move_to(cr, cx - r, cy); cairo_line_to(cr, cx + r, cy);
    if (plus) { cairo_move_to(cr, cx, cy - r); cairo_line_to(cr, cx, cy + r); }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_rotate(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    /* Standard clockwise rotate icon: 280-deg arc ending at 12:30 with tangent arrowhead */
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double r = sz * 0.39;
    double a0 = 0.22 * M_PI;   /* ~4 o'clock (open gap on upper-right) */
    double a1 = 1.62 * M_PI;   /* ~12:30 (arrowhead tip) */
    cairo_arc(cr, cx, cy, r, a0, a1);
    cairo_stroke(cr);
    /* Tangent unit vector at a1 moving clockwise (increasing angle in screen coords) */
    double ax = cx + r * cos(a1), ay = cy + r * sin(a1);
    double tx = -sin(a1), ty = cos(a1);   /* forward tangent */
    double nx =  cos(a1), ny = sin(a1);   /* outward normal */
    double hl = sz * 0.21, hw = sz * 0.20;
    cairo_new_path(cr);
    cairo_move_to(cr, ax - tx * hl * 0.8 + nx * hw, ay - ty * hl * 0.8 + ny * hw);
    cairo_line_to(cr, ax + tx * 1.1, ay + ty * 1.1);
    cairo_line_to(cr, ax - tx * hl * 1.1 - nx * hw, ay - ty * hl * 1.1 - ny * hw);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_flip(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    /* Symmetric horizontal flip icon: clean axis + balanced solid/outlined triangles */
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.35);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double hy = sz * 0.38, ox = sz * 0.42, gap = sz * 0.12;
    cairo_move_to(cr, cx, cy - hy); cairo_line_to(cr, cx, cy + hy);
    cairo_stroke(cr);
    /* Left filled triangle */
    cairo_new_path(cr);
    cairo_move_to(cr, cx - gap, cy - hy * 0.68);
    cairo_line_to(cr, cx - ox,  cy + hy * 0.68);
    cairo_line_to(cr, cx - gap, cy + hy * 0.68);
    cairo_close_path(cr);
    cairo_fill(cr);
    /* Right outlined triangle (exact mirror) */
    cairo_new_path(cr);
    cairo_move_to(cr, cx + gap, cy - hy * 0.68);
    cairo_line_to(cr, cx + ox,  cy + hy * 0.68);
    cairo_line_to(cr, cx + gap, cy + hy * 0.68);
    cairo_close_path(cr);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_fullscreen(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    double r = sz * 0.36, k = sz * 0.20;
    cairo_move_to(cr, cx - r, cy - r + k); cairo_line_to(cr, cx - r, cy - r); cairo_line_to(cr, cx - r + k, cy - r);
    cairo_move_to(cr, cx + r - k, cy - r); cairo_line_to(cr, cx + r, cy - r); cairo_line_to(cr, cx + r, cy - r + k);
    cairo_move_to(cr, cx - r, cy + r - k); cairo_line_to(cr, cx - r, cy + r); cairo_line_to(cr, cx - r + k, cy + r);
    cairo_move_to(cr, cx + r - k, cy + r); cairo_line_to(cr, cx + r, cy + r); cairo_line_to(cr, cx + r, cy + r - k);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_close(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.6);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    double r = sz * 0.30;
    cairo_move_to(cr, cx - r, cy - r); cairo_line_to(cr, cx + r, cy + r);
    cairo_move_to(cr, cx + r, cy - r); cairo_line_to(cr, cx - r, cy + r);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_ic_play(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c);
    cairo_move_to(cr, cx - sz * 0.26 + 1.5, cy - sz * 0.36);
    cairo_line_to(cr, cx + sz * 0.38 + 1.5, cy);
    cairo_line_to(cr, cx - sz * 0.26 + 1.5, cy + sz * 0.36);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_restore(cr);
}

static inline void v_ic_pause(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c);
    double bw = sz * 0.22, bh = sz * 0.68, gap = sz * 0.14;
    v_rrect(cr, cx - gap - bw, cy - bh * 0.5, bw, bh, 1.4); cairo_fill(cr);
    v_rrect(cr, cx + gap, cy - bh * 0.5, bw, bh, 1.4); cairo_fill(cr);
    cairo_restore(cr);
}

static inline void v_ic_step(cairo_t *cr, double cx, double cy, double sz, int dir, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c);
    double r = sz * 0.28;
    cairo_move_to(cr, cx - dir * r, cy - r);
    cairo_line_to(cr, cx + dir * r * 0.5, cy);
    cairo_line_to(cr, cx - dir * r, cy + r);
    cairo_close_path(cr);
    cairo_fill(cr);
    double bx = cx + dir * r * 0.85;
    cairo_rectangle(cr, bx - 1.0, cy - r, 2.0, r * 2);
    cairo_fill(cr);
    cairo_restore(cr);
}

static inline void v_ic_skip5(cairo_t *cr, double cx, double cy, double sz, int dir, VCol c) {
    cairo_save(cr);
    cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.45);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double r = sz * 0.52, acy = cy + 1.0;
    if (dir > 0) cairo_arc(cr, cx, acy, r, -M_PI * 0.08, M_PI * 1.48);
    else cairo_arc_negative(cr, cx, acy, r, M_PI * 1.08, -M_PI * 0.48);
    cairo_stroke(cr);
    double tx = cx + dir * 1.6, ty = acy - r;
    cairo_new_path(cr);
    cairo_move_to(cr, tx - dir * 3.8, ty - 3.4);
    cairo_line_to(cr, tx + dir * 0.8, ty);
    cairo_line_to(cr, tx - dir * 3.8, ty + 3.4);
    cairo_stroke(cr);
    v_txt_c(cr, "5", "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, 9.2, cx, acy + 0.5, c);
    cairo_restore(cr);
}

static inline void v_ic_speaker(cairo_t *cr, double cx, double cy, double sz, bool muted, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c);
    cairo_move_to(cr, cx - sz * 0.38, cy - sz * 0.18);
    cairo_line_to(cr, cx - sz * 0.14, cy - sz * 0.18);
    cairo_line_to(cr, cx + sz * 0.10, cy - sz * 0.38);
    cairo_line_to(cr, cx + sz * 0.10, cy + sz * 0.38);
    cairo_line_to(cr, cx - sz * 0.14, cy + sz * 0.18);
    cairo_line_to(cr, cx - sz * 0.38, cy + sz * 0.18);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_set_line_width(cr, 1.5); cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    if (muted) {
        cairo_move_to(cr, cx + sz * 0.22, cy - sz * 0.18);
        cairo_line_to(cr, cx + sz * 0.48, cy + sz * 0.18);
        cairo_move_to(cr, cx + sz * 0.48, cy - sz * 0.18);
        cairo_line_to(cr, cx + sz * 0.22, cy + sz * 0.18);
        cairo_stroke(cr);
    } else {
        cairo_arc(cr, cx + sz * 0.10, cy, sz * 0.24, -0.7, 0.7); cairo_stroke(cr);
        cairo_new_path(cr);
        cairo_arc(cr, cx + sz * 0.10, cy, sz * 0.42, -0.7, 0.7); cairo_stroke(cr);
    }
    cairo_restore(cr);
}

static inline void v_ic_loop(cairo_t *cr, double cx, double cy, double sz, VCol c) {
    cairo_save(cr); cairo_new_path(cr);
    v_setc(cr, c); cairo_set_line_width(cr, 1.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    double w = sz * 0.40, h = sz * 0.24;
    cairo_move_to(cr, cx - w, cy - 1); cairo_line_to(cr, cx - w, cy - h); cairo_line_to(cr, cx + w, cy - h);
    cairo_move_to(cr, cx + w - 4, cy - h - 3.5); cairo_line_to(cr, cx + w, cy - h); cairo_line_to(cr, cx + w - 4, cy - h + 3.5);
    cairo_move_to(cr, cx + w, cy + 1); cairo_line_to(cr, cx + w, cy + h); cairo_line_to(cr, cx - w, cy + h);
    cairo_move_to(cr, cx - w + 4, cy + h - 3.5); cairo_line_to(cr, cx - w, cy + h); cairo_line_to(cr, cx - w + 4, cy + h + 3.5);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static inline void v_diamond_slider(cairo_t *cr, double x, double w, double cy,
                                    double frac, double buf_frac, const VPal *p, double knob_r, double a) {
    if (frac < 0) frac = 0;
    if (frac > 1) frac = 1;
    cairo_save(cr); cairo_new_path(cr);
    cairo_set_line_width(cr, 2.0);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    v_setc(cr, v_with_a(p->fg, 0.16 * a));
    cairo_move_to(cr, x, cy); cairo_line_to(cr, x + w, cy); cairo_stroke(cr);
    if (buf_frac > frac) {
        if (buf_frac > 1) buf_frac = 1;
        v_setc(cr, v_with_a(p->fg, 0.30 * a));
        cairo_move_to(cr, x, cy); cairo_line_to(cr, x + w * buf_frac, cy); cairo_stroke(cr);
    }
    v_setc(cr, v_with_a(p->fg, a));
    cairo_move_to(cr, x, cy); cairo_line_to(cr, x + w * frac, cy); cairo_stroke(cr);
    double kx = x + w * frac;
    cairo_translate(cr, kx, cy);
    cairo_rotate(cr, M_PI * 0.25);
    cairo_rectangle(cr, -knob_r, -knob_r, knob_r * 2, knob_r * 2);
    v_setc(cr, v_with_a(p->fg, a));
    cairo_fill(cr);
    cairo_restore(cr);
}

static inline void v_draw_drawer(cairo_t *cr, VRenderState *st, double ww, double wh, double dw, const VPal *p) {
    double dx = ww - dw;
    v_setc(cr, v_with_a(p->chrome, 0.94));
    cairo_rectangle(cr, dx, 0, dw, wh); cairo_fill(cr);
    v_setc(cr, p->border);
    cairo_rectangle(cr, dx, 0, 1.0, wh); cairo_fill(cr);
    v_hit_push(st, dx, 0, dw, wh, VHIT_DRAWER_BG);

    double px = dx + 26.0, rw = dw - 52.0;
    double y = 42.0;
    const char *title = st->is_video ? "Media Info" : "Properties";
    v_txt_l_ellip(cr, title, "Noto Serif", PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 24.0, px, y, rw, p->fg);
    y += 28.0;
    v_txt_l_ellip(cr, st->filename, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                  11.6, px, y, rw, v_with_a(p->muted, 0.95));
    y += 20.0;
    v_setc(cr, v_with_a(p->fg, 0.12)); cairo_rectangle(cr, px, y, rw, 1.0); cairo_fill(cr);
    y += 20.0;

    if (!st->is_video) {
        char dimb[48], aspb[32], zmb[32];
        snprintf(dimb, sizeof(dimb), "%d × %d px", st->src_w, st->src_h);
        snprintf(aspb, sizeof(aspb), "%.2f : 1", st->src_h > 0 ? (double)st->src_w / st->src_h : 1.0);
        snprintf(zmb, sizeof(zmb), "%.0f%% (%.2f×)", st->zoom_pct, st->zoom_pct / 100.0);
        VRow r1[] = {
            { "Format", st->img_fmt, true },
            { "Dimensions", dimb, true },
            { "Aspect Ratio", aspb, true },
            { "Color Space", st->img_color, false },
            { "File Size", st->img_size, true },
            { "Zoom", zmb, true },
            { "Modified", st->img_mtime, true },
            { "Folder", st->img_folder, true },
        };
        v_txt_l_ellip(cr, "IMAGE", "Inter", PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL, 11.0, px, y, rw, v_with_a(p->accent, 0.95));
        y += 22.0;
        for (int i = 0; i < 8; i++) {
            v_txt_l_ellip(cr, r1[i].k, "Inter", PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 12.4, px, y, 110.0, v_with_a(p->muted, 0.92));
            v_txt_r(cr, r1[i].v, r1[i].mono ? "JetBrainsMono Nerd Font" : "Inter",
                    PANGO_WEIGHT_NORMAL, r1[i].mono ? 11.4 : 12.2, px + rw, y, p->fg);
            y += 28.0;
        }
        y += 10.0;
        v_setc(cr, v_with_a(p->fg, 0.08)); cairo_rectangle(cr, px, y, rw, 1.0); cairo_fill(cr);
        y += 20.0;
        VRow ks[] = {
            { "← / →", "Prev / Next image", false },
            { "+ / −", "Zoom in / out", false },
            { "0 / 1", "Fit / Actual 1:1", false },
            { "R / H", "Rotate / Flip", false },
            { "I", "Toggle properties", false },
            { "F", "Fullscreen", false },
            { "Esc / Q", "Close viewer", false },
        };
        v_txt_l_ellip(cr, "SHORTCUTS", "Inter", PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL, 11.0, px, y, rw, v_with_a(p->accent, 0.95));
        y += 22.0;
        for (int i = 0; i < 7; i++) {
            v_txt_l_ellip(cr, ks[i].k, "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 11.2, px + 4.0, y, 90.0, p->fg);
            v_txt_r(cr, ks[i].v, "Inter", PANGO_WEIGHT_NORMAL, 11.8, px + rw, y, v_with_a(p->muted, 0.94));
            y += 25.0;
        }
    } else {
        char dimb[48], fpsb[32], durb[32];
        snprintf(dimb, sizeof(dimb), "%d × %d", st->src_w, st->src_h);
        snprintf(fpsb, sizeof(fpsb), "%.2f fps", st->fps);
        v_fmt_time(st->dur_sec, durb, sizeof(durb));
        VRow rc[] = {
            { "Container", st->v_container, true },
            { "Duration", durb, true },
            { "File Size", st->img_size, true },
            { "Total Bitrate", st->v_total_br, true },
        };
        VRow rv[] = {
            { "Codec", st->v_codec, true },
            { "Resolution", dimb, true },
            { "Frame Rate", fpsb, true },
            { "Pixel Format", st->v_pix_fmt, true },
            { "Color Matrix", st->v_color, true },
            { "Bitrate", st->v_bitrate, true },
        };
        VRow ra[] = {
            { "Codec", st->has_audio ? st->a_codec : "None", true },
            { "Sample Rate", st->has_audio ? st->a_rate : "-", true },
            { "Channels", st->has_audio ? st->a_chan : "-", false },
            { "Bitrate", st->has_audio ? st->a_bitrate : "-", true },
        };
        const char *secs[3] = { "CONTAINER", "VIDEO STREAM", "AUDIO STREAM" };
        const VRow *arrs[3] = { rc, rv, ra };
        int cnts[3] = { 4, 6, 4 };
        for (int s = 0; s < 3; s++) {
            v_txt_l_ellip(cr, secs[s], "Inter", PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL, 10.8, px, y, rw, v_with_a(p->accent, 0.95));
            y += 20.0;
            for (int i = 0; i < cnts[s]; i++) {
                v_txt_l_ellip(cr, arrs[s][i].k, "Inter", PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 12.2, px, y, 110.0, v_with_a(p->muted, 0.92));
                v_txt_r(cr, arrs[s][i].v, arrs[s][i].mono ? "JetBrainsMono Nerd Font" : "Inter",
                        PANGO_WEIGHT_NORMAL, arrs[s][i].mono ? 11.4 : 12.0, px + rw, y, p->fg);
                y += 25.0;
            }
            y += 8.0;
            v_setc(cr, v_with_a(p->fg, 0.08)); cairo_rectangle(cr, px, y, rw, 1.0); cairo_fill(cr);
            y += 16.0;
        }
        if (y + 180.0 < wh - 76.0) {
            VRow ks[] = {
                { "Space", "Play / Pause", false },
                { "← / →", "Seek ±5s", false },
                { ", / .", "Step ±1 frame", false },
                { "[ / ]", "Playback speed", false },
                { "↑ / ↓", "Volume ±5%", false },
                { "M / L", "Mute / Loop", false },
                { "F / I", "Fullscreen / Info", false },
            };
            v_txt_l_ellip(cr, "SHORTCUTS", "Inter", PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_NORMAL, 10.8, px, y, rw, v_with_a(p->accent, 0.95));
            y += 20.0;
            for (int i = 0; i < 7; i++) {
                v_txt_l_ellip(cr, ks[i].k, "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 11.0, px + 4.0, y, 90.0, p->fg);
                v_txt_r(cr, ks[i].v, "Inter", PANGO_WEIGHT_NORMAL, 11.6, px + rw, y, v_with_a(p->muted, 0.94));
                y += 22.0;
            }
        }
    }

    double by = wh - 62.0, bh = 38.0, gap = 10.0, bw2 = (rw - gap) * 0.5;
    cairo_new_path(cr);
    v_rrect(cr, px, by, bw2, bh, 7.0);
    v_setc(cr, v_with_a(p->fg, 0.16)); cairo_set_line_width(cr, 1.0); cairo_stroke(cr);
    v_txt_c(cr, "Copy Path", "Inter", PANGO_WEIGHT_MEDIUM, 12.6, px + bw2 * 0.5, by + bh * 0.5, p->fg);
    v_hit_push(st, px, by, bw2, bh, VHIT_COPY_PATH);

    cairo_new_path(cr);
    v_rrect(cr, px + bw2 + gap, by, bw2, bh, 7.0);
    v_setc(cr, p->accent); cairo_fill(cr);
    v_txt_c(cr, "Show in FM", "Inter", PANGO_WEIGHT_SEMIBOLD, 12.6, px + bw2 + gap + bw2 * 0.5, by + bh * 0.5, p->bg);
    v_hit_push(st, px + bw2 + gap, by, bw2, bh, VHIT_SHOW_FM);
}

static inline void v_render(cairo_t *cr, VRenderState *st, const VPal *p) {
    st->nhits = 0;
    double ww = st->win_w, wh = st->win_h;
    double dw = (st->info_open && ww >= 720.0) ? (st->is_video ? 360.0 : 344.0) : 0.0;
    double aw = ww - dw;

    v_setc(cr, p->bg);
    cairo_rectangle(cr, 0, 0, ww, wh);
    cairo_fill(cr);

    /* Render image / video frame */
    if (st->media_surf && cairo_surface_status(st->media_surf) == CAIRO_STATUS_SUCCESS) {
        int iw = cairo_image_surface_get_width(st->media_surf);
        int ih = cairo_image_surface_get_height(st->media_surf);
        if (iw > 0 && ih > 0) {
            bool swapped = (!st->is_video && (st->rotate_deg == 90 || st->rotate_deg == 270));
            double eff_w = swapped ? (double)ih : (double)iw;
            double eff_h = swapped ? (double)iw : (double)ih;
            double fit_sc = fmin(aw / eff_w, wh / eff_h);
            double sc = st->is_video ? fit_sc : (st->fit_mode ? fit_sc : st->zoom_pct / 100.0);
            if (!st->is_video && st->fit_mode) st->zoom_pct = fit_sc * 100.0;

            cairo_save(cr);
            cairo_rectangle(cr, 0, 0, aw, wh);
            cairo_clip(cr);
            cairo_translate(cr, aw * 0.5 + st->pan_x, wh * 0.5 + st->pan_y);
            if (!st->is_video) {
                if (st->rotate_deg != 0) cairo_rotate(cr, (double)st->rotate_deg * M_PI / 180.0);
                if (st->flip_h) cairo_scale(cr, -1.0, 1.0);
            }
            cairo_scale(cr, sc, sc);
            cairo_set_source_surface(cr, st->media_surf, -iw * 0.5, -ih * 0.5);
            cairo_filter_t flt = CAIRO_FILTER_BEST;
            if (!st->is_video && fabs(sc - 1.0) < 0.005) flt = CAIRO_FILTER_NEAREST;
            else if (!st->is_video && sc >= 2.5) flt = CAIRO_FILTER_NEAREST;
            else if (st->is_video) flt = CAIRO_FILTER_BILINEAR;
            cairo_pattern_set_filter(cairo_get_source(cr), flt);
            cairo_paint(cr);
            cairo_restore(cr);
        }
    } else {
        v_txt_c(cr, st->is_video ? "Loading video..." : "Unable to load media",
                "Inter", PANGO_WEIGHT_NORMAL, 15.0, aw * 0.5, wh * 0.5, v_with_a(p->muted, 0.85));
    }

    /* Calm dim + centered outline Play button when video is paused */
    if (st->is_video && !st->playing && st->media_surf) {
        cairo_set_source_rgba(cr, 0, 0, 0, 0.22);
        cairo_rectangle(cr, 0, 0, aw, wh);
        cairo_fill(cr);
        cairo_new_path(cr);
        cairo_arc(cr, aw * 0.5, wh * 0.5, 42.0, 0, M_PI * 2);
        v_setc(cr, v_with_a(p->chrome, 0.80)); cairo_fill_preserve(cr);
        v_setc(cr, v_with_a(p->fg, 0.36)); cairo_set_line_width(cr, 1.4); cairo_stroke(cr);
        v_ic_play(cr, aw * 0.5, wh * 0.5, 32.0, p->fg);
    }

    double a = st->hud_alpha;
    if (a > 0.02) {
        /* Top floating capsule */
        double pad = 18.0, th = 44.0, tw = fmax(240.0, aw - pad * 2.0);
        v_capsule(cr, pad, 16.0, tw, th, 10.0, p, 0.92, a);
        v_hit_push(st, pad, 16.0, tw, th, VHIT_HUD_BG);
        double cy = 16.0 + th * 0.5;
        if (st->is_video) v_ic_film(cr, pad + 26.0, cy, 17.0, v_with_a(p->fg, 0.88 * a));
        else v_ic_image(cr, pad + 26.0, cy, 17.0, v_with_a(p->fg, 0.88 * a));

        double bx_close = pad + tw - 24.0;
        double bx_info  = bx_close - 34.0;
        if (st->info_open) {
            cairo_new_path(cr);
            v_rrect(cr, bx_info - 13.5, cy - 13.5, 27.0, 27.0, 7.0);
            v_setc(cr, v_with_a(p->accent, a)); cairo_fill(cr);
        }
        v_txt_c(cr, "i", "Noto Serif", PANGO_WEIGHT_BOLD, 14.5, bx_info, cy,
                st->info_open ? v_with_a(p->bg, a) : v_with_a(p->fg, 0.88 * a));
        v_ic_close(cr, bx_close, cy, 15.0, v_with_a(p->fg, 0.84 * a));
        v_hit_push(st, bx_info - 16.0, 16.0, 32.0, th, VHIT_INFO);
        v_hit_push(st, bx_close - 16.0, 16.0, 32.0, th, VHIT_CLOSE);

        if (aw >= 780.0) {
            v_txt_r(cr, st->top_meta, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL,
                    11.8, bx_info - 28.0, cy, v_with_a(p->muted, 0.96 * a));
            v_txt_l_ellip(cr, st->filename, "Inter", PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                          13.8, pad + 44.0, cy, fmax(120.0, tw * 0.36), v_with_a(p->fg, a));
        } else {
            v_txt_l_ellip(cr, st->filename, "Inter", PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                          13.4, pad + 44.0, cy, fmax(80.0, bx_info - 70.0), v_with_a(p->fg, a));
        }

        /* Zoom chip for image when zoomed */
        if (!st->is_video && !st->fit_mode) {
            char zb[48];
            snprintf(zb, sizeof(zb), "%.0f%%  ·  Drag to pan", st->zoom_pct);
            v_capsule(cr, pad, 72.0, 198.0, 28.0, 7.0, p, 0.84, a);
            v_txt_c(cr, zb, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, 11.0, pad + 99.0, 86.0, v_with_a(p->fg, 0.88 * a));
        }

        /* Bottom floating control bar */
        if (!st->is_video) {
            double bw = 446.0, bh = 46.0;
            if (bw > aw - 32.0) bw = aw - 32.0;
            double x = (aw - bw) * 0.5, y = wh - bh - 24.0;
            v_capsule(cr, x, y, bw, bh, 10.0, p, 0.90, a);
            v_hit_push(st, x, y, bw, bh, VHIT_HUD_BG);
            double bcy = y + bh * 0.5;
            double cx = x + 28.0;
            double step_sc = bw / 446.0;

            v_ic_chev(cr, cx, bcy, 16.0, -1, v_with_a(p->fg, st->file_count > 1 ? 0.88 * a : 0.30 * a));
            v_hit_push(st, cx - 16.0, y, 32.0, bh, VHIT_PREV); cx += 34.0 * step_sc;
            v_ic_chev(cr, cx, bcy, 16.0, +1, v_with_a(p->fg, st->file_count > 1 ? 0.88 * a : 0.30 * a));
            v_hit_push(st, cx - 16.0, y, 32.0, bh, VHIT_NEXT); cx += 24.0 * step_sc;
            v_setc(cr, v_with_a(p->fg, 0.14 * a)); cairo_rectangle(cr, cx, bcy - 11.0, 1.0, 22.0); cairo_fill(cr); cx += 26.0 * step_sc;

            v_ic_pm(cr, cx, bcy, 15.0, false, v_with_a(p->fg, 0.88 * a));
            v_hit_push(st, cx - 16.0, y, 32.0, bh, VHIT_ZOOM_OUT); cx += 44.0 * step_sc;
            char zlbl[16];
            snprintf(zlbl, sizeof(zlbl), "%.0f%%", st->zoom_pct);
            v_txt_c(cr, zlbl, "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, 12.6, cx, bcy, v_with_a(p->fg, a));
            cx += 44.0 * step_sc;
            v_ic_pm(cr, cx, bcy, 15.0, true, v_with_a(p->fg, 0.88 * a));
            v_hit_push(st, cx - 16.0, y, 32.0, bh, VHIT_ZOOM_IN); cx += 36.0 * step_sc;

            if (st->fit_mode) {
                cairo_new_path(cr);
                v_rrect(cr, cx - 20.0, bcy - 13.0, 40.0, 26.0, 6.0);
                v_setc(cr, v_with_a(p->accent, 0.30 * a)); cairo_fill(cr);
            }
            v_txt_c(cr, "Fit", "Inter", st->fit_mode ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL,
                    12.6, cx, bcy, v_with_a(p->fg, (st->fit_mode ? 1.0 : 0.72) * a));
            v_hit_push(st, cx - 22.0, y, 44.0, bh, VHIT_FIT); cx += 48.0 * step_sc;

            bool is_11 = (!st->fit_mode && fabs(st->zoom_pct - 100.0) < 0.6);
            if (is_11) {
                cairo_new_path(cr);
                v_rrect(cr, cx - 20.0, bcy - 13.0, 40.0, 26.0, 6.0);
                v_setc(cr, v_with_a(p->accent, 0.30 * a)); cairo_fill(cr);
            }
            v_txt_c(cr, "1:1", "JetBrainsMono Nerd Font", is_11 ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL,
                    12.0, cx, bcy, v_with_a(p->fg, (is_11 ? 1.0 : 0.72) * a));
            v_hit_push(st, cx - 22.0, y, 44.0, bh, VHIT_ACTUAL); cx += 32.0 * step_sc;

            v_setc(cr, v_with_a(p->fg, 0.14 * a)); cairo_rectangle(cr, cx, bcy - 11.0, 1.0, 22.0); cairo_fill(cr); cx += 26.0 * step_sc;
            v_ic_rotate(cr, cx, bcy, 16.0, v_with_a(p->fg, 0.88 * a));
            v_hit_push(st, cx - 17.0, y, 34.0, bh, VHIT_ROTATE); cx += 38.0 * step_sc;
            v_ic_flip(cr, cx, bcy, 16.0, v_with_a(p->fg, st->flip_h ? 1.0 * a : 0.88 * a));
            v_hit_push(st, cx - 17.0, y, 34.0, bh, VHIT_FLIP); cx += 38.0 * step_sc;
            v_ic_fullscreen(cr, cx, bcy, 16.0, v_with_a(p->fg, 0.88 * a));
            v_hit_push(st, cx - 17.0, y, 34.0, bh, VHIT_FULLSCREEN);
        } else {
            double bw = fmin(1060.0, aw - 48.0), bh = 88.0;
            double x = (aw - bw) * 0.5, y = wh - bh - 24.0;
            v_capsule(cr, x, y, bw, bh, 12.0, p, 0.90, a);
            v_hit_push(st, x, y, bw, bh, VHIT_HUD_BG);

            double ty = y + 26.0;
            double tx0 = x + 76.0, tx1 = x + bw - 76.0, tlen = fmax(60.0, tx1 - tx0);
            char ct[24], dt[24];
            v_fmt_time(st->pos_sec, ct, sizeof(ct));
            v_fmt_time(st->dur_sec, dt, sizeof(dt));
            v_txt_l_ellip(cr, ct, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 12.0, x + 22.0, ty, 60.0, v_with_a(p->fg, a));
            v_txt_r(cr, dt, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, 12.0, x + bw - 22.0, ty, v_with_a(p->muted, 0.96 * a));

            double frac = st->dur_sec > 0.0 ? (st->pos_sec / st->dur_sec) : 0.0;
            double bfrac = st->dur_sec > 0.0 ? (st->buf_sec / st->dur_sec) : 0.0;
            v_diamond_slider(cr, tx0, tlen, ty, frac, bfrac, p, 5.2, a);
            v_hit_push(st, tx0 - 6.0, ty - 14.0, tlen + 12.0, 28.0, VHIT_SEEK_BAR);

            if (st->show_hover_ts && st->dur_sec > 0.0) {
                double hx = fmax(tx0, fmin(tx1, st->hov_x));
                char ht[24]; v_fmt_time(st->hov_sec, ht, sizeof(ht));
                v_setc(cr, v_with_a(p->fg, 0.45 * a));
                cairo_rectangle(cr, hx - 0.5, ty - 7.0, 1.0, 14.0); cairo_fill(cr);
                v_capsule(cr, hx - 28.0, ty - 34.0, 56.0, 22.0, 5.0, p, 0.95, a);
                v_txt_c(cr, ht, "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, 11.0, hx, ty - 23.0, v_with_a(p->fg, a));
            }

            /* Controls row */
            double ry = y + 61.0;
            double cx = x + 36.0;
            v_ic_skip5(cr, cx, ry, 20.0, -1, v_with_a(p->fg, 0.86 * a));
            v_hit_push(st, cx - 18.0, ry - 18.0, 36.0, 36.0, VHIT_SKIP_BACK); cx += 46.0;

            cairo_new_path(cr);
            cairo_arc(cr, cx, ry, 18.0, 0, M_PI * 2);
            v_setc(cr, v_with_a(p->accent, a)); cairo_fill(cr);
            if (st->playing) v_ic_pause(cr, cx, ry, 16.0, v_with_a(p->bg, a));
            else v_ic_play(cr, cx, ry, 16.0, v_with_a(p->bg, a));
            v_hit_push(st, cx - 20.0, ry - 20.0, 40.0, 40.0, VHIT_PLAY_PAUSE); cx += 46.0;

            v_ic_skip5(cr, cx, ry, 20.0, +1, v_with_a(p->fg, 0.86 * a));
            v_hit_push(st, cx - 18.0, ry - 18.0, 36.0, 36.0, VHIT_SKIP_FWD); cx += 38.0;

            v_setc(cr, v_with_a(p->fg, 0.14 * a)); cairo_rectangle(cr, cx, ry - 10.0, 1.0, 20.0); cairo_fill(cr); cx += 24.0;
            v_ic_step(cr, cx, ry, 15.0, -1, v_with_a(p->fg, 0.82 * a));
            v_hit_push(st, cx - 14.0, ry - 16.0, 28.0, 32.0, VHIT_STEP_BACK); cx += 30.0;
            v_ic_step(cr, cx, ry, 15.0, +1, v_with_a(p->fg, 0.82 * a));
            v_hit_push(st, cx - 14.0, ry - 16.0, 28.0, 32.0, VHIT_STEP_FWD); cx += 26.0;

            if (bw >= 620.0) {
                char idx[32];
                snprintf(idx, sizeof(idx), "%d / %d", st->file_idx + 1, st->file_count > 0 ? st->file_count : 1);
                v_txt_l_ellip(cr, idx, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                              11.6, cx, ry, 80.0, v_with_a(p->muted, 0.92 * a));
            }

            /* Right cluster */
            double rx = x + bw - 26.0;
            v_ic_fullscreen(cr, rx, ry, 16.0, v_with_a(p->fg, 0.86 * a));
            v_hit_push(st, rx - 16.0, ry - 16.0, 32.0, 32.0, VHIT_FULLSCREEN); rx -= 38.0;

            v_ic_loop(cr, rx, ry, 17.0, v_with_a(st->loop ? p->fg : p->fg, (st->loop ? 1.0 : 0.45) * a));
            v_hit_push(st, rx - 16.0, ry - 16.0, 32.0, 32.0, VHIT_LOOP); rx -= 46.0;

            /* Plain text speed control (no bg, no outline) */
            char spd[16];
            if (fabs(st->speed - floor(st->speed)) < 0.01) snprintf(spd, sizeof(spd), "%.1f×", st->speed);
            else snprintf(spd, sizeof(spd), "%.2g×", st->speed);
            v_txt_c(cr, spd, "JetBrainsMono Nerd Font", PANGO_WEIGHT_MEDIUM, 12.0, rx, ry, v_with_a(p->fg, 0.90 * a));
            v_hit_push(st, rx - 24.0, ry - 15.0, 48.0, 30.0, VHIT_SPEED); rx -= 52.0;

            if (bw >= 540.0) {
                char vb[16];
                snprintf(vb, sizeof(vb), st->muted ? "Mute" : "%.0f%%", st->volume * 100.0);
                v_txt_r(cr, vb, "JetBrainsMono Nerd Font", PANGO_WEIGHT_NORMAL, 11.4, rx, ry, v_with_a(p->muted, 0.95 * a));
                rx -= 132.0;
                v_diamond_slider(cr, rx, 92.0, ry, st->muted ? 0.0 : st->volume, 0.0, p, 4.2, a);
                v_hit_push(st, rx - 6.0, ry - 14.0, 104.0, 28.0, VHIT_VOL_BAR);
                rx -= 22.0;
                v_ic_speaker(cr, rx, ry, 16.0, st->muted || st->volume <= 0.001, v_with_a(p->fg, 0.88 * a));
                v_hit_push(st, rx - 16.0, ry - 16.0, 32.0, 32.0, VHIT_MUTE);
            }
        }
    }

    if (st->toast_on && st->toast_msg[0]) {
        v_capsule(cr, aw * 0.5 - 92.0, 74.0, 184.0, 30.0, 7.0, p, 0.92, 1.0);
        v_txt_c(cr, st->toast_msg, "Inter", PANGO_WEIGHT_MEDIUM, 12.0, aw * 0.5, 89.0, p->fg);
    }

    if (dw > 0.0) v_draw_drawer(cr, st, ww, wh, dw, p);
}

#endif

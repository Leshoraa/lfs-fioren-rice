#ifndef FIOREN_FM_RENDER_H
#define FIOREN_FM_RENDER_H

#include <cairo/cairo.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <time.h>

#include "config.h"
#include "fs_ops.h"

#define FM_MAX_HITS 2048
#define FM_RESERVED_OVERLAY_HITS 64
#define FM_MAX_CTX 16
#define FM_MAX_HIST 64

typedef enum {
    HIT_NONE = 0,
    HIT_NEW_DIR,
    HIT_BACK,
    HIT_FWD,
    HIT_UP,
    HIT_RELOAD,
    HIT_VIEW_MODE,
    HIT_PATH_BAR,
    HIT_HIDDEN_BTN,
    HIT_MENU_BTN,
    HIT_FILTER_CLEAR,
    HIT_SB_PLACE,
    HIT_SB_DEVICE,
    HIT_SB_BOOKMARK,
    HIT_ENTRY,
    HIT_SORT_COL,
    HIT_SCROLL_TRACK,
    HIT_SCROLL_THUMB,
    HIT_CTX_ITEM,
    HIT_MODAL_BG,
    HIT_MODAL_OK,
    HIT_MODAL_CANCEL,
    HIT_MODAL_FMT,
    HIT_MODAL_QUAL,
    HIT_MODAL_SIZE,
    HIT_MODAL_COPY_PATH,
    HIT_MODAL_INPUT,
    HIT_PICK_OK,
    HIT_PICK_CANCEL,
    HIT_PICK_INPUT,
} FmHitKind;

typedef struct {
    double x, y, w, h;
    FmHitKind kind;
    int arg;
} FmHitBox;

typedef enum {
    CTX_NONE = 0,
    CTX_OPEN,
    CTX_TERM,
    CTX_NEW_DIR,
    CTX_NEW_FILE,
    CTX_RENAME,
    CTX_COPY,
    CTX_CUT,
    CTX_PASTE,
    CTX_COPY_PATH,
    CTX_COMPRESS_IMG,
    CTX_ZIP,
    CTX_TAR_GZ,
    CTX_EXTRACT_HERE,
    CTX_EXTRACT_DIR,
    CTX_TRASH,
    CTX_DELETE,
    CTX_EMPTY_TRASH,
    CTX_SELECT_ALL,
    CTX_TOGGLE_HIDDEN,
    CTX_FILTER,
    CTX_SORT_NAME,
    CTX_SORT_SIZE,
    CTX_SORT_TYPE,
    CTX_SORT_MTIME,
    CTX_SORT_ASC,
    CTX_FOLDERS_FIRST,
    CTX_PROPS,
    CTX_QUIT,
} FmCtxAction;

typedef struct {
    FmCtxAction act;
    const char *icon;
    char label[64];
    const char *key;
    bool sep_before;
} FmCtxItem;

typedef enum {
    MODAL_NONE = 0,
    MODAL_PROMPT_MKDIR,
    MODAL_PROMPT_NEWFILE,
    MODAL_PROMPT_RENAME,
    MODAL_PROMPT_ZIP,
    MODAL_PROMPT_TAR,
    MODAL_COMPRESS_IMG,
    MODAL_CONFIRM_DEL,
    MODAL_PROPS,
} FmModalKind;

typedef enum {
    PLACE_HOME = 0,
    PLACE_DESKTOP,
    PLACE_COMPUTER,
    PLACE_APPS,
    PLACE_TRASH,
} FmPlaceKind;

typedef struct {
    int win_w;
    int win_h;
    char cwd[1024];
    char home[512];
    char trash_files[640];
    bool in_apps;
    bool in_trash;

    char hist[FM_MAX_HIST][1024];
    int hist_len;
    int hist_pos;

    FmEntry entries[FM_MAX_ENTRIES];
    int nentries;
    int hidden_cnt;
    int focus_idx;
    int anchor_idx;
    int hov_idx;

    FmDevice devs[FM_MAX_DEVS];
    int ndevs;

    FmViewMode view_mode;
    FmSortCol sort_col;
    bool sort_asc;
    bool folders_first;
    bool show_hidden;

    /* Path bar editing */
    bool path_editing;
    char path_buf[1024];
    int path_cur;

    /* Filter/search bar */
    bool filter_open;
    char filter_buf[256];

    /* Scrolling */
    double scroll_y;
    double content_h;
    double view_top_y;
    double view_h;
    bool scroll_dragging;
    double scroll_drag_off;

    /* Rubber-band selection */
    bool rb_active;
    double rb_x0, rb_y0, rb_x1, rb_y1;

    /* Drag & drop visual highlight */
    bool dnd_active;
    bool dnd_external;
    int dnd_count;
    int dnd_hov_entry;     /* entry index if hovering folder */
    int dnd_hov_place;     /* FmPlaceKind or -1 */
    int dnd_hov_dev;       /* dev index or -1 */
    int dnd_hov_bm;        /* bookmark index or -1 */
    bool dnd_hov_bg;

    /* Clipboard indicator */
    int clip_count;
    bool clip_cut;

    /* Context / overflow menu */
    bool ctx_open;
    double ctx_x, ctx_y;
    int ctx_hov;
    FmCtxItem ctx_items[FM_MAX_CTX];
    int nctx;

    /* Modals */
    FmModalKind modal;
    char modal_title[64];
    char modal_input[512];
    int modal_cur;
    char modal_msg[256];
    int modal_btn_focus; /* 0=ok/confirm, 1=cancel */
    bool modal_del_perm;
    int modal_img_fmt;   /* 0=JPEG, 1=PNG */
    int modal_img_qual;  /* 60, 75, 85, 95 */
    int modal_img_max;   /* 0=Original, 1920, 1280, 800 */
    int modal_props_idx;
    char modal_props_dims[32];

    /* Status toast */
    char status_msg[192];
    double status_until;
    bool job_busy;
    char job_label[96];

    /* Cursor blink */
    double blink_t0;
    bool blink_on;

    /* Pointer hover */
    FmHitKind hov_kind;
    int hov_arg;

    /* Optional XDG portal file-picker mode */
    int pick_mode;            /* 0=normal, 1=open, 2=open-multi, 3=dir, 4=save */
    char pick_title[128];
    char pick_name[256];
    bool pick_name_focus;
    char pick_out[1024];

    /* Hit boxes built each frame */
    FmHitBox hits[FM_MAX_HITS];
    int nhits;

    /* Free space cache */
    uint64_t fs_free;
    uint64_t fs_total;
} FmState;

static inline void fm_set_c(cairo_t *cr, Color c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static inline void fm_rrect(cairo_t *cr, double x, double y, double w, double h, double r) {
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

static PangoLayout *fm_make_lay(cairo_t *cr, const char *txt, const char *fam,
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

static void fm_txt_l(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                     double px, double x, double cy, Color c) {
    PangoLayout *l = fm_make_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    fm_set_c(cr, c);
    cairo_move_to(cr, x, cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void fm_txt_l_ellip(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                           double px, double x, double cy, double max_w, Color c) {
    PangoLayout *l = fm_make_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    pango_layout_set_width(l, (int)(fmax(10.0, max_w) * PANGO_SCALE));
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_MIDDLE);
    pango_layout_set_single_paragraph_mode(l, TRUE);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    fm_set_c(cr, c);
    cairo_move_to(cr, x, cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void fm_txt_r(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                     double px, double rx, double cy, Color c) {
    PangoLayout *l = fm_make_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    fm_set_c(cr, c);
    cairo_move_to(cr, rx - ((double)ink.x + ink.width) / PANGO_SCALE,
                  cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void fm_txt_c(cairo_t *cr, const char *s, const char *fam, PangoWeight wt,
                     double px, double cx, double cy, Color c) {
    PangoLayout *l = fm_make_lay(cr, s, fam, wt, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    fm_set_c(cr, c);
    cairo_move_to(cr, cx - ((double)ink.x + ink.width * 0.5) / PANGO_SCALE,
                  cy - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void fm_txt_wrap_c(cairo_t *cr, const char *s, const char *fam, double px,
                          double cx, double top_y, double max_w, Color c) {
    PangoLayout *l = fm_make_lay(cr, s, fam, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, px);
    pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
    pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_alignment(l, PANGO_ALIGN_CENTER);
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    pango_layout_set_height(l, -2);
    fm_set_c(cr, c);
    cairo_move_to(cr, cx - max_w * 0.5, top_y);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static inline void fm_push_hit(FmState *st, double x, double y, double w, double h,
                               FmHitKind kind, int arg) {
    /* Reserve tail slots so dense entry grids can never crowd out context menus or modals. */
    int limit = (kind == HIT_ENTRY) ? (FM_MAX_HITS - FM_RESERVED_OVERLAY_HITS) : FM_MAX_HITS;
    if (st->nhits >= limit) return;
    st->hits[st->nhits++] = (FmHitBox){ x, y, w, h, kind, arg };
}

static void fm_draw_folder_icon(cairo_t *cr, double cx, double cy, double sz,
                                const char *name, const FmPal *pal) {
    double w = sz * 0.88, h = sz * 0.72;
    double x = cx - w * 0.5, y = cy - h * 0.44;
    double r = sz * 0.08;
    Color back = fm_mix(pal->accent, (Color){ 0, 0, 0, 1 }, 0.28, 1.0);
    Color body = pal->accent;
    Color glyph = fm_mix(pal->bg, (Color){ 0, 0, 0, 1 }, 0.15, 0.88);

    double tab_w = w * 0.40, tab_h = h * 0.22;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_line_to(cr, x + tab_w, y);
    cairo_line_to(cr, x + tab_w + h * 0.12, y + tab_h * 0.62);
    cairo_line_to(cr, x + w - r, y + tab_h * 0.62);
    cairo_arc(cr, x + w - r, y + tab_h * 0.62 + r, r, -M_PI * 0.5, 0);
    cairo_line_to(cr, x + w, y + h * 0.5);
    cairo_line_to(cr, x, y + h * 0.5);
    cairo_close_path(cr);
    fm_set_c(cr, back);
    cairo_fill(cr);

    double fy = y + h * 0.20, fh = h * 0.80;
    fm_rrect(cr, x, fy, w, fh, r);
    fm_set_c(cr, body);
    cairo_fill(cr);

    cairo_set_source_rgba(cr, 1, 1, 1, 0.16);
    cairo_set_line_width(cr, fmax(0.8, sz * 0.015));
    cairo_move_to(cr, x + r, fy + 0.8);
    cairo_line_to(cr, x + w - r, fy + 0.8);
    cairo_stroke(cr);

    cairo_set_source_rgba(cr, 0, 0, 0, 0.22);
    cairo_move_to(cr, x + r, fy + fh - 0.6);
    cairo_line_to(cr, x + w - r, fy + fh - 0.6);
    cairo_stroke(cr);

    const char *ico = NULL;
    if (!strcasecmp(name, "Desktop")) ico = "\U000f0379";
    else if (!strcasecmp(name, "Documents")) ico = "\uf15b";
    else if (!strcasecmp(name, "Downloads")) ico = "\uf019";
    else if (!strcasecmp(name, "Pictures") || !strcasecmp(name, "wallpapers") || !strcasecmp(name, "Walls")) ico = "\uf03e";
    else if (!strcasecmp(name, "Projects")) ico = "\uf0ad";
    else if (!strcasecmp(name, "Videos")) ico = "\uf03d";
    else if (!strcasecmp(name, "Music")) ico = "\uf001";
    else if (!strcasecmp(name, "Trash")) ico = "\uf1f8";
    if (ico && sz >= 28.0) {
        fm_txt_c(cr, ico, g_cfg.font_mono, PANGO_WEIGHT_BOLD, sz * 0.29, cx, fy + fh * 0.52, glyph);
    }
}

static void fm_draw_file_icon(cairo_t *cr, double cx, double cy, double sz,
                              const FmEntry *e, const FmPal *pal) {
    double w = sz * 0.68, h = sz * 0.84;
    double x = cx - w * 0.5, y = cy - h * 0.48;
    double r = sz * 0.08, fold = sz * 0.18;

    bool arch = fs_is_archive(e->name);
    bool img = fs_is_image(e->name);
    bool vid = fs_is_video(e->name);
    bool scr = fs_is_script(e->name, e->is_exec);
    Color base = e->is_desktop ? fm_mix(pal->accent, pal->bg, 0.45, 1.0)
               : arch ? pal->green
               : scr ? fm_hex("#35373B", 1.0)
               : (img || vid) ? fm_mix(pal->accent, fm_hex("#26282C", 1.0), 0.35, 1.0)
               : fm_hex("#26282C", 1.0);
    Color flap = fm_mix(base, (Color){ 1, 1, 1, 1 }, 0.20, 1.0);

    cairo_new_sub_path(cr);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_line_to(cr, x + w - fold, y);
    cairo_line_to(cr, x + w, y + fold);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_close_path(cr);
    fm_set_c(cr, base);
    cairo_fill(cr);

    cairo_move_to(cr, x + w - fold, y);
    cairo_line_to(cr, x + w - fold, y + fold - r * 0.3);
    cairo_arc_negative(cr, x + w - fold + r * 0.3, y + fold - r * 0.3, r * 0.3, M_PI, M_PI * 0.5);
    cairo_line_to(cr, x + w, y + fold);
    cairo_close_path(cr);
    fm_set_c(cr, flap);
    cairo_fill(cr);

    if (arch) {
        double zx = cx - sz * 0.06;
        fm_set_c(cr, fm_hex("#1E2120", 0.65));
        cairo_rectangle(cr, zx, y, sz * 0.12, h * 0.52);
        cairo_fill(cr);
        fm_set_c(cr, fm_hex("#E8EBE9", 0.90));
        for (int i = 0; i < 4; i++) {
            double ty = y + sz * 0.05 + i * sz * 0.09;
            cairo_rectangle(cr, zx + (i % 2 ? sz * 0.055 : sz * 0.015), ty, sz * 0.05, sz * 0.05);
            cairo_fill(cr);
        }
        fm_rrect(cr, cx - sz * 0.065, y + h * 0.45, sz * 0.13, sz * 0.22, sz * 0.04);
        fm_set_c(cr, fm_hex("#E8EBE9", 0.95));
        cairo_fill(cr);
        fm_rrect(cr, cx - sz * 0.032, y + h * 0.56, sz * 0.064, sz * 0.075, sz * 0.02);
        fm_set_c(cr, base);
        cairo_fill(cr);
    } else if (e->is_desktop && sz >= 24.0) {
        fm_txt_c(cr, "\uf013", g_cfg.font_mono, PANGO_WEIGHT_BOLD, sz * 0.32, cx, cy + h * 0.06, pal->fg);
    } else if (img && sz >= 28.0) {
        fm_txt_c(cr, "\uf03e", g_cfg.font_mono, PANGO_WEIGHT_NORMAL, sz * 0.30, cx, cy + h * 0.06, fm_with_a(pal->fg, 0.85));
    } else if (vid && sz >= 28.0) {
        fm_txt_c(cr, "\uf03d", g_cfg.font_mono, PANGO_WEIGHT_NORMAL, sz * 0.28, cx, cy + h * 0.06, fm_with_a(pal->fg, 0.88));
    } else if (scr && sz >= 28.0) {
        fm_txt_c(cr, "#!", g_cfg.font_mono, PANGO_WEIGHT_BOLD, sz * 0.30, cx, cy + h * 0.06, pal->fg);
    } else if (sz >= 28.0) {
        fm_set_c(cr, fm_with_a(pal->fg, 0.35));
        double lx = x + w * 0.18, lw = w * 0.64;
        for (int i = 0; i < 3; i++) {
            double ly = y + h * (0.40 + i * 0.16);
            cairo_rectangle(cr, lx, ly, i == 2 ? lw * 0.65 : lw, fmax(1.4, sz * 0.045));
            cairo_fill(cr);
        }
    }
}

static void fm_draw_thumb(cairo_t *cr, const FmEntry *e, double bx, double by,
                          double bw, double bh, bool selected, const FmPal *pal) {
    cairo_surface_t *sf = cairo_image_surface_create_for_data(
        e->thumb_px, CAIRO_FORMAT_ARGB32, e->thumb_w, e->thumb_h, e->thumb_stride);
    if (!sf || cairo_surface_status(sf) != CAIRO_STATUS_SUCCESS) {
        if (sf) cairo_surface_destroy(sf);
        return;
    }
    double tw = e->thumb_w, th = e->thumb_h;
    double sc = fmin(bw / tw, bh / th);
    if (sc > 1.0) sc = 1.0;
    double dw = tw * sc, dh = th * sc;
    double tx = bx + (bw - dw) * 0.5, ty = by + (bh - dh) * 0.5;
    cairo_save(cr);
    fm_rrect(cr, tx, ty, dw, dh, 5.0);
    cairo_clip(cr);
    cairo_translate(cr, tx, ty);
    cairo_scale(cr, sc, sc);
    cairo_set_source_surface(cr, sf, 0, 0);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_surface_destroy(sf);

    (void)selected;
    if (fs_is_video(e->name) && dw >= 38.0 && dh >= 28.0) {
        double bs = fmin(20.0, fmax(14.0, dh * 0.26));
        double rad = bs * (6.0 / 25.0); /* match fioren-bar radius/height ratio */
        double bx0 = tx + dw - bs - 5.0;
        double by0 = ty + dh - bs - 5.0;
        double bcx = bx0 + bs * 0.5;
        double bcy = by0 + bs * 0.5;
        fm_rrect(cr, bx0, by0, bs, bs, rad);
        cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, 0.78);
        cairo_fill_preserve(cr);
        cairo_set_source_rgba(cr, pal->fg.r, pal->fg.g, pal->fg.b, 0.42);
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
        double tr = bs * 0.21;
        cairo_move_to(cr, bcx - tr * 0.65 + 0.5, bcy - tr * 0.85);
        cairo_line_to(cr, bcx + tr * 0.95 + 0.5, bcy);
        cairo_line_to(cr, bcx - tr * 0.65 + 0.5, bcy + tr * 0.85);
        cairo_close_path(cr);
        fm_set_c(cr, fm_with_a(pal->fg, 0.95));
        cairo_fill(cr);
    }
    fm_rrect(cr, tx, ty, dw, dh, 5.0);
    fm_set_c(cr, fm_with_a(pal->fg, 0.16));
    cairo_set_line_width(cr, 0.9);
    cairo_stroke(cr);
}

static void fm_draw_input_box(cairo_t *cr, double x, double y, double w, double h,
                              const char *text, const char *placeholder, bool focused,
                              bool blink_on, const FmPal *pal, const char *fam, double px) {
    fm_rrect(cr, x, y, w, h, 6.0);
    fm_set_c(cr, pal->input);
    cairo_fill_preserve(cr);
    fm_set_c(cr, focused ? fm_with_a(pal->accent, 0.72) : fm_with_a(pal->fg, 0.10));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    cairo_save(cr);
    cairo_rectangle(cr, x + 8.0, y, w - 16.0, h);
    cairo_clip(cr);
    const char *show = (text && text[0]) ? text : placeholder;
    Color col = (text && text[0]) ? pal->fg : fm_with_a(pal->muted, 0.78);
    PangoLayout *l = fm_make_lay(cr, show, fam, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, px);
    PangoRectangle ink;
    int lw = 0, lh = 0;
    pango_layout_get_pixel_size(l, &lw, &lh);
    pango_layout_get_extents(l, &ink, NULL);
    double ty = y + h * 0.5 - ((double)ink.y + ink.height * 0.5) / PANGO_SCALE;
    double tx = x + 11.0;
    double avail = w - 24.0;
    if (focused && text && text[0] && lw > avail) tx = x + 11.0 - (lw - avail);
    fm_set_c(cr, col);
    cairo_move_to(cr, tx, ty);
    pango_cairo_show_layout(cr, l);

    if (focused && blink_on) {
        double cx = tx + ((text && text[0]) ? lw : 0) + 1.5;
        fm_set_c(cr, pal->fg);
        cairo_rectangle(cr, cx, y + 6.0, 1.4, h - 12.0);
        cairo_fill(cr);
    }
    g_object_unref(l);
    cairo_restore(cr);
}

static void fm_draw_sidebar(cairo_t *cr, FmState *st, double wx, double body_y,
                            double sb_w, double body_h, const FmPal *pal) {
    const char *sans = g_cfg.font_sans;
    const char *mono = g_cfg.font_mono;

    fm_set_c(cr, pal->chrome);
    cairo_rectangle(cr, wx, body_y, sb_w, body_h);
    cairo_fill(cr);
    fm_set_c(cr, pal->border);
    cairo_rectangle(cr, wx + sb_w - 1.0, body_y, 1.0, body_h);
    cairo_fill(cr);

    double sy = body_y + 16.0;
    fm_txt_l(cr, "Lists", sans, PANGO_WEIGHT_NORMAL, 11.5, wx + 12.0, sy, fm_with_a(pal->fg, 0.78));
    sy += 24.0;
    fm_txt_l(cr, "Places", sans, PANGO_WEIGHT_MEDIUM, 11.2, wx + 12.0, sy, fm_with_a(pal->fg, 0.72));
    sy += 12.0;

    char desk_path[600];
    snprintf(desk_path, sizeof(desk_path), "%s/Desktop", st->home);
    const char *p_icos[5] = { "\uf015", "\U000f0379", "\uf109", "\uf00b", "\uf1f8" };
    const char *p_lbls[5] = { fs_basename_ptr(st->home), "Desktop", "Computer", "Applications", "Trash" };

    for (int i = 0; i < 5; i++) {
        double ry = sy + i * 32.0;
        bool act = false;
        if (i == PLACE_HOME && !st->in_apps && !st->in_trash && !strcmp(st->cwd, st->home)) act = true;
        else if (i == PLACE_DESKTOP && !st->in_apps && !st->in_trash && !strcmp(st->cwd, desk_path)) act = true;
        else if (i == PLACE_COMPUTER && !st->in_apps && !st->in_trash && !strcmp(st->cwd, "/")) act = true;
        else if (i == PLACE_APPS && st->in_apps) act = true;
        else if (i == PLACE_TRASH && st->in_trash) act = true;
        bool hov = (st->hov_kind == HIT_SB_PLACE && st->hov_arg == i);
        bool dnd_t = (st->dnd_active && st->dnd_hov_place == i);

        if (act || hov) {
            fm_rrect(cr, wx + 8.0, ry, sb_w - 18.0, 29.0, 7.0);
            fm_set_c(cr, fm_with_a(pal->accent, act ? 0.22 : 0.12));
            cairo_fill(cr);
        }
        if (dnd_t) {
            fm_rrect(cr, wx + 8.5, ry + 0.5, sb_w - 19.0, 28.0, 7.0);
            fm_set_c(cr, fm_with_a(pal->accent, 0.90));
            cairo_set_line_width(cr, 1.4);
            cairo_stroke(cr);
        }
        fm_txt_c(cr, p_icos[i], mono, PANGO_WEIGHT_NORMAL, 12.0, wx + 25.0, ry + 14.5,
                 act ? pal->accent : fm_with_a(pal->fg, 0.76));
        fm_txt_l_ellip(cr, p_lbls[i], sans, act ? PANGO_WEIGHT_MEDIUM : PANGO_WEIGHT_NORMAL,
                       12.2, wx + 42.0, ry + 14.5, sb_w - 58.0, pal->fg);
        fm_push_hit(st, wx + 8.0, ry, sb_w - 18.0, 29.0, HIT_SB_PLACE, i);
    }

    sy += 5 * 32.0 + 14.0;
    if (st->ndevs > 0 && sy + 30.0 < body_y + body_h) {
        fm_txt_l(cr, "Devices", sans, PANGO_WEIGHT_MEDIUM, 11.2, wx + 12.0, sy, fm_with_a(pal->fg, 0.72));
        sy += 14.0;
        for (int i = 0; i < st->ndevs && sy + 28.0 < body_y + body_h; i++) {
            double ry = sy;
            bool act = !st->in_apps && !st->in_trash && !strcmp(st->cwd, st->devs[i].mount);
            bool hov = (st->hov_kind == HIT_SB_DEVICE && st->hov_arg == i);
            bool dnd_t = (st->dnd_active && st->dnd_hov_dev == i);
            if (act || hov) {
                fm_rrect(cr, wx + 8.0, ry, sb_w - 18.0, 27.0, 7.0);
                fm_set_c(cr, fm_with_a(pal->accent, act ? 0.22 : 0.12));
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, wx + 8.5, ry + 0.5, sb_w - 19.0, 26.0, 7.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.90));
                cairo_set_line_width(cr, 1.4);
                cairo_stroke(cr);
            }
            fm_txt_c(cr, "\uf0a0", mono, PANGO_WEIGHT_NORMAL, 11.5, wx + 25.0, ry + 13.5,
                     act ? pal->accent : fm_with_a(pal->fg, 0.72));
            fm_txt_l_ellip(cr, st->devs[i].label, sans, PANGO_WEIGHT_NORMAL, 11.8,
                           wx + 42.0, ry + 13.5, sb_w - 58.0, fm_with_a(pal->fg, 0.88));
            fm_push_hit(st, wx + 8.0, ry, sb_w - 18.0, 27.0, HIT_SB_DEVICE, i);
            sy += 28.0;
        }
        sy += 12.0;
    }

    if (g_cfg.nbookmarks > 0 && sy + 30.0 < body_y + body_h) {
        fm_txt_l(cr, "Bookmarks", sans, PANGO_WEIGHT_MEDIUM, 11.2, wx + 12.0, sy, fm_with_a(pal->fg, 0.72));
        sy += 14.0;
        for (int i = 0; i < g_cfg.nbookmarks && sy + 26.0 < body_y + body_h; i++) {
            double ry = sy;
            /* Exact path match avoids substring double-highlighting */
            bool act = !st->in_apps && !st->in_trash && !strcmp(st->cwd, g_cfg.bookmarks[i].path);
            bool hov = (st->hov_kind == HIT_SB_BOOKMARK && st->hov_arg == i);
            bool dnd_t = (st->dnd_active && st->dnd_hov_bm == i);
            if (act || hov) {
                fm_rrect(cr, wx + 8.0, ry, sb_w - 18.0, 26.0, 7.0);
                fm_set_c(cr, fm_with_a(pal->accent, act ? 0.22 : 0.12));
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, wx + 8.5, ry + 0.5, sb_w - 19.0, 25.0, 7.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.90));
                cairo_set_line_width(cr, 1.4);
                cairo_stroke(cr);
            }
            fm_txt_c(cr, "\uf07b", mono, PANGO_WEIGHT_NORMAL, 11.0, wx + 25.0, ry + 13.0, pal->accent);
            fm_txt_l_ellip(cr, g_cfg.bookmarks[i].label, sans, PANGO_WEIGHT_NORMAL, 11.8,
                           wx + 42.0, ry + 13.0, sb_w - 58.0, pal->fg);
            fm_push_hit(st, wx + 8.0, ry, sb_w - 18.0, 26.0, HIT_SB_BOOKMARK, i);
            sy += 28.0;
        }
    }
}

static void fm_draw_context_menu(cairo_t *cr, FmState *st, const FmPal *pal) {
    if (!st->ctx_open || st->nctx <= 0) return;
    const char *sans = g_cfg.font_sans;
    const char *mono = g_cfg.font_mono;
    double mw = 230.0;
    double mh = 12.0;
    for (int i = 0; i < st->nctx; i++) {
        if (st->ctx_items[i].sep_before) mh += 7.0;
        mh += 25.0;
    }
    double mx = st->ctx_x, my = st->ctx_y;
    if (mx + mw > st->win_w - 8.0) mx = st->win_w - mw - 8.0;
    if (my + mh > st->win_h - 8.0) my = st->win_h - mh - 8.0;
    if (mx < 8.0) mx = 8.0;
    if (my < 8.0) my = 8.0;

    fm_rrect(cr, mx + 2, my + 4, mw, mh, 8.0);
    cairo_set_source_rgba(cr, 0, 0, 0, 0.52);
    cairo_fill(cr);

    fm_rrect(cr, mx, my, mw, mh, 8.0);
    fm_set_c(cr, fm_mix(pal->bg, pal->fg, 0.03, 1.0));
    cairo_fill_preserve(cr);
    fm_set_c(cr, fm_with_a(pal->fg, 0.16));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    double ry = my + 6.0;
    for (int i = 0; i < st->nctx; i++) {
        if (st->ctx_items[i].sep_before) {
            fm_set_c(cr, fm_with_a(pal->fg, 0.09));
            cairo_rectangle(cr, mx + 10.0, ry + 3.0, mw - 20.0, 1.0);
            cairo_fill(cr);
            ry += 7.0;
        }
        bool hov = (st->ctx_hov == i);
        if (hov) {
            fm_rrect(cr, mx + 5.0, ry, mw - 10.0, 23.0, 5.0);
            fm_set_c(cr, fm_with_a(pal->accent, 0.24));
            cairo_fill(cr);
        }
        fm_txt_c(cr, st->ctx_items[i].icon, mono, PANGO_WEIGHT_NORMAL, 10.5,
                 mx + 20.0, ry + 11.5, fm_with_a(pal->fg, 0.84));
        fm_txt_l(cr, st->ctx_items[i].label, sans, PANGO_WEIGHT_NORMAL, 11.3,
                 mx + 34.0, ry + 11.5, pal->fg);
        if (st->ctx_items[i].key && st->ctx_items[i].key[0]) {
            fm_txt_r(cr, st->ctx_items[i].key, mono, PANGO_WEIGHT_NORMAL, 9.2,
                     mx + mw - 12.0, ry + 11.5, fm_with_a(pal->muted, 0.86));
        }
        fm_push_hit(st, mx + 5.0, ry, mw - 10.0, 23.0, HIT_CTX_ITEM, i);
        ry += 25.0;
    }
}

static inline double fm_sidebar_w(int win_w) {
    return win_w >= 820 ? (double)g_cfg.sidebar_w : fmax(150.0, (double)win_w * 0.22);
}

static inline void fm_grid_metrics(const FmState *st, double *out_vw, int *out_cols,
                                   double *out_row_h, double *out_top_pad) {
    double sb_w = fm_sidebar_w(st->win_w);
    double vw = fmax(1.0, (double)st->win_w - sb_w);
    if (out_vw) *out_vw = vw;
    if (st->view_mode == VIEW_ICON) {
        double cw = fmax(96.0, (double)g_cfg.icon_size + 42.0);
        double ch = fmax(106.0, (double)g_cfg.icon_size + 50.0);
        double gx = 12.0, gy = 10.0;
        int cols = (int)((vw - 36.0) / (cw + gx));
        if (cols < 1) cols = 1;
        if (out_cols) *out_cols = cols;
        if (out_row_h) *out_row_h = ch + gy;
        if (out_top_pad) *out_top_pad = 20.0;
    } else if (st->view_mode == VIEW_THUMB) {
        double ts = (double)g_cfg.thumb_size;
        double cw = ts + 14.0, ch = ts * 0.72 + 44.0;
        double gx = 12.0, gy = 10.0;
        int cols = (int)((vw - 32.0) / (cw + gx));
        if (cols < 1) cols = 1;
        if (out_cols) *out_cols = cols;
        if (out_row_h) *out_row_h = ch + gy;
        if (out_top_pad) *out_top_pad = 16.0;
    } else if (st->view_mode == VIEW_COMPACT) {
        double col_w = 216.0, rh = 28.0;
        int cols = (int)fmax(1.0, (vw - 24.0) / (col_w + 8.0));
        if (out_cols) *out_cols = cols;
        if (out_row_h) *out_row_h = rh;
        if (out_top_pad) *out_top_pad = 10.0;
    } else {
        if (out_cols) *out_cols = 1;
        if (out_row_h) *out_row_h = 29.0;
        if (out_top_pad) *out_top_pad = 30.0;
    }
}

static inline void fm_ensure_visible(FmState *st, int idx) {
    if (idx < 0 || idx >= st->nentries) return;
    int cols = 1;
    double row_h = 29.0, top_pad = 0.0;
    fm_grid_metrics(st, NULL, &cols, &row_h, &top_pad);
    int row = idx / cols;
    double item_top = top_pad + row * row_h;
    double item_bot = item_top + row_h;
    double hdr = (st->view_mode == VIEW_DETAIL) ? 28.0 : 0.0;
    double vis_top = st->scroll_y + hdr;
    double vis_bot = st->scroll_y + st->view_h;
    if (item_top < vis_top) st->scroll_y = fmax(0.0, item_top - hdr);
    else if (item_bot > vis_bot) st->scroll_y = fmax(0.0, item_bot - st->view_h);
    double max_sc = fmax(0.0, st->content_h - st->view_h);
    if (st->scroll_y > max_sc) st->scroll_y = max_sc;
}

static void fm_draw_modal(cairo_t *cr, FmState *st, const FmPal *pal) {
    if (st->modal == MODAL_NONE) return;
    const char *sans = g_cfg.font_sans;
    const char *mono = g_cfg.font_mono;

    cairo_set_source_rgba(cr, 0, 0, 0, 0.56);
    cairo_rectangle(cr, 0, 0, st->win_w, st->win_h);
    cairo_fill(cr);
    fm_push_hit(st, 0, 0, st->win_w, st->win_h, HIT_MODAL_BG, 0);

    double mw = 420.0, mh = 172.0;
    if (st->modal == MODAL_COMPRESS_IMG) { mw = 426.0; mh = 258.0; }
    else if (st->modal == MODAL_CONFIRM_DEL) { mw = 400.0; mh = 152.0; }
    else if (st->modal == MODAL_PROPS) { mw = 460.0; mh = 254.0; }
    double mx = (st->win_w - mw) * 0.5;
    double my = (st->win_h - mh) * 0.5;

    /* Outline-only OLED card matching power/control aesthetic */
    fm_rrect(cr, mx, my, mw, mh, 10.0);
    fm_set_c(cr, fm_mix(pal->bg, (Color){ 0, 0, 0, 1 }, 0.15, 1.0));
    cairo_fill_preserve(cr);
    fm_set_c(cr, fm_with_a(pal->fg, 0.22));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    PangoLayout *tl = fm_make_lay(cr, st->modal_title, "Noto Serif",
                                  PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 16.5);
    fm_set_c(cr, pal->fg);
    cairo_move_to(cr, mx + 22.0, my + 16.0);
    pango_cairo_show_layout(cr, tl);
    g_object_unref(tl);

    if (st->modal == MODAL_PROMPT_MKDIR || st->modal == MODAL_PROMPT_NEWFILE ||
        st->modal == MODAL_PROMPT_RENAME || st->modal == MODAL_PROMPT_ZIP ||
        st->modal == MODAL_PROMPT_TAR) {
        if (st->modal_msg[0])
            fm_txt_l(cr, st->modal_msg, sans, PANGO_WEIGHT_NORMAL, 10.8,
                     mx + 22.0, my + 56.0, fm_with_a(pal->muted, 0.92));
        double iy = my + 72.0;
        fm_draw_input_box(cr, mx + 22.0, iy, mw - 44.0, 34.0,
                          st->modal_input, "Name...", true, st->blink_on, pal, sans, 12.2);
        fm_push_hit(st, mx + 22.0, iy, mw - 44.0, 34.0, HIT_MODAL_INPUT, 0);

        double by = my + mh - 48.0;
        double bx_ok = mx + mw - 22.0 - 94.0;
        double bx_ca = bx_ok - 10.0 - 84.0;

        /* Cancel */
        bool ca_act = (st->modal_btn_focus == 1) || (st->hov_kind == HIT_MODAL_CANCEL);
        fm_rrect(cr, bx_ca, by, 84.0, 30.0, 6.0);
        if (ca_act) { fm_set_c(cr, fm_with_a(pal->accent, 0.22)); cairo_fill(cr); }
        else { fm_set_c(cr, fm_with_a(pal->fg, 0.14)); cairo_set_line_width(cr, 1.0); cairo_stroke(cr); }
        fm_txt_c(cr, "Cancel", sans, PANGO_WEIGHT_MEDIUM, 11.4, bx_ca + 42.0, by + 15.0, pal->fg);
        fm_push_hit(st, bx_ca, by, 84.0, 30.0, HIT_MODAL_CANCEL, 0);

        /* OK (solid accent fill) */
        fm_rrect(cr, bx_ok, by, 94.0, 30.0, 6.0);
        fm_set_c(cr, st->modal_btn_focus == 0 ? pal->accent : fm_with_a(pal->accent, 0.72));
        cairo_fill(cr);
        fm_txt_c(cr, "Confirm", sans, PANGO_WEIGHT_SEMIBOLD, 11.4, bx_ok + 47.0, by + 15.0, pal->bg);
        fm_push_hit(st, bx_ok, by, 94.0, 30.0, HIT_MODAL_OK, 0);
    } else if (st->modal == MODAL_CONFIRM_DEL) {
        fm_txt_l_ellip(cr, st->modal_msg, sans, PANGO_WEIGHT_NORMAL, 11.8,
                       mx + 22.0, my + 68.0, mw - 44.0, fm_with_a(pal->fg, 0.88));
        double by = my + mh - 50.0;
        double bw = 110.0;
        double bx_ok = mx + mw - 22.0 - bw;
        double bx_ca = bx_ok - 12.0 - 94.0;
        bool ca_act = (st->modal_btn_focus == 1);
        bool ok_act = (st->modal_btn_focus == 0);

        fm_rrect(cr, bx_ca, by, 94.0, 32.0, 6.0);
        if (ca_act) { fm_set_c(cr, pal->accent); cairo_fill(cr); }
        fm_txt_c(cr, "Cancel", sans, PANGO_WEIGHT_MEDIUM, 11.6, bx_ca + 47.0, by + 16.0,
                 ca_act ? pal->bg : pal->fg);
        fm_push_hit(st, bx_ca, by, 94.0, 32.0, HIT_MODAL_CANCEL, 0);

        fm_rrect(cr, bx_ok, by, bw, 32.0, 6.0);
        if (ok_act) { fm_set_c(cr, pal->accent); cairo_fill(cr); }
        fm_txt_c(cr, st->modal_del_perm ? "Delete" : "Trash", sans, PANGO_WEIGHT_SEMIBOLD, 11.6,
                 bx_ok + bw * 0.5, by + 16.0, ok_act ? pal->bg : pal->fg);
        fm_push_hit(st, bx_ok, by, bw, 32.0, HIT_MODAL_OK, 0);
    } else if (st->modal == MODAL_COMPRESS_IMG) {
        double y = my + 56.0;
        fm_txt_l(cr, "Format", sans, PANGO_WEIGHT_MEDIUM, 11.2, mx + 22.0, y + 13.0, fm_with_a(pal->fg, 0.78));
        const char *fmts[2] = { FIOREN_HAVE_JPEG ? "JPEG" : "JPEG (n/a)", "PNG (lossless)" };
        double fx = mx + 116.0;
        for (int i = 0; i < 2; i++) {
            double pw = i == 0 ? 96.0 : 120.0;
            bool act = (st->modal_img_fmt == i);
            fm_rrect(cr, fx, y, pw, 26.0, 6.0);
            if (act) { fm_set_c(cr, pal->accent); cairo_fill(cr); }
            else { fm_set_c(cr, fm_with_a(pal->fg, 0.14)); cairo_set_line_width(cr, 1.0); cairo_stroke(cr); }
            fm_txt_c(cr, fmts[i], sans, act ? PANGO_WEIGHT_SEMIBOLD : PANGO_WEIGHT_NORMAL,
                     11.0, fx + pw * 0.5, y + 13.0, act ? pal->bg : pal->fg);
            fm_push_hit(st, fx, y, pw, 26.0, HIT_MODAL_FMT, i);
            fx += pw + 8.0;
        }

        y += 42.0;
        fm_txt_l(cr, "Quality", sans, PANGO_WEIGHT_MEDIUM, 11.2, mx + 22.0, y + 13.0,
                 fm_with_a(pal->fg, st->modal_img_fmt == 0 ? 0.78 : 0.36));
        int quals[4] = { 60, 75, 85, 95 };
        double qx = mx + 116.0;
        for (int i = 0; i < 4; i++) {
            char lbl[16];
            snprintf(lbl, sizeof(lbl), "%d%%", quals[i]);
            bool act = (st->modal_img_qual == quals[i]) && (st->modal_img_fmt == 0);
            fm_rrect(cr, qx, y, 66.0, 26.0, 6.0);
            if (act) { fm_set_c(cr, pal->accent); cairo_fill(cr); }
            else { fm_set_c(cr, fm_with_a(pal->fg, st->modal_img_fmt == 0 ? 0.14 : 0.06)); cairo_set_line_width(cr, 1.0); cairo_stroke(cr); }
            fm_txt_c(cr, lbl, mono, PANGO_WEIGHT_NORMAL, 10.6, qx + 33.0, y + 13.0,
                     act ? pal->bg : fm_with_a(pal->fg, st->modal_img_fmt == 0 ? 0.90 : 0.35));
            fm_push_hit(st, qx, y, 66.0, 26.0, HIT_MODAL_QUAL, quals[i]);
            qx += 74.0;
        }

        y += 42.0;
        fm_txt_l(cr, "Max side", sans, PANGO_WEIGHT_MEDIUM, 11.2, mx + 22.0, y + 13.0, fm_with_a(pal->fg, 0.78));
        int maxs[4] = { 0, 1920, 1280, 800 };
        const char *mlbls[4] = { "Orig", "1920", "1280", "800" };
        double sx = mx + 116.0;
        for (int i = 0; i < 4; i++) {
            bool act = (st->modal_img_max == maxs[i]);
            fm_rrect(cr, sx, y, 66.0, 26.0, 6.0);
            if (act) { fm_set_c(cr, pal->accent); cairo_fill(cr); }
            else { fm_set_c(cr, fm_with_a(pal->fg, 0.14)); cairo_set_line_width(cr, 1.0); cairo_stroke(cr); }
            fm_txt_c(cr, mlbls[i], mono, PANGO_WEIGHT_NORMAL, 10.4, sx + 33.0, y + 13.0,
                     act ? pal->bg : pal->fg);
            fm_push_hit(st, sx, y, 66.0, 26.0, HIT_MODAL_SIZE, maxs[i]);
            sx += 74.0;
        }

        y += 40.0;
        fm_txt_l_ellip(cr, st->modal_msg, mono, PANGO_WEIGHT_NORMAL, 10.0,
                       mx + 22.0, y + 10.0, mw - 44.0, fm_with_a(pal->muted, 0.90));

        double by = my + mh - 48.0;
        double bx_ok = mx + mw - 22.0 - 110.0;
        double bx_ca = bx_ok - 10.0 - 84.0;
        fm_rrect(cr, bx_ca, by, 84.0, 30.0, 6.0);
        fm_set_c(cr, fm_with_a(pal->fg, 0.14));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        fm_txt_c(cr, "Cancel", sans, PANGO_WEIGHT_MEDIUM, 11.4, bx_ca + 42.0, by + 15.0, pal->fg);
        fm_push_hit(st, bx_ca, by, 84.0, 30.0, HIT_MODAL_CANCEL, 0);

        fm_rrect(cr, bx_ok, by, 110.0, 30.0, 6.0);
        fm_set_c(cr, pal->accent);
        cairo_fill(cr);
        fm_txt_c(cr, "Compress", sans, PANGO_WEIGHT_SEMIBOLD, 11.4, bx_ok + 55.0, by + 15.0, pal->bg);
        fm_push_hit(st, bx_ok, by, 110.0, 30.0, HIT_MODAL_OK, 0);
    } else if (st->modal == MODAL_PROPS) {
        const FmEntry *e = (st->modal_props_idx >= 0 && st->modal_props_idx < st->nentries)
                           ? &st->entries[st->modal_props_idx] : NULL;
        const char *name = e ? e->name : fs_basename_ptr(st->cwd);
        const char *full = e ? e->full : st->cwd;
        char szb[32] = "-", mdb[48] = "-", own[64] = "-", mtb[48] = "-";
        if (e) {
            if (e->is_dir) snprintf(szb, sizeof(szb), "Directory");
            else fs_fmt_size(e->size, szb, sizeof(szb));
            fs_fmt_mode(e->mode, mdb, sizeof(mdb));
            fs_owner_str(e->uid, e->gid, own, sizeof(own));
            struct tm tm_buf;
            struct tm *tm = localtime_r(&e->mtime, &tm_buf);
            if (tm) strftime(mtb, sizeof(mtb), "%Y-%m-%d %H:%M:%S", tm);
        }
        const char *keys[6] = { "Name", "Type", "Size", "Access", "Owner", "Modified" };
        char vals[6][128];
        snprintf(vals[0], sizeof(vals[0]), "%s", name);
        snprintf(vals[1], sizeof(vals[1]), "%s%s%s",
                 e ? fs_file_type(e) : "Folder",
                 st->modal_props_dims[0] ? " · " : "",
                 st->modal_props_dims);
        snprintf(vals[2], sizeof(vals[2]), "%s", szb);
        snprintf(vals[3], sizeof(vals[3]), "%s", mdb);
        snprintf(vals[4], sizeof(vals[4]), "%s", own);
        snprintf(vals[5], sizeof(vals[5]), "%s", mtb);

        double ry = my + 58.0;
        for (int i = 0; i < 6; i++) {
            fm_txt_l(cr, keys[i], sans, PANGO_WEIGHT_MEDIUM, 10.8, mx + 22.0, ry, fm_with_a(pal->muted, 0.90));
            fm_txt_l_ellip(cr, vals[i], i == 3 ? mono : sans, PANGO_WEIGHT_NORMAL,
                           i == 3 ? 10.4 : 11.2, mx + 102.0, ry, mw - 124.0, pal->fg);
            ry += 22.0;
        }
        fm_txt_l(cr, "Path", sans, PANGO_WEIGHT_MEDIUM, 10.8, mx + 22.0, ry, fm_with_a(pal->muted, 0.90));
        fm_txt_l_ellip(cr, full, mono, PANGO_WEIGHT_NORMAL, 9.8, mx + 102.0, ry, mw - 124.0, fm_with_a(pal->fg, 0.85));

        double by = my + mh - 46.0;
        fm_rrect(cr, mx + 22.0, by, 102.0, 28.0, 6.0);
        fm_set_c(cr, fm_with_a(pal->fg, 0.14));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        fm_txt_c(cr, "Copy Path", sans, PANGO_WEIGHT_NORMAL, 11.0, mx + 73.0, by + 14.0, pal->fg);
        fm_push_hit(st, mx + 22.0, by, 102.0, 28.0, HIT_MODAL_COPY_PATH, 0);

        fm_rrect(cr, mx + mw - 106.0, by, 84.0, 28.0, 6.0);
        fm_set_c(cr, pal->accent);
        cairo_fill(cr);
        fm_txt_c(cr, "Close", sans, PANGO_WEIGHT_SEMIBOLD, 11.2, mx + mw - 64.0, by + 14.0, pal->bg);
        fm_push_hit(st, mx + mw - 106.0, by, 84.0, 28.0, HIT_MODAL_CANCEL, 0);
    }
}

static void fm_render(cairo_t *cr, FmState *st, double now_sec) {
    const FmPal *pal = &g_cfg.pal;
    const char *sans = g_cfg.font_sans;
    const char *mono = g_cfg.font_mono;
    double ww = st->win_w, wh = st->win_h;
    st->nhits = 0;

    /* Solid window background */
    fm_set_c(cr, pal->bg);
    cairo_rectangle(cr, 0, 0, ww, wh);
    cairo_fill(cr);

    /* Toolbar (42 px, #0A0A0B) */
    double tb_h = 42.0;
    fm_set_c(cr, pal->chrome);
    cairo_rectangle(cr, 0, 0, ww, tb_h);
    cairo_fill(cr);
    fm_set_c(cr, pal->border);
    cairo_rectangle(cr, 0, tb_h - 1.0, ww, 1.0);
    cairo_fill(cr);

    double bx = 10.0, by_c = tb_h * 0.5;
    const char *nav_icos[5] = { "\U000f0257", "\uf060", "\uf061", "\uf062", "\uf021" };
    FmHitKind nav_kinds[5] = { HIT_NEW_DIR, HIT_BACK, HIT_FWD, HIT_UP, HIT_RELOAD };
    bool nav_en[5] = { !st->in_apps, st->hist_pos > 0, st->hist_pos + 1 < st->hist_len, strcmp(st->cwd, "/") != 0, true };
    for (int i = 0; i < 5; i++) {
        bool hov = (st->hov_kind == nav_kinds[i]);
        if (hov && nav_en[i]) {
            fm_rrect(cr, bx, 7.5, 28.0, 27.0, 6.0);
            fm_set_c(cr, fm_with_a(pal->accent, 0.14));
            cairo_fill(cr);
        }
        fm_txt_c(cr, nav_icos[i], mono, PANGO_WEIGHT_NORMAL, 12.2, bx + 14.0, by_c,
                 nav_en[i] ? pal->fg : fm_with_a(pal->muted, 0.45));
        fm_push_hit(st, bx, 7.5, 28.0, 27.0, nav_kinds[i], 0);
        bx += 30.0;
    }

    /* 4 View mode buttons */
    bx += 6.0;
    const char *v_icos[4] = { "\uf009", "\uf03e", "\uf0c9", "\uf03a" };
    for (int i = 0; i < 4; i++) {
        bool act = ((int)st->view_mode == i);
        bool hov = (st->hov_kind == HIT_VIEW_MODE && st->hov_arg == i);
        if (act || hov) {
            fm_rrect(cr, bx, 7.5, 32.0, 27.0, 6.0);
            fm_set_c(cr, fm_with_a(pal->accent, act ? 0.24 : 0.12));
            cairo_fill(cr);
        }
        fm_txt_c(cr, v_icos[i], mono, PANGO_WEIGHT_NORMAL, 11.8, bx + 16.0, by_c,
                 act ? pal->fg : fm_with_a(pal->fg, 0.72));
        fm_push_hit(st, bx, 7.5, 32.0, 27.0, HIT_VIEW_MODE, i);
        bx += 35.0;
    }

    /* Path bar (#151516, radius 6) */
    double px = bx + 8.0;
    double pw = fmax(120.0, (ww - 84.0) - px);
    const char *disp_path = st->in_apps ? "applications://" : st->in_trash ? "trash://" : st->cwd;
    fm_draw_input_box(cr, px, 7.5, pw, 27.0,
                      st->path_editing ? st->path_buf : disp_path,
                      "/", st->path_editing, st->blink_on, pal, sans, 12.2);
    fm_push_hit(st, px, 7.5, pw, 27.0, HIT_PATH_BAR, 0);

    /* Right toolbar actions: Hidden toggle & Menu */
    if (st->hov_kind == HIT_HIDDEN_BTN || st->show_hidden) {
        fm_rrect(cr, ww - 70.0, 7.5, 28.0, 27.0, 6.0);
        fm_set_c(cr, fm_with_a(pal->accent, st->show_hidden ? 0.22 : 0.12));
        cairo_fill(cr);
    }
    fm_txt_c(cr, st->show_hidden ? "\uf06e" : "\uf070", mono, PANGO_WEIGHT_NORMAL,
             11.8, ww - 56.0, by_c, fm_with_a(pal->fg, st->show_hidden ? 0.96 : 0.78));
    fm_push_hit(st, ww - 70.0, 7.5, 28.0, 27.0, HIT_HIDDEN_BTN, 0);

    if (st->hov_kind == HIT_MENU_BTN) {
        fm_rrect(cr, ww - 38.0, 7.5, 28.0, 27.0, 6.0);
        fm_set_c(cr, fm_with_a(pal->accent, 0.14));
        cairo_fill(cr);
    }
    fm_txt_c(cr, "\uf142", mono, PANGO_WEIGHT_NORMAL, 12.5, ww - 24.0, by_c, fm_with_a(pal->fg, 0.85));
    fm_push_hit(st, ww - 38.0, 7.5, 28.0, 27.0, HIT_MENU_BTN, 0);

    /* Sidebar + body geometry */
    double sb_w = fm_sidebar_w((int)ww);
    double st_h = st->pick_mode ? 46.0 : 26.0;
    double body_y = tb_h;
    double body_h = wh - tb_h - st_h;

    fm_draw_sidebar(cr, st, 0, body_y, sb_w, body_h, pal);

    /* Optional filter bar */
    double vx = sb_w, vw = ww - sb_w;
    double vy = body_y, vh = body_h;
    if (st->filter_open) {
        double fh = 34.0;
        fm_set_c(cr, pal->chrome);
        cairo_rectangle(cr, vx, vy, vw, fh);
        cairo_fill(cr);
        fm_set_c(cr, pal->border);
        cairo_rectangle(cr, vx, vy + fh - 1.0, vw, 1.0);
        cairo_fill(cr);
        fm_txt_l(cr, "\uf002", mono, PANGO_WEIGHT_NORMAL, 11.2, vx + 14.0, vy + fh * 0.5, pal->muted);
        fm_draw_input_box(cr, vx + 34.0, vy + 4.5, vw - 76.0, 25.0,
                          st->filter_buf, "Filter files...", true, st->blink_on, pal, sans, 11.4);
        fm_txt_c(cr, "\uf00d", mono, PANGO_WEIGHT_NORMAL, 11.5, vx + vw - 22.0, vy + fh * 0.5, pal->muted);
        fm_push_hit(st, vx + vw - 36.0, vy + 4.5, 28.0, 25.0, HIT_FILTER_CLEAR, 0);
        vy += fh;
        vh -= fh;
    }

    st->view_top_y = vy;
    st->view_h = vh;

    /* Folder view clipping */
    cairo_save(cr);
    cairo_rectangle(cr, vx, vy, vw, vh);
    cairo_clip(cr);

    if (st->dnd_active && st->dnd_hov_bg) {
        fm_rrect(cr, vx + 3.0, vy + 3.0, vw - 6.0, vh - 6.0, 6.0);
        fm_set_c(cr, fm_with_a(pal->accent, 0.55));
        cairo_set_line_width(cr, 1.5);
        cairo_stroke(cr);
    }

    if (st->nentries == 0) {
        fm_txt_c(cr, st->filter_buf[0] ? "No matching files" : "Empty folder",
                 sans, PANGO_WEIGHT_NORMAL, 12.6, vx + vw * 0.5, vy + vh * 0.48,
                 fm_with_a(pal->muted, 0.72));
        st->content_h = vh;
        st->scroll_y = 0;
    } else if (st->view_mode == VIEW_ICON) {
        double cw = fmax(96.0, (double)g_cfg.icon_size + 42.0);
        double ch = fmax(106.0, (double)g_cfg.icon_size + 50.0);
        double gx = 12.0, gy = 10.0;
        int cols = (int)((vw - 36.0) / (cw + gx));
        if (cols < 1) cols = 1;
        int rows = (st->nentries + cols - 1) / cols;
        st->content_h = 20.0 + rows * (ch + gy) + 16.0;
        double max_sc = fmax(0.0, st->content_h - vh);
        if (st->scroll_y > max_sc) st->scroll_y = max_sc;
        if (st->scroll_y < 0.0) st->scroll_y = 0.0;

        double sx = vx + 22.0, sy0 = vy + 20.0 - st->scroll_y;
        int r0 = (int)fmax(0.0, floor((st->scroll_y - 20.0) / (ch + gy)) - 1);
        int i0 = r0 * cols;
        for (int i = i0; i < st->nentries; i++) {
            int col = i % cols, row = i / cols;
            double ix = sx + col * (cw + gx);
            double iy = sy0 + row * (ch + gy);
            if (iy > vy + vh) break;
            if (iy + ch < vy) continue;
            FmEntry *e = &st->entries[i];
            bool sel = e->selected;
            bool hov = (i == st->hov_idx);
            bool dnd_t = (st->dnd_active && st->dnd_hov_entry == i && e->is_dir);
            if (sel || hov) {
                fm_rrect(cr, ix, iy, cw, ch, 8.0);
                fm_set_c(cr, fm_with_a(pal->accent, sel ? 0.22 : 0.12));
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, ix + 0.5, iy + 0.5, cw - 1.0, ch - 1.0, 8.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.92));
                cairo_set_line_width(cr, 1.6);
                cairo_stroke(cr);
            }
            if (e->is_dir) fm_draw_folder_icon(cr, ix + cw * 0.5, iy + 44.0, g_cfg.icon_size, e->name, pal);
            else if (e->thumb_px && g_cfg.show_thumbnails)
                fm_draw_thumb(cr, e, ix + 10.0, iy + 10.0, cw - 20.0, g_cfg.icon_size - 4.0, sel, pal);
            else fm_draw_file_icon(cr, ix + cw * 0.5, iy + 44.0, g_cfg.icon_size - 2.0, e, pal);
            fm_txt_wrap_c(cr, e->name, sans, 11.4, ix + cw * 0.5, iy + g_cfg.icon_size + 12.0, cw - 8.0,
                          e->is_hidden ? fm_with_a(pal->fg, 0.62) : pal->fg);
            fm_push_hit(st, ix, iy, cw, ch, HIT_ENTRY, i);
        }
    } else if (st->view_mode == VIEW_THUMB) {
        double ts = (double)g_cfg.thumb_size;
        double cw = ts + 14.0, ch = ts * 0.72 + 44.0;
        double gx = 12.0, gy = 10.0;
        int cols = (int)((vw - 32.0) / (cw + gx));
        if (cols < 1) cols = 1;
        int rows = (st->nentries + cols - 1) / cols;
        st->content_h = 16.0 + rows * (ch + gy) + 16.0;
        double max_sc = fmax(0.0, st->content_h - vh);
        if (st->scroll_y > max_sc) st->scroll_y = max_sc;
        if (st->scroll_y < 0.0) st->scroll_y = 0.0;

        double sx = vx + 18.0, sy0 = vy + 16.0 - st->scroll_y;
        double th_box = ts * 0.72;
        int r0 = (int)fmax(0.0, floor((st->scroll_y - 16.0) / (ch + gy)) - 1);
        for (int i = r0 * cols; i < st->nentries; i++) {
            int col = i % cols, row = i / cols;
            double ix = sx + col * (cw + gx);
            double iy = sy0 + row * (ch + gy);
            if (iy > vy + vh) break;
            if (iy + ch < vy) continue;
            FmEntry *e = &st->entries[i];
            bool sel = e->selected;
            bool hov = (i == st->hov_idx);
            bool dnd_t = (st->dnd_active && st->dnd_hov_entry == i && e->is_dir);
            if (sel || hov) {
                fm_rrect(cr, ix, iy, cw, ch, 8.0);
                fm_set_c(cr, fm_with_a(pal->accent, sel ? 0.24 : 0.12));
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, ix + 0.5, iy + 0.5, cw - 1.0, ch - 1.0, 8.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.92));
                cairo_set_line_width(cr, 1.6);
                cairo_stroke(cr);
            }
            if (e->thumb_px)
                fm_draw_thumb(cr, e, ix + 10.0, iy + 10.0, cw - 20.0, th_box, sel, pal);
            else if (e->is_dir)
                fm_draw_folder_icon(cr, ix + cw * 0.5, iy + 10.0 + th_box * 0.5, 72.0, e->name, pal);
            else
                fm_draw_file_icon(cr, ix + cw * 0.5, iy + 10.0 + th_box * 0.5, 68.0, e, pal);
            fm_txt_wrap_c(cr, e->name, sans, 10.6, ix + cw * 0.5, iy + th_box + 15.0, cw - 10.0,
                          e->is_hidden ? fm_with_a(pal->fg, 0.62) : pal->fg);
            fm_push_hit(st, ix, iy, cw, ch, HIT_ENTRY, i);
        }
    } else if (st->view_mode == VIEW_DETAIL) {
        double hh = 28.0, rh = 29.0;
        st->content_h = hh + 4.0 + st->nentries * rh + 12.0;
        double max_sc = fmax(0.0, st->content_h - vh);
        if (st->scroll_y > max_sc) st->scroll_y = max_sc;
        if (st->scroll_y < 0.0) st->scroll_y = 0.0;

        /* Rows */
        int i0 = (int)fmax(0.0, floor((st->scroll_y - 2.0) / rh) - 1);
        for (int i = i0; i < st->nentries; i++) {
            double ry = vy + hh + 2.0 + i * rh - st->scroll_y;
            if (ry > vy + vh) break;
            if (ry + rh < vy + hh) continue;
            FmEntry *e = &st->entries[i];
            bool sel = e->selected;
            bool hov = (i == st->hov_idx);
            bool dnd_t = (st->dnd_active && st->dnd_hov_entry == i && e->is_dir);
            if (sel || hov) {
                fm_rrect(cr, vx + 6.0, ry + 1.0, vw - 18.0, rh - 2.0, 6.0);
                fm_set_c(cr, fm_with_a(pal->accent, sel ? 0.22 : 0.12));
                cairo_fill(cr);
            } else if (i % 2 == 1) {
                cairo_set_source_rgba(cr, pal->alt.r, pal->alt.g, pal->alt.b, 0.65);
                cairo_rectangle(cr, vx, ry, vw, rh);
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, vx + 6.5, ry + 1.5, vw - 19.0, rh - 3.0, 6.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.92));
                cairo_set_line_width(cr, 1.4);
                cairo_stroke(cr);
            }
            if (e->is_dir) fm_draw_folder_icon(cr, vx + 22.0, ry + rh * 0.5, 22.0, e->name, pal);
            else fm_draw_file_icon(cr, vx + 22.0, ry + rh * 0.5, 20.0, e, pal);
            double name_w = fmax(80.0, vw - 350.0);
            fm_txt_l_ellip(cr, e->name, sans, PANGO_WEIGHT_NORMAL, 11.6, vx + 38.0, ry + rh * 0.5,
                           name_w, e->is_hidden ? fm_with_a(pal->fg, 0.60) : pal->fg);
            if (!e->is_dir) {
                char sb[32]; fs_fmt_size(e->size, sb, sizeof(sb));
                fm_txt_r(cr, sb, sans, PANGO_WEIGHT_NORMAL, 10.8, vx + vw - 224.0, ry + rh * 0.5, fm_with_a(pal->fg, 0.72));
            } else {
                fm_txt_r(cr, "\u2014", sans, PANGO_WEIGHT_NORMAL, 10.8, vx + vw - 224.0, ry + rh * 0.5, fm_with_a(pal->muted, 0.7));
            }
            fm_txt_l(cr, fs_file_type(e), sans, PANGO_WEIGHT_NORMAL, 10.8, vx + vw - 204.0, ry + rh * 0.5, fm_with_a(pal->fg, 0.68));
            char mb[32] = "-";
            struct tm tm_buf;
            struct tm *tm = localtime_r(&e->mtime, &tm_buf);
            if (tm) strftime(mb, sizeof(mb), "%Y-%m-%d %H:%M", tm);
            fm_txt_r(cr, mb, sans, PANGO_WEIGHT_NORMAL, 10.6, vx + vw - 18.0, ry + rh * 0.5, fm_with_a(pal->fg, 0.64));
            fm_push_hit(st, vx + 6.0, ry + 1.0, vw - 18.0, rh - 2.0, HIT_ENTRY, i);
        }

        /* Sticky Header */
        fm_set_c(cr, pal->chrome);
        cairo_rectangle(cr, vx, vy, vw, hh);
        cairo_fill(cr);
        fm_set_c(cr, pal->border);
        cairo_rectangle(cr, vx, vy + hh - 1.0, vw, 1.0);
        cairo_fill(cr);
        const char *arrow = st->sort_asc ? " \u25b4" : " \u25be";
        char hn[32], hs[32], ht[32], hm[32];
        snprintf(hn, sizeof(hn), "Name%s", st->sort_col == SORT_NAME ? arrow : "");
        snprintf(hs, sizeof(hs), "Size%s", st->sort_col == SORT_SIZE ? arrow : "");
        snprintf(ht, sizeof(ht), "Type%s", st->sort_col == SORT_TYPE ? arrow : "");
        snprintf(hm, sizeof(hm), "Modified%s", st->sort_col == SORT_MTIME ? arrow : "");
        fm_txt_l(cr, hn, sans, PANGO_WEIGHT_MEDIUM, 11.2, vx + 38.0, vy + hh * 0.5, fm_with_a(pal->fg, 0.84));
        fm_txt_r(cr, hs, sans, PANGO_WEIGHT_MEDIUM, 11.2, vx + vw - 224.0, vy + hh * 0.5, fm_with_a(pal->fg, 0.84));
        fm_txt_l(cr, ht, sans, PANGO_WEIGHT_MEDIUM, 11.2, vx + vw - 204.0, vy + hh * 0.5, fm_with_a(pal->fg, 0.84));
        fm_txt_r(cr, hm, sans, PANGO_WEIGHT_MEDIUM, 11.2, vx + vw - 18.0, vy + hh * 0.5, fm_with_a(pal->fg, 0.84));
        fm_push_hit(st, vx, vy, vw - 295.0, hh, HIT_SORT_COL, SORT_NAME);
        fm_push_hit(st, vx + vw - 295.0, vy, 82.0, hh, HIT_SORT_COL, SORT_SIZE);
        fm_push_hit(st, vx + vw - 210.0, vy, 74.0, hh, HIT_SORT_COL, SORT_TYPE);
        fm_push_hit(st, vx + vw - 135.0, vy, 130.0, hh, HIT_SORT_COL, SORT_MTIME);
    } else if (st->view_mode == VIEW_COMPACT) {
        double col_w = 216.0, rh = 28.0;
        int cols = (int)fmax(1.0, (vw - 24.0) / (col_w + 8.0));
        int rows = (st->nentries + cols - 1) / cols;
        st->content_h = 20.0 + rows * rh + 12.0;
        double max_sc = fmax(0.0, st->content_h - vh);
        if (st->scroll_y > max_sc) st->scroll_y = max_sc;
        if (st->scroll_y < 0.0) st->scroll_y = 0.0;
        int r0 = (int)fmax(0.0, floor((st->scroll_y - 10.0) / rh) - 1);
        for (int i = r0 * cols; i < st->nentries; i++) {
            int col = i % cols, row = i / cols;
            double ix = vx + 12.0 + col * (col_w + 8.0);
            double iy = vy + 10.0 + row * rh - st->scroll_y;
            if (iy > vy + vh) break;
            if (iy + rh < vy) continue;
            FmEntry *e = &st->entries[i];
            bool sel = e->selected;
            bool hov = (i == st->hov_idx);
            bool dnd_t = (st->dnd_active && st->dnd_hov_entry == i && e->is_dir);
            if (sel || hov) {
                fm_rrect(cr, ix, iy, col_w, rh - 2.0, 6.0);
                fm_set_c(cr, fm_with_a(pal->accent, sel ? 0.22 : 0.12));
                cairo_fill(cr);
            }
            if (dnd_t) {
                fm_rrect(cr, ix + 0.5, iy + 0.5, col_w - 1.0, rh - 3.0, 6.0);
                fm_set_c(cr, fm_with_a(pal->accent, 0.92));
                cairo_set_line_width(cr, 1.4);
                cairo_stroke(cr);
            }
            if (e->is_dir) fm_draw_folder_icon(cr, ix + 16.0, iy + rh * 0.5 - 1.0, 21.0, e->name, pal);
            else fm_draw_file_icon(cr, ix + 16.0, iy + rh * 0.5 - 1.0, 19.0, e, pal);
            fm_txt_l_ellip(cr, e->name, sans, PANGO_WEIGHT_NORMAL, 11.4, ix + 32.0,
                           iy + rh * 0.5 - 1.0, col_w - 40.0, e->is_hidden ? fm_with_a(pal->fg, 0.60) : pal->fg);
            fm_push_hit(st, ix, iy, col_w, rh - 2.0, HIT_ENTRY, i);
        }
    }

    /* Rubber-band selection box */
    if (st->rb_active) {
        double rx = fmin(st->rb_x0, st->rb_x1), ry = fmin(st->rb_y0, st->rb_y1);
        double rw = fabs(st->rb_x1 - st->rb_x0), rh = fabs(st->rb_y1 - st->rb_y0);
        cairo_rectangle(cr, rx, ry, rw, rh);
        fm_set_c(cr, fm_with_a(pal->accent, 0.16));
        cairo_fill_preserve(cr);
        fm_set_c(cr, fm_with_a(pal->accent, 0.72));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
    }

    /* Scrollbar */
    if (st->content_h > vh + 2.0) {
        double tr_x = vx + vw - 8.0, tr_y = vy + (st->view_mode == VIEW_DETAIL ? 30.0 : 4.0);
        double tr_h = vh - (st->view_mode == VIEW_DETAIL ? 34.0 : 8.0);
        double frac = fmax(0.08, fmin(1.0, vh / st->content_h));
        double th = tr_h * frac;
        double ty = tr_y + (st->scroll_y / (st->content_h - vh)) * (tr_h - th);
        fm_rrect(cr, tr_x, ty, 5.0, th, 2.5);
        fm_set_c(cr, fm_with_a(pal->fg, st->scroll_dragging ? 0.48 : 0.24));
        cairo_fill(cr);
        fm_push_hit(st, tr_x - 4.0, tr_y, 12.0, tr_h, HIT_SCROLL_TRACK, 0);
        fm_push_hit(st, tr_x - 4.0, ty, 12.0, th, HIT_SCROLL_THUMB, 0);
    }
    cairo_restore(cr);

    /* Status bar (26 px normal, 46 px picker footer) */
    double st_y = wh - st_h;
    fm_set_c(cr, pal->chrome);
    cairo_rectangle(cr, 0, st_y, ww, st_h);
    cairo_fill(cr);
    fm_set_c(cr, pal->border);
    cairo_rectangle(cr, 0, st_y, ww, 1.0);
    cairo_fill(cr);

    if (st->pick_mode) {
        double btn_h = 28.0, btn_y = st_y + (st_h - btn_h) * 0.5;
        double ok_w = 82.0, cancel_w = 78.0;
        double ok_x = ww - 12.0 - ok_w;
        double cancel_x = ok_x - 8.0 - cancel_w;
        const char *ok_lbl = (st->pick_mode == 4) ? "Save"
                           : (st->pick_mode == 3) ? "Select" : "Open";

        if (st->pick_mode == 4) {
            fm_txt_l(cr, "Name:", sans, PANGO_WEIGHT_MEDIUM, 11.4, 14.0, st_y + st_h * 0.5, pal->muted);
            double in_x = 62.0, in_w = fmax(120.0, cancel_x - in_x - 14.0);
            fm_draw_input_box(cr, in_x, btn_y, in_w, btn_h,
                              st->pick_name, "filename...", st->pick_name_focus,
                              st->blink_on, pal, sans, 11.5);
            fm_push_hit(st, in_x, btn_y, in_w, btn_h, HIT_PICK_INPUT, 0);
        } else {
            int fcnt = 0;
            const char *single_name = NULL;
            for (int i = 0; i < st->nentries; i++) {
                if (st->entries[i].selected) {
                    if (st->pick_mode == 3 ? st->entries[i].is_dir : !st->entries[i].is_dir) {
                        fcnt++;
                        single_name = st->entries[i].name;
                    }
                }
            }
            char pmsg[256];
            if (st->status_msg[0] && now_sec < st->status_until)
                snprintf(pmsg, sizeof(pmsg), "%s", st->status_msg);
            else if (st->pick_mode == 3)
                snprintf(pmsg, sizeof(pmsg), "Folder: %s", (fcnt == 1 && single_name) ? single_name : st->cwd);
            else if (fcnt == 1 && single_name)
                snprintf(pmsg, sizeof(pmsg), "Selected: %s", single_name);
            else if (fcnt > 1)
                snprintf(pmsg, sizeof(pmsg), "%d files selected", fcnt);
            else
                snprintf(pmsg, sizeof(pmsg), "%s", st->pick_mode == 2 ? "Select one or more files (Ctrl+Click, Enter)" : "Select a file (Enter or double-click)");
            fm_txt_l_ellip(cr, pmsg, sans, PANGO_WEIGHT_NORMAL, 11.4, 14.0, st_y + st_h * 0.5,
                           fmax(80.0, cancel_x - 28.0), fm_with_a(pal->fg, 0.88));
        }

        bool hov_c = (st->hov_kind == HIT_PICK_CANCEL);
        fm_rrect(cr, cancel_x, btn_y, cancel_w, btn_h, 6.0);
        fm_set_c(cr, hov_c ? fm_with_a(pal->fg, 0.14) : pal->input);
        cairo_fill_preserve(cr);
        fm_set_c(cr, fm_with_a(pal->fg, 0.16));
        cairo_set_line_width(cr, 1.0);
        cairo_stroke(cr);
        fm_txt_c(cr, "Cancel", sans, PANGO_WEIGHT_MEDIUM, 11.4, cancel_x + cancel_w * 0.5, st_y + st_h * 0.5, pal->fg);
        fm_push_hit(st, cancel_x, btn_y, cancel_w, btn_h, HIT_PICK_CANCEL, 0);

        bool hov_ok = (st->hov_kind == HIT_PICK_OK);
        fm_rrect(cr, ok_x, btn_y, ok_w, btn_h, 6.0);
        fm_set_c(cr, hov_ok ? fm_with_a(pal->accent, 0.90) : pal->accent);
        cairo_fill(cr);
        fm_txt_c(cr, ok_lbl, sans, PANGO_WEIGHT_SEMIBOLD, 11.4, ok_x + ok_w * 0.5, st_y + st_h * 0.5, pal->bg);
        fm_push_hit(st, ok_x, btn_y, ok_w, btn_h, HIT_PICK_OK, 0);
    } else {
    int scnt = 0;
    off_t sbytes = 0;
    for (int i = 0; i < st->nentries; i++) {
        if (st->entries[i].selected) {
            scnt++;
            if (!st->entries[i].is_dir) sbytes += st->entries[i].size;
        }
    }
    char left_st[224];
    if (st->job_busy) {
        snprintf(left_st, sizeof(left_st), "\uf110  %s", st->job_label);
    } else if (st->status_msg[0] && now_sec < st->status_until) {
        snprintf(left_st, sizeof(left_st), "%s", st->status_msg);
    } else if (scnt > 0) {
        char szb[32]; fs_fmt_size(sbytes, szb, sizeof(szb));
        snprintf(left_st, sizeof(left_st), "%d selected (%s)%s", scnt, szb,
                 st->clip_count > 0 ? (st->clip_cut ? "  ·  Cut ready" : "  ·  Copied") : "");
    } else {
        snprintf(left_st, sizeof(left_st), "%d item(s) (%d hidden)%s",
                 st->nentries, st->hidden_cnt,
                 st->clip_count > 0 ? (st->clip_cut ? "  ·  Cut ready" : "  ·  Clipboard ready") : "");
    }
    fm_txt_l_ellip(cr, left_st, sans, PANGO_WEIGHT_NORMAL, 11.2, 12.0, st_y + st_h * 0.5,
                   ww * 0.62, fm_with_a(pal->fg, st->job_busy ? 0.96 : 0.86));

    if (st->fs_total > 0) {
        char right_st[96];
        double fg = (double)st->fs_free / (1024.0 * 1024.0 * 1024.0);
        double tg = (double)st->fs_total / (1024.0 * 1024.0 * 1024.0);
        snprintf(right_st, sizeof(right_st), "Free space: %.1f GiB (Total: %.1f GiB)", fg, tg);
        fm_txt_r(cr, right_st, sans, PANGO_WEIGHT_NORMAL, 11.2, ww - 12.0, st_y + st_h * 0.5, fm_with_a(pal->fg, 0.86));
    }
    }

    /* Context menu & modals on top */
    fm_draw_context_menu(cr, st, pal);
    fm_draw_modal(cr, st, pal);

    /* Crisp hairline frame */
    fm_rrect(cr, 0.5, 0.5, ww - 1.0, wh - 1.0, 0.0);
    fm_set_c(cr, fm_with_a(pal->fg, 0.16));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);
}

static void fm_render_drag_icon(cairo_t *cr, int w, int h, int count,
                                bool is_dir, const char *label, const FmPal *pal) {
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_rgba(cr, 0, 0, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    fm_rrect(cr, 2.0, 2.0, w - 4.0, h - 4.0, 9.0);
    fm_set_c(cr, fm_with_a(pal->bg, 0.88));
    cairo_fill_preserve(cr);
    fm_set_c(cr, fm_with_a(pal->accent, 0.85));
    cairo_set_line_width(cr, 1.2);
    cairo_stroke(cr);

    if (is_dir) {
        fm_draw_folder_icon(cr, 28.0, h * 0.5, 28.0, label ? label : "", pal);
    } else {
        FmEntry dummy;
        memset(&dummy, 0, sizeof(dummy));
        snprintf(dummy.name, sizeof(dummy.name), "%s", label ? label : "file");
        fm_draw_file_icon(cr, 28.0, h * 0.5, 26.0, &dummy, pal);
    }
    char txt[64];
    if (count > 1) snprintf(txt, sizeof(txt), "%d items", count);
    else snprintf(txt, sizeof(txt), "%s", label ? label : "item");
    fm_txt_l_ellip(cr, txt, g_cfg.font_sans, PANGO_WEIGHT_MEDIUM, 11.4, 48.0, h * 0.5, w - 60.0, pal->fg);
}

#endif

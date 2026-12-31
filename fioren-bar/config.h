#ifndef FIOREN_CONFIG_H
#define FIOREN_CONFIG_H

#include <sys/stat.h>

#define FIOREN_SYS_CONF "/etc/fioren-bar/config.conf"
#define TOAST_MAX_CAP 8

typedef struct {
    /* Colors & dynamic wallpaper palette */
    bool auto_palette;
    double palette_saturation;
    char palette_export_underterm[256];
    char palette_export_css[256];

    Color bg;
    Color fg;
    Color color0;
    Color color1;
    Color color12;
    Color secondary;
    Color border;
    bool has_border_override;
    double bg_alpha;
    double border_alpha;
    double fg_clock_alpha;
    double fg_ws_idle_alpha;
    double fg_ws_occ_alpha;

    /* Bar geometry & spacing */
    int bar_height;
    int margin_top;
    int margin_lr;
    double pad_l;
    double pad_r;
    double radius;
    double border_w;
    int persistent_tags;
    double force_scale;

    double sep_h;
    double sep_w;
    double sep_gap_l;
    double sep_gap_r;
    double sep2_gap_r;
    double sep3_gap_l;
    double sep3_gap_r;

    double ws_pill_w;
    double ws_pill_h;
    double ws_pill_gap;
    double ws_slot_w;
    double ws_radius;
    double ws_urg_radius;

    double icon_gap;
    double snd_wifi_gap;
    double drawer_gap;
    double drawer_val_gap;

    /* Typography */
    char font_main[96];
    char font_serif[96];
    double clk_font_px;
    double ws_font_px;
    double icon_font_px;
    double sound_font_px;
    double drawer_font_px;
    double media_note_px;
    double media_text_px;
    char clock_format[48];
    char clock_format_alt[64];

    /* Media & cava */
    double media_note_gap;
    double media_dash_gap;
    double media_cava_gap;
    double cava_bar_w;
    double cava_bar_gap;
    double cava_max_h;
    double cava_min_h;
    int cava_fps;

    /* Animations (seconds) */
    double ws_anim_open;
    double ws_anim_close;
    double drawer_anim_open;
    double drawer_anim_close;

    /* Launcher C2 */
    double ln_width;
    double ln_body_h;
    double ln_left_w;
    int ln_rows;
    double ln_anim_open;
    double ln_anim_close;
    double ln_sel_anim;
    double ln_cursor_blink;
    char ln_wallpaper[384];
    char wall_dir[384];
    char clip_dir[384];
    int clip_max_items;

    /* OSD & Notifications */
    bool dock_mode;
    bool notify_drain_bar;
    char notify_app_fallback[32];

    bool osd_enabled;
    int osd_w;
    int osd_h;
    int osd_dock_h;
    int osd_margin_top;
    double osd_hold_sec;
    double osd_fade_sec;

    bool toast_enabled;
    int toast_max;
    int toast_w;
    int toast_gap;
    int toast_margin_top;
    double toast_pad_x;
    double toast_pad_y;
    double toast_timeout_sec;
    double toast_timeout_critical_sec;

    /* Polling & Hardware */
    int fast_poll_ms;
    int sys_poll_sec;
    int vol_step_pct;
    int bl_step_pct;
    double scroll_threshold;
    bool weather_enabled;
    int weather_interval_sec;
    double weather_lat;
    double weather_lon;
} BarConfig;

typedef struct {
    bool exists;
    time_t mtime_sec;
    long mtime_nsec;
    off_t size;
} CfgStamp;

static BarConfig g_cfg;
static CfgStamp g_cfg_stamps[4];
static int g_cava_fps_cur = 20;

static void bar_runtime_path(const char *name, char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) {
        snprintf(out, cap, "%s/%s", rt, name);
    } else {
        snprintf(out, cap, "/tmp/%s-%u", name, (unsigned)getuid());
    }
}

static void bar_thumb_cache_dir(char *out, size_t cap) {
    bar_runtime_path("fioren-wall-thumbs", out, cap);
}

static void cfg_resolve_theme_export(const char *val, const char *fname, char *out, size_t cap) {
    if (!cap) return;
    out[0] = 0;
    if (!val || !val[0]) return;
    if (!strcasecmp(val, "auto")) {
        if (!strcmp(fname, "colors")) {
            const char *env = getenv("UNDERTERM_COLORS");
            if (env && env[0]) {
                snprintf(out, cap, "%s", env);
                return;
            }
        }
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && rt[0])
            snprintf(out, cap, "%s/fioren-theme/%s", rt, fname);
        else
            snprintf(out, cap, "/tmp/fioren-theme-%u/%s", (unsigned)getuid(), fname);
        return;
    }
    snprintf(out, cap, "%s", val);
}

static void cfg_set_defaults(void) {
    memset(&g_cfg, 0, sizeof(g_cfg));

    g_cfg.auto_palette = true;
    g_cfg.palette_saturation = 1.0;
    snprintf(g_cfg.palette_export_underterm, sizeof(g_cfg.palette_export_underterm), "auto");
    snprintf(g_cfg.palette_export_css, sizeof(g_cfg.palette_export_css), "auto");

    g_cfg.bg = hex_color("#0B0B0C", 1.0);
    g_cfg.fg = hex_color("#DBDCDE", 1.0);
    g_cfg.color0 = hex_color("#0B0B0C", 1.0);
    g_cfg.color1 = hex_color("#8F9092", 1.0);
    g_cfg.color12 = hex_color("#959798", 1.0);
    g_cfg.secondary = hex_color("#8C8D8F", 1.0);
    g_cfg.has_border_override = false;
    g_cfg.bg_alpha = 1.0;
    g_cfg.border_alpha = 1.0;
    g_cfg.fg_clock_alpha = 0.78;
    g_cfg.fg_ws_idle_alpha = 0.62;
    g_cfg.fg_ws_occ_alpha = 0.90;

    g_cfg.bar_height = 25;
    g_cfg.margin_top = 3;
    g_cfg.margin_lr = 8;
    g_cfg.pad_l = 12.0;
    g_cfg.pad_r = 12.0;
    g_cfg.radius = 6.0;
    g_cfg.border_w = 1.2;
    g_cfg.persistent_tags = 5;
    g_cfg.force_scale = 0.0;

    g_cfg.sep_h = 10.0;
    g_cfg.sep_w = 1.0;
    g_cfg.sep_gap_l = 13.0;
    g_cfg.sep_gap_r = 10.0;
    g_cfg.sep2_gap_r = 14.0;
    g_cfg.sep3_gap_l = 13.5;
    g_cfg.sep3_gap_r = 14.0;

    g_cfg.ws_pill_w = 28.0;
    g_cfg.ws_pill_h = 18.0;
    g_cfg.ws_pill_gap = 6.5;
    g_cfg.ws_slot_w = 18.0;
    g_cfg.ws_radius = 6.0;
    g_cfg.ws_urg_radius = 8.0;

    g_cfg.icon_gap = 12.5;
    g_cfg.snd_wifi_gap = 16.0;
    g_cfg.drawer_gap = 9.0;
    g_cfg.drawer_val_gap = 6.0;

    snprintf(g_cfg.font_main, sizeof(g_cfg.font_main), "JetBrainsMono Nerd Font");
    snprintf(g_cfg.font_serif, sizeof(g_cfg.font_serif), "Georgia, Noto Serif, serif");
    g_cfg.clk_font_px = 10.2;
    g_cfg.ws_font_px = 10.5;
    g_cfg.icon_font_px = 11.8;
    g_cfg.sound_font_px = 11.3;
    g_cfg.drawer_font_px = 9.8;
    g_cfg.media_note_px = 8.8;
    g_cfg.media_text_px = 10.2;
    snprintf(g_cfg.clock_format, sizeof(g_cfg.clock_format), "%%I:%%M");
    snprintf(g_cfg.clock_format_alt, sizeof(g_cfg.clock_format_alt), "%%a | %%H:%%M | %%e %%b");

    g_cfg.media_note_gap = 8.5;
    g_cfg.media_dash_gap = 8.5;
    g_cfg.media_cava_gap = 16.0;
    g_cfg.cava_bar_w = 3.9;
    g_cfg.cava_bar_gap = 1.1;
    g_cfg.cava_max_h = 10.5;
    g_cfg.cava_min_h = 1.5;
    g_cfg.cava_fps = 20;

    g_cfg.ws_anim_open = 0.25;
    g_cfg.ws_anim_close = 0.21;
    g_cfg.drawer_anim_open = 0.27;
    g_cfg.drawer_anim_close = 0.22;

    g_cfg.ln_width = 524.0;
    g_cfg.ln_body_h = 228.0;
    g_cfg.ln_left_w = 178.0;
    g_cfg.ln_rows = 5;
    g_cfg.ln_anim_open = 0.23;
    g_cfg.ln_anim_close = 0.18;
    g_cfg.ln_sel_anim = 0.15;
    g_cfg.ln_cursor_blink = 0.53;
    g_cfg.ln_wallpaper[0] = 0;
    snprintf(g_cfg.wall_dir, sizeof(g_cfg.wall_dir), "/usr/share/wallpapers/Walls");
    snprintf(g_cfg.clip_dir, sizeof(g_cfg.clip_dir), "~/.local/share/fioren-clip");
    g_cfg.clip_max_items = 64;

    g_cfg.dock_mode = true;
    g_cfg.notify_drain_bar = true;
    snprintf(g_cfg.notify_app_fallback, sizeof(g_cfg.notify_app_fallback), "System");

    g_cfg.osd_enabled = true;
    g_cfg.osd_w = 264;
    g_cfg.osd_h = 36;
    g_cfg.osd_dock_h = 34;
    g_cfg.osd_margin_top = 8;
    g_cfg.osd_hold_sec = 1.45;
    g_cfg.osd_fade_sec = 0.20;

    g_cfg.toast_enabled = true;
    g_cfg.toast_max = 4;
    g_cfg.toast_w = 308;
    g_cfg.toast_gap = 8;
    g_cfg.toast_margin_top = 8;
    g_cfg.toast_pad_x = 12.0;
    g_cfg.toast_pad_y = 9.0;
    g_cfg.toast_timeout_sec = 4.0;
    g_cfg.toast_timeout_critical_sec = 7.0;

    g_cfg.fast_poll_ms = 80;
    g_cfg.sys_poll_sec = 2;
    g_cfg.vol_step_pct = 5;
    g_cfg.bl_step_pct = 5;
    g_cfg.scroll_threshold = 8.0;
    g_cfg.weather_enabled = true;
    g_cfg.weather_interval_sec = 1800;
    g_cfg.weather_lat = -7.7956;
    g_cfg.weather_lon = 110.3695;
}

static char *cfg_trim(char *s) {
    while (*s && isspace((unsigned char)*s)) s++;
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    return s;
}

static char *cfg_unquote(char *s) {
    size_t n = strlen(s);
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = 0;
        return s + 1;
    }
    return s;
}

static double cfg_clamp_d(double v, double lo, double hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int cfg_clamp_i(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static bool cfg_parse_bool(const char *v) {
    if (!strcasecmp(v, "true") || !strcasecmp(v, "yes") || !strcasecmp(v, "on") || !strcmp(v, "1"))
        return true;
    return false;
}

static void cfg_apply_kv(const char *k, const char *v) {
    /* Colors & dynamic wallpaper palette */
    if (!strcmp(k, "auto_palette")) g_cfg.auto_palette = cfg_parse_bool(v);
    else if (!strcmp(k, "palette_saturation")) g_cfg.palette_saturation = cfg_clamp_d(atof(v), 0.0, 1.5);
    else if (!strcmp(k, "palette_export_underterm")) snprintf(g_cfg.palette_export_underterm, sizeof(g_cfg.palette_export_underterm), "%s", v);
    else if (!strcmp(k, "palette_export_css")) snprintf(g_cfg.palette_export_css, sizeof(g_cfg.palette_export_css), "%s", v);
    else if (!strcmp(k, "bg") || !strcmp(k, "background")) g_cfg.bg = hex_color(v, 1.0);
    else if (!strcmp(k, "fg") || !strcmp(k, "foreground")) g_cfg.fg = hex_color(v, 1.0);
    else if (!strcmp(k, "color0")) g_cfg.color0 = hex_color(v, 1.0);
    else if (!strcmp(k, "color1")) g_cfg.color1 = hex_color(v, 1.0);
    else if (!strcmp(k, "color12") || !strcmp(k, "accent")) g_cfg.color12 = hex_color(v, 1.0);
    else if (!strcmp(k, "secondary") || !strcmp(k, "accent2")) g_cfg.secondary = hex_color(v, 1.0);
    else if (!strcmp(k, "border")) {
        if (!v[0] || !strcasecmp(v, "auto")) g_cfg.has_border_override = false;
        else { g_cfg.border = hex_color(v, 1.0); g_cfg.has_border_override = true; }
    }
    else if (!strcmp(k, "bg_alpha")) g_cfg.bg_alpha = cfg_clamp_d(atof(v), 0.1, 1.0);
    else if (!strcmp(k, "border_alpha")) g_cfg.border_alpha = cfg_clamp_d(atof(v), 0.0, 1.0);
    else if (!strcmp(k, "fg_clock_alpha")) g_cfg.fg_clock_alpha = cfg_clamp_d(atof(v), 0.1, 1.0);
    else if (!strcmp(k, "fg_ws_idle_alpha")) g_cfg.fg_ws_idle_alpha = cfg_clamp_d(atof(v), 0.1, 1.0);
    else if (!strcmp(k, "fg_ws_occ_alpha")) g_cfg.fg_ws_occ_alpha = cfg_clamp_d(atof(v), 0.1, 1.0);

    /* Geometry */
    else if (!strcmp(k, "bar_height")) g_cfg.bar_height = cfg_clamp_i(atoi(v), 18, 64);
    else if (!strcmp(k, "margin_top")) g_cfg.margin_top = cfg_clamp_i(atoi(v), 0, 64);
    else if (!strcmp(k, "margin_lr")) g_cfg.margin_lr = cfg_clamp_i(atoi(v), 0, 128);
    else if (!strcmp(k, "pad_l")) g_cfg.pad_l = cfg_clamp_d(atof(v), 0.0, 64.0);
    else if (!strcmp(k, "pad_r")) g_cfg.pad_r = cfg_clamp_d(atof(v), 0.0, 64.0);
    else if (!strcmp(k, "radius")) g_cfg.radius = cfg_clamp_d(atof(v), 0.0, 32.0);
    else if (!strcmp(k, "border_width")) g_cfg.border_w = cfg_clamp_d(atof(v), 0.0, 6.0);
    else if (!strcmp(k, "persistent_tags")) g_cfg.persistent_tags = cfg_clamp_i(atoi(v), 1, MAX_TAGS);
    else if (!strcmp(k, "force_scale")) {
        double fs = atof(v);
        if (!isfinite(fs) || fs <= 0.25) g_cfg.force_scale = 0.0;
        else g_cfg.force_scale = cfg_clamp_d(fs, 0.5, 4.0);
    }

    else if (!strcmp(k, "sep_h")) g_cfg.sep_h = cfg_clamp_d(atof(v), 2.0, 48.0);
    else if (!strcmp(k, "sep_w")) g_cfg.sep_w = cfg_clamp_d(atof(v), 0.5, 6.0);
    else if (!strcmp(k, "sep_gap_l")) g_cfg.sep_gap_l = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "sep_gap_r")) g_cfg.sep_gap_r = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "sep2_gap_r")) g_cfg.sep2_gap_r = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "sep3_gap_l")) g_cfg.sep3_gap_l = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "sep3_gap_r")) g_cfg.sep3_gap_r = cfg_clamp_d(atof(v), 0.0, 48.0);

    else if (!strcmp(k, "ws_pill_w")) g_cfg.ws_pill_w = cfg_clamp_d(atof(v), 12.0, 64.0);
    else if (!strcmp(k, "ws_pill_h")) g_cfg.ws_pill_h = cfg_clamp_d(atof(v), 10.0, 48.0);
    else if (!strcmp(k, "ws_pill_gap")) g_cfg.ws_pill_gap = cfg_clamp_d(atof(v), 0.0, 24.0);
    else if (!strcmp(k, "ws_slot_w")) g_cfg.ws_slot_w = cfg_clamp_d(atof(v), 10.0, 48.0);
    else if (!strcmp(k, "ws_radius")) g_cfg.ws_radius = cfg_clamp_d(atof(v), 0.0, 24.0);
    else if (!strcmp(k, "ws_urg_radius")) g_cfg.ws_urg_radius = cfg_clamp_d(atof(v), 0.0, 24.0);

    else if (!strcmp(k, "icon_gap")) g_cfg.icon_gap = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "snd_wifi_gap")) g_cfg.snd_wifi_gap = cfg_clamp_d(atof(v), 0.0, 64.0);
    else if (!strcmp(k, "drawer_gap")) g_cfg.drawer_gap = cfg_clamp_d(atof(v), 0.0, 32.0);
    else if (!strcmp(k, "drawer_val_gap")) g_cfg.drawer_val_gap = cfg_clamp_d(atof(v), 0.0, 32.0);

    /* Typography */
    else if (!strcmp(k, "font_main") && v[0]) snprintf(g_cfg.font_main, sizeof(g_cfg.font_main), "%s", v);
    else if (!strcmp(k, "font_serif") && v[0]) snprintf(g_cfg.font_serif, sizeof(g_cfg.font_serif), "%s", v);
    else if (!strcmp(k, "clk_font_px")) g_cfg.clk_font_px = cfg_clamp_d(atof(v), 6.0, 28.0);
    else if (!strcmp(k, "ws_font_px")) g_cfg.ws_font_px = cfg_clamp_d(atof(v), 6.0, 28.0);
    else if (!strcmp(k, "icon_font_px")) g_cfg.icon_font_px = cfg_clamp_d(atof(v), 6.0, 28.0);
    else if (!strcmp(k, "sound_font_px")) g_cfg.sound_font_px = cfg_clamp_d(atof(v), 6.0, 28.0);
    else if (!strcmp(k, "drawer_font_px")) g_cfg.drawer_font_px = cfg_clamp_d(atof(v), 6.0, 24.0);
    else if (!strcmp(k, "media_note_px")) g_cfg.media_note_px = cfg_clamp_d(atof(v), 6.0, 24.0);
    else if (!strcmp(k, "media_text_px")) g_cfg.media_text_px = cfg_clamp_d(atof(v), 6.0, 24.0);
    else if (!strcmp(k, "clock_format") && v[0]) snprintf(g_cfg.clock_format, sizeof(g_cfg.clock_format), "%s", v);
    else if (!strcmp(k, "clock_format_alt") && v[0]) snprintf(g_cfg.clock_format_alt, sizeof(g_cfg.clock_format_alt), "%s", v);

    /* Media & cava */
    else if (!strcmp(k, "media_note_gap")) g_cfg.media_note_gap = cfg_clamp_d(atof(v), 0.0, 32.0);
    else if (!strcmp(k, "media_dash_gap")) g_cfg.media_dash_gap = cfg_clamp_d(atof(v), 0.0, 32.0);
    else if (!strcmp(k, "media_cava_gap")) g_cfg.media_cava_gap = cfg_clamp_d(atof(v), 0.0, 48.0);
    else if (!strcmp(k, "cava_bar_w")) g_cfg.cava_bar_w = cfg_clamp_d(atof(v), 1.0, 12.0);
    else if (!strcmp(k, "cava_bar_gap")) g_cfg.cava_bar_gap = cfg_clamp_d(atof(v), 0.0, 8.0);
    else if (!strcmp(k, "cava_max_h")) g_cfg.cava_max_h = cfg_clamp_d(atof(v), 4.0, 32.0);
    else if (!strcmp(k, "cava_min_h")) g_cfg.cava_min_h = cfg_clamp_d(atof(v), 0.5, 8.0);
    else if (!strcmp(k, "cava_fps")) g_cfg.cava_fps = cfg_clamp_i(atoi(v), 5, 60);

    /* Animations */
    else if (!strcmp(k, "ws_anim_open")) g_cfg.ws_anim_open = cfg_clamp_d(atof(v), 0.01, 2.0);
    else if (!strcmp(k, "ws_anim_close")) g_cfg.ws_anim_close = cfg_clamp_d(atof(v), 0.01, 2.0);
    else if (!strcmp(k, "drawer_anim_open")) g_cfg.drawer_anim_open = cfg_clamp_d(atof(v), 0.01, 2.0);
    else if (!strcmp(k, "drawer_anim_close")) g_cfg.drawer_anim_close = cfg_clamp_d(atof(v), 0.01, 2.0);

    /* Launcher */
    else if (!strcmp(k, "ln_width")) g_cfg.ln_width = cfg_clamp_d(atof(v), 360.0, 960.0);
    else if (!strcmp(k, "ln_body_h")) g_cfg.ln_body_h = cfg_clamp_d(atof(v), 140.0, 480.0);
    else if (!strcmp(k, "ln_left_w")) g_cfg.ln_left_w = cfg_clamp_d(atof(v), 100.0, 320.0);
    else if (!strcmp(k, "ln_rows")) g_cfg.ln_rows = cfg_clamp_i(atoi(v), 1, 10);
    else if (!strcmp(k, "ln_anim_open")) g_cfg.ln_anim_open = cfg_clamp_d(atof(v), 0.01, 2.0);
    else if (!strcmp(k, "ln_anim_close")) g_cfg.ln_anim_close = cfg_clamp_d(atof(v), 0.01, 2.0);
    else if (!strcmp(k, "ln_sel_anim")) g_cfg.ln_sel_anim = cfg_clamp_d(atof(v), 0.01, 1.0);
    else if (!strcmp(k, "ln_cursor_blink")) g_cfg.ln_cursor_blink = cfg_clamp_d(atof(v), 0.1, 2.0);
    else if (!strcmp(k, "ln_wallpaper")) snprintf(g_cfg.ln_wallpaper, sizeof(g_cfg.ln_wallpaper), "%s", v);
    else if (!strcmp(k, "wall_dir") && v[0]) snprintf(g_cfg.wall_dir, sizeof(g_cfg.wall_dir), "%s", v);
    else if (!strcmp(k, "clip_dir") && v[0]) snprintf(g_cfg.clip_dir, sizeof(g_cfg.clip_dir), "%s", v);
    else if (!strcmp(k, "clip_max_items")) g_cfg.clip_max_items = cfg_clamp_i(atoi(v), 8, 128);

    /* OSD & Notifications */
    else if (!strcmp(k, "dock_mode")) g_cfg.dock_mode = cfg_parse_bool(v);
    else if (!strcmp(k, "notify_drain_bar")) g_cfg.notify_drain_bar = cfg_parse_bool(v);
    else if (!strcmp(k, "notify_app_fallback") && v[0]) snprintf(g_cfg.notify_app_fallback, sizeof(g_cfg.notify_app_fallback), "%s", v);
    else if (!strcmp(k, "osd_enabled")) g_cfg.osd_enabled = cfg_parse_bool(v);
    else if (!strcmp(k, "osd_w")) g_cfg.osd_w = cfg_clamp_i(atoi(v), 120, 480);
    else if (!strcmp(k, "osd_h")) g_cfg.osd_h = cfg_clamp_i(atoi(v), 24, 96);
    else if (!strcmp(k, "osd_dock_h")) g_cfg.osd_dock_h = cfg_clamp_i(atoi(v), 24, 72);
    else if (!strcmp(k, "osd_margin_top")) g_cfg.osd_margin_top = cfg_clamp_i(atoi(v), 0, 128);
    else if (!strcmp(k, "osd_hold_sec")) g_cfg.osd_hold_sec = cfg_clamp_d(atof(v), 0.2, 10.0);
    else if (!strcmp(k, "osd_fade_sec")) g_cfg.osd_fade_sec = cfg_clamp_d(atof(v), 0.01, 2.0);

    else if (!strcmp(k, "toast_enabled")) g_cfg.toast_enabled = cfg_parse_bool(v);
    else if (!strcmp(k, "toast_max")) g_cfg.toast_max = cfg_clamp_i(atoi(v), 1, TOAST_MAX_CAP);
    else if (!strcmp(k, "toast_w")) g_cfg.toast_w = cfg_clamp_i(atoi(v), 160, 520);
    else if (!strcmp(k, "toast_gap")) g_cfg.toast_gap = cfg_clamp_i(atoi(v), 0, 32);
    else if (!strcmp(k, "toast_margin_top")) g_cfg.toast_margin_top = cfg_clamp_i(atoi(v), 0, 128);
    else if (!strcmp(k, "toast_pad_x")) g_cfg.toast_pad_x = cfg_clamp_d(atof(v), 4.0, 32.0);
    else if (!strcmp(k, "toast_pad_y")) g_cfg.toast_pad_y = cfg_clamp_d(atof(v), 4.0, 32.0);
    else if (!strcmp(k, "toast_timeout_sec")) g_cfg.toast_timeout_sec = cfg_clamp_d(atof(v), 0.5, 60.0);
    else if (!strcmp(k, "toast_timeout_critical_sec")) g_cfg.toast_timeout_critical_sec = cfg_clamp_d(atof(v), 0.5, 120.0);

    /* Polling & Hardware */
    else if (!strcmp(k, "fast_poll_ms")) g_cfg.fast_poll_ms = cfg_clamp_i(atoi(v), 20, 2000);
    else if (!strcmp(k, "sys_poll_sec")) g_cfg.sys_poll_sec = cfg_clamp_i(atoi(v), 1, 30);
    else if (!strcmp(k, "vol_step_pct")) g_cfg.vol_step_pct = cfg_clamp_i(atoi(v), 1, 25);
    else if (!strcmp(k, "bl_step_pct")) g_cfg.bl_step_pct = cfg_clamp_i(atoi(v), 1, 25);
    else if (!strcmp(k, "scroll_threshold")) g_cfg.scroll_threshold = cfg_clamp_d(atof(v), 0.5, 64.0);
    else if (!strcmp(k, "weather_enabled")) g_cfg.weather_enabled = cfg_parse_bool(v);
    else if (!strcmp(k, "weather_interval_sec")) g_cfg.weather_interval_sec = cfg_clamp_i(atoi(v), 60, 86400);
    else if (!strcmp(k, "weather_lat")) g_cfg.weather_lat = cfg_clamp_d(atof(v), -90.0, 90.0);
    else if (!strcmp(k, "weather_lon")) g_cfg.weather_lon = cfg_clamp_d(atof(v), -180.0, 180.0);
}

static void cfg_load_ini_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char *s = cfg_trim(line);
        if (!s[0] || s[0] == '#' || s[0] == ';' || s[0] == '[') continue;
        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = 0;
        char *k = cfg_trim(s);
        char *v = cfg_unquote(cfg_trim(eq + 1));
        if (k[0]) cfg_apply_kv(k, v);
    }
    fclose(f);
}

static void cfg_build_paths(char out[4][512]) {
    snprintf(out[0], 512, "%s", FIOREN_SYS_CONF);
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(out[1], 512, "%s/.config/fioren-bar/config.conf", home);
        snprintf(out[2], 512, "%s/.config/waybar/wallust/colors-waybar.css", home);
        snprintf(out[3], 512, "%s/.config/fioren-bar/colors", home);
    } else {
        out[1][0] = out[2][0] = out[3][0] = 0;
    }
}

static CfgStamp cfg_stat_path(const char *path) {
    CfgStamp st = {0};
    struct stat sb;
    if (path[0] && stat(path, &sb) == 0) {
        st.exists = true;
        st.mtime_sec = sb.st_mtim.tv_sec;
        st.mtime_nsec = sb.st_mtim.tv_nsec;
        st.size = sb.st_size;
    }
    return st;
}

static void cfg_sync_palette(void) {
    g_pal.bg = with_alpha(g_cfg.bg, g_cfg.bg_alpha);
    g_pal.fg = g_cfg.fg;
    g_pal.fg_clock = with_alpha(g_cfg.fg, g_cfg.fg_clock_alpha);
    g_pal.fg_ws_idle = with_alpha(g_cfg.fg, g_cfg.fg_ws_idle_alpha);
    g_pal.fg_ws_occ = with_alpha(g_cfg.fg, g_cfg.fg_ws_occ_alpha);
    g_pal.color0 = g_cfg.color0;
    g_pal.color1 = g_cfg.color1;
    g_pal.color12 = g_cfg.color12;
    g_pal.secondary = g_cfg.secondary;
    g_pal.border = g_cfg.has_border_override
        ? with_alpha(g_cfg.border, g_cfg.border_alpha)
        : mix_black(g_cfg.color1, 0.68, g_cfg.border_alpha);
}

static void cfg_load_all(void) {
    cfg_set_defaults();
    char paths[4][512];
    cfg_build_paths(paths);
    /* Optional legacy palette CSS/colors files first */
    if (paths[2][0]) load_palette_file(paths[2], &g_cfg.bg, &g_cfg.fg, &g_cfg.color0, &g_cfg.color1, &g_cfg.color12, &g_cfg.secondary);
    if (paths[3][0]) load_palette_file(paths[3], &g_cfg.bg, &g_cfg.fg, &g_cfg.color0, &g_cfg.color1, &g_cfg.color12, &g_cfg.secondary);
    /* System-wide native config, then optional user override */
    cfg_load_ini_file(paths[0]);
    if (paths[1][0]) cfg_load_ini_file(paths[1]);
    cfg_sync_palette();
    for (int i = 0; i < 4; i++)
        g_cfg_stamps[i] = cfg_stat_path(paths[i]);
}

static bool cfg_files_changed(void) {
    char paths[4][512];
    cfg_build_paths(paths);
    for (int i = 0; i < 4; i++) {
        CfgStamp st = cfg_stat_path(paths[i]);
        if (st.exists != g_cfg_stamps[i].exists ||
            st.mtime_sec != g_cfg_stamps[i].mtime_sec ||
            st.mtime_nsec != g_cfg_stamps[i].mtime_nsec ||
            st.size != g_cfg_stamps[i].size) {
            return true;
        }
    }
    return false;
}

#endif

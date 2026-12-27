#ifndef FIOREN_PALETTE_H
#define FIOREN_PALETTE_H

#include <sys/stat.h>

typedef struct {
    char wp_path[384];
    CfgStamp cfg_stamp;
    CfgStamp wp_stamp;
    bool valid;
} PalWatchState;

static PalWatchState g_pal_watch = {0};

typedef struct {
    uint8_t r, g, b;
} PalRGB;

static double pal_clamp(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static double pal_lin_chan(double c) {
    return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double pal_luminance(PalRGB c) {
    return 0.2126 * pal_lin_chan(c.r / 255.0)
         + 0.7152 * pal_lin_chan(c.g / 255.0)
         + 0.0722 * pal_lin_chan(c.b / 255.0);
}

static double pal_contrast(PalRGB a, PalRGB b) {
    double la = pal_luminance(a), lb = pal_luminance(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

static void pal_rgb_to_hsl(PalRGB c, double *h, double *s, double *l) {
    double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b));
    double d = mx - mn;
    *l = (mx + mn) * 0.5;
    if (d < 1e-6) {
        *h = 0.0;
        *s = 0.0;
        return;
    }
    *s = *l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
    if (mx == r) *h = fmod((g - b) / d + 6.0, 6.0);
    else if (mx == g) *h = (b - r) / d + 2.0;
    else *h = (r - g) / d + 4.0;
    *h *= 60.0;
}

static double pal_hue_to_rgb(double p, double q, double t) {
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static PalRGB pal_hsl_to_rgb(double h, double s, double l) {
    h = fmod(h, 360.0);
    if (h < 0.0) h += 360.0;
    s = pal_clamp(s, 0.0, 1.0);
    l = pal_clamp(l, 0.0, 1.0);
    double r, g, b;
    if (s < 1e-6) {
        r = g = b = l;
    } else {
        double q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
        double p = 2.0 * l - q;
        double hn = h / 360.0;
        r = pal_hue_to_rgb(p, q, hn + 1.0 / 3.0);
        g = pal_hue_to_rgb(p, q, hn);
        b = pal_hue_to_rgb(p, q, hn - 1.0 / 3.0);
    }
    return (PalRGB){
        (uint8_t)lround(pal_clamp(r, 0.0, 1.0) * 255.0),
        (uint8_t)lround(pal_clamp(g, 0.0, 1.0) * 255.0),
        (uint8_t)lround(pal_clamp(b, 0.0, 1.0) * 255.0),
    };
}

static PalRGB pal_ensure_contrast(double h, double s, double l, PalRGB bg, double min_ratio) {
    PalRGB c = pal_hsl_to_rgb(h, s, l);
    for (int i = 0; i < 24 && pal_contrast(c, bg) < min_ratio && l < 0.96; i++) {
        l += 0.02;
        c = pal_hsl_to_rgb(h, s, l);
    }
    return c;
}

static double pal_pull_hue(double base_h, double target_h, double amount) {
    double diff = target_h - base_h;
    while (diff > 180.0) diff -= 360.0;
    while (diff < -180.0) diff += 360.0;
    double out = fmod(base_h + diff * amount, 360.0);
    return out < 0.0 ? out + 360.0 : out;
}

static double pal_hue_dist(double a, double b) {
    double d = fabs(a - b);
    return d > 180.0 ? 360.0 - d : d;
}

static Color pal_to_color(PalRGB c) {
    return (Color){ c.r / 255.0, c.g / 255.0, c.b / 255.0, 1.0 };
}

static void pal_ensure_parent_dir(const char *path) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = 0;
    mkdir(dir, 0755);
}

static void pal_write_atomic(const char *path, const char *content) {
    if (!path || !path[0]) return;
    pal_ensure_parent_dir(path);
    char tmp[544];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fputs(content, f);
    if (fflush(f) == 0) {
        fclose(f);
        if (rename(tmp, path) != 0) unlink(tmp);
    } else {
        fclose(f);
        unlink(tmp);
    }
}

static void pal_export_files(PalRGB bg, PalRGB fg, PalRGB accent, const PalRGB ansi[16]) {
    if (g_cfg.palette_export_underterm[0]) {
        char buf[1024];
        int n = snprintf(buf, sizeof(buf),
            "background = #%02x%02x%02x\n"
            "foreground = #%02x%02x%02x\n"
            "cursor-color = #%02x%02x%02x\n"
            "cursor-text = #%02x%02x%02x\n",
            bg.r, bg.g, bg.b,
            fg.r, fg.g, fg.b,
            accent.r, accent.g, accent.b,
            bg.r, bg.g, bg.b);
        for (int i = 0; i < 16 && n > 0 && n < (int)sizeof(buf) - 32; i++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                          "palette = %d=#%02x%02x%02x\n",
                          i, ansi[i].r, ansi[i].g, ansi[i].b);
        }
        pal_write_atomic(g_cfg.palette_export_underterm, buf);
    }
    if (g_cfg.palette_export_css[0]) {
        char buf[1024];
        int n = snprintf(buf, sizeof(buf),
            "@define-color foreground #%02x%02x%02x;\n"
            "@define-color background #%02x%02x%02x;\n"
            "@define-color cursor #%02x%02x%02x;\n"
            "@define-color primary #%02x%02x%02x;\n"
            "@define-color secondary #%02x%02x%02x;\n"
            "@define-color yellow #%02x%02x%02x;\n",
            fg.r, fg.g, fg.b,
            bg.r, bg.g, bg.b,
            accent.r, accent.g, accent.b,
            ansi[12].r, ansi[12].g, ansi[12].b,
            ansi[13].r, ansi[13].g, ansi[13].b,
            ansi[11].r, ansi[11].g, ansi[11].b);
        for (int i = 0; i < 16 && n > 0 && n < (int)sizeof(buf) - 40; i++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                          "@define-color color%d #%02x%02x%02x;\n",
                          i, ansi[i].r, ansi[i].g, ansi[i].b);
        }
        pal_write_atomic(g_cfg.palette_export_css, buf);
    }
}

/* Salience-weighted dark palette extraction (mirrors wallust resized/salience/dark). */
static bool pal_finish_from_bins(double b_wt[24], double b_sin[24], double b_cos[24],
                                 double b_sat[24], double sat_hist[20], double total_px,
                                 PalRGB *out_bg, PalRGB *out_fg, PalRGB *out_c1,
                                 PalRGB *out_accent, PalRGB *out_sec, PalRGB ansi[16]) {
    const int bins = 24;
    /* Compute 90th-percentile saturation to keep monochrome wallpapers neutral. */
    double acc = 0.0, sat_p90 = 0.0;
    for (int i = 0; i < 20; i++) {
        acc += sat_hist[i];
        if (total_px > 0.0 && acc >= total_px * 0.90) {
            sat_p90 = (i + 0.5) / 20.0;
            break;
        }
    }

    int best1 = -1;
    double best1_w = 0.0;
    for (int i = 0; i < bins; i++) {
        double nb = b_wt[i] + 0.35 * (b_wt[(i + bins - 1) % bins] + b_wt[(i + 1) % bins]);
        if (nb > best1_w) { best1_w = nb; best1 = i; }
    }

    if (sat_p90 < 0.14 || best1 < 0 || best1_w < 0.5) {
        /* Neutral Fioren V2 monochrome dark palette. */
        *out_bg     = (PalRGB){ 0x0B, 0x0B, 0x0C };
        *out_fg     = (PalRGB){ 0xDB, 0xDC, 0xDE };
        *out_c1     = (PalRGB){ 0x8F, 0x90, 0x92 };
        *out_accent = (PalRGB){ 0x95, 0x97, 0x98 };
        *out_sec    = (PalRGB){ 0x8C, 0x8D, 0x8F };
        const PalRGB mono[16] = {
            {0x0B,0x0B,0x0C}, {0x9C,0x86,0x86}, {0x8E,0x9C,0x8F}, {0xA3,0x9C,0x8C},
            {0x7D,0x7F,0x82}, {0x94,0x8F,0x99}, {0x8C,0x8E,0x91}, {0xC5,0xC6,0xC8},
            {0x4E,0x4F,0x52}, {0xB5,0x9C,0x9C}, {0xA2,0xB2,0xA3}, {0xB8,0xB1,0xA0},
            {0x95,0x97,0x98}, {0x8C,0x8D,0x8F}, {0xAE,0xB0,0xB3}, {0xEA,0xEB,0xED},
        };
        memcpy(ansi, mono, sizeof(mono));
        return true;
    }

    double s1 = b_sin[best1] + 0.35 * (b_sin[(best1 + bins - 1) % bins] + b_sin[(best1 + 1) % bins]);
    double c1 = b_cos[best1] + 0.35 * (b_cos[(best1 + bins - 1) % bins] + b_cos[(best1 + 1) % bins]);
    double h1 = atan2(s1, c1) * 180.0 / M_PI;
    if (h1 < 0.0) h1 += 360.0;
    double sat1 = pal_clamp(b_sat[best1] / (b_wt[best1] + 1e-6), 0.18, 0.90) * g_cfg.palette_saturation;

    int best2 = -1;
    double best2_w = 0.0;
    for (int i = 0; i < bins; i++) {
        double hi = (i + 0.5) * (360.0 / bins);
        if (pal_hue_dist(h1, hi) < 42.0) continue;
        double nb = b_wt[i] + 0.30 * (b_wt[(i + bins - 1) % bins] + b_wt[(i + 1) % bins]);
        if (nb > best2_w) { best2_w = nb; best2 = i; }
    }
    double h2 = fmod(h1 + 36.0, 360.0);
    double sat2 = pal_clamp(sat1 * 0.85, 0.22, 0.72);
    if (best2 >= 0 && best2_w >= best1_w * 0.18) {
        h2 = atan2(b_sin[best2], b_cos[best2]) * 180.0 / M_PI;
        if (h2 < 0.0) h2 += 360.0;
        sat2 = pal_clamp(b_sat[best2] / (b_wt[best2] + 1e-6), 0.20, 0.80) * g_cfg.palette_saturation;
    }

    PalRGB bg = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.26, 0.06, 0.20), 0.055);
    PalRGB fg = pal_ensure_contrast(h1, 0.06, 0.87, bg, 10.0);
    PalRGB muted = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.14, 0.05, 0.16), 0.56);
    PalRGB accent = pal_ensure_contrast(h1, pal_clamp(sat1 * 0.88, 0.28, 0.78), 0.65, bg, 4.8);
    PalRGB sec = pal_ensure_contrast(h2, pal_clamp(sat2 * 0.80, 0.24, 0.70), 0.62, bg, 4.5);

    *out_bg = bg;
    *out_fg = fg;
    *out_c1 = muted;
    *out_accent = accent;
    *out_sec = sec;

    /* Harmonized dark ANSI 16-color palette (strong pull keeps terminal & fastfetch clearly synced). */
    const double base_hues[6] = { 6.0, 122.0, 40.0, 212.0, 292.0, 182.0 };
    double sat_a = pal_clamp(0.42 + sat1 * 0.25, 0.36, 0.72);
    ansi[0] = bg;
    for (int i = 0; i < 6; i++) {
        double hh = pal_pull_hue(base_hues[i], h1, 0.42);
        ansi[1 + i] = pal_ensure_contrast(hh, sat_a, 0.60, bg, 4.5);
        ansi[9 + i] = pal_ensure_contrast(hh, pal_clamp(sat_a + 0.08, 0.40, 0.80), 0.72, bg, 5.8);
    }
    ansi[4]  = pal_ensure_contrast(h1, pal_clamp(sat1 * 0.74, 0.26, 0.70), 0.56, bg, 4.3);
    ansi[6]  = pal_ensure_contrast(pal_pull_hue(h2, h1, 0.32), pal_clamp(sat2 * 0.72, 0.24, 0.68), 0.58, bg, 4.4);
    ansi[7]  = pal_ensure_contrast(h1, 0.06, 0.78, bg, 7.5);
    ansi[8]  = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.16, 0.05, 0.18), 0.36);
    ansi[12] = accent;
    ansi[13] = sec;
    ansi[14] = pal_ensure_contrast(pal_pull_hue(h2, h1, 0.25), pal_clamp(sat2 * 0.84, 0.28, 0.76), 0.70, bg, 5.5);
    ansi[15] = pal_ensure_contrast(h1, 0.05, 0.92, bg, 12.0);
    return true;
}

static void pal_sample_pixel(PalRGB c, double b_wt[24], double b_sin[24], double b_cos[24],
                             double b_sat[24], double sat_hist[20], double *total_px) {
    const int bins = 24;
    double h, s, l;
    pal_rgb_to_hsl(c, &h, &s, &l);
    *total_px += 1.0;
    int sb = (int)(s * 19.99);
    if (sb >= 0 && sb < 20) sat_hist[sb] += 1.0;
    if (l < 0.07 || l > 0.94 || s < 0.06) return;
    double clarity = 1.0 - fabs(2.0 * l - 1.0);
    double w = pow(s, 1.35) * (0.25 + 0.75 * clarity);
    int bi = (int)(h / (360.0 / bins)) % bins;
    double rad = h * M_PI / 180.0;
    b_wt[bi] += w;
    b_sin[bi] += w * sin(rad);
    b_cos[bi] += w * cos(rad);
    b_sat[bi] += w * s;
}

static bool pal_generate_from_argb32(const uint32_t *px, int iw, int ih,
                                     PalRGB *out_bg, PalRGB *out_fg, PalRGB *out_c1,
                                     PalRGB *out_accent, PalRGB *out_sec, PalRGB ansi[16]) {
    if (!px || iw <= 0 || ih <= 0) return false;
    double b_wt[24] = {0}, b_sin[24] = {0}, b_cos[24] = {0}, b_sat[24] = {0};
    double sat_hist[20] = {0}, total_px = 0.0;
    int gw = iw < 64 ? iw : 64;
    int gh = ih < 64 ? ih : 64;
    for (int gy = 0; gy < gh; gy++) {
        int sy = (int)((long long)gy * ih / gh);
        for (int gx = 0; gx < gw; gx++) {
            int sx = (int)((long long)gx * iw / gw);
            uint32_t v = px[(size_t)sy * (size_t)iw + (size_t)sx];
            PalRGB c = { (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 8) & 0xFFu), (uint8_t)(v & 0xFFu) };
            pal_sample_pixel(c, b_wt, b_sin, b_cos, b_sat, sat_hist, &total_px);
        }
    }
    return pal_finish_from_bins(b_wt, b_sin, b_cos, b_sat, sat_hist, total_px,
                                out_bg, out_fg, out_c1, out_accent, out_sec, ansi);
}

static bool pal_generate_from_image(const char *path, PalRGB *out_bg, PalRGB *out_fg,
                                    PalRGB *out_c1, PalRGB *out_accent, PalRGB *out_sec,
                                    PalRGB ansi[16]) {
    int iw = 0, ih = 0, comp = 0;
    unsigned char *px = stbi_load(path, &iw, &ih, &comp, 3);
    if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return false;
    }
    double b_wt[24] = {0}, b_sin[24] = {0}, b_cos[24] = {0}, b_sat[24] = {0};
    double sat_hist[20] = {0}, total_px = 0.0;
    int gw = iw < 64 ? iw : 64;
    int gh = ih < 64 ? ih : 64;
    for (int gy = 0; gy < gh; gy++) {
        int sy = (int)((long long)gy * ih / gh);
        for (int gx = 0; gx < gw; gx++) {
            int sx = (int)((long long)gx * iw / gw);
            const unsigned char *p = px + ((size_t)sy * (size_t)iw + (size_t)sx) * 3;
            PalRGB c = { p[0], p[1], p[2] };
            pal_sample_pixel(c, b_wt, b_sin, b_cos, b_sat, sat_hist, &total_px);
        }
    }
    stbi_image_free(px);
    return pal_finish_from_bins(b_wt, b_sin, b_cos, b_sat, sat_hist, total_px,
                                out_bg, out_fg, out_c1, out_accent, out_sec, ansi);
}

static uint64_t pal_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

static uint32_t *pal_try_load_wp_thumb(const char *img_path, int *out_w, int *out_h) {
    struct stat st;
    if (stat(img_path, &st) != 0) return NULL;
    char cp[256];
    snprintf(cp, sizeof(cp), "/tmp/fioren-wall-thumbs/%016llx.raw",
             (unsigned long long)pal_fnv1a(img_path));
    FILE *f = fopen(cp, "rb");
    if (!f) return NULL;
    struct { uint32_t magic, w, h; int64_t fsize, fmtime; } hdr;
    uint32_t *px = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        hdr.magic == 0x46575431u &&
        hdr.w > 0 && hdr.w <= 512 && hdr.h > 0 && hdr.h <= 512 &&
        hdr.fsize == (int64_t)st.st_size && hdr.fmtime == (int64_t)st.st_mtime) {
        size_t npx = (size_t)hdr.w * (size_t)hdr.h;
        px = malloc(npx * sizeof(uint32_t));
        if (px && fread(px, sizeof(uint32_t), npx, f) == npx) {
            *out_w = (int)hdr.w;
            *out_h = (int)hdr.h;
        } else {
            free(px);
            px = NULL;
        }
    }
    fclose(f);
    return px;
}

static void pal_commit(PalRGB bg, PalRGB fg, PalRGB c1, PalRGB accent, PalRGB sec, const PalRGB ansi[16]) {
    g_cfg.bg = pal_to_color(bg);
    g_cfg.fg = pal_to_color(fg);
    g_cfg.color0 = pal_to_color(bg);
    g_cfg.color1 = pal_to_color(c1);
    g_cfg.color12 = pal_to_color(accent);
    g_cfg.secondary = pal_to_color(sec);
    cfg_sync_palette();
    pal_export_files(bg, fg, accent, ansi);
    snprintf(g_pal_ipc_cmd, sizeof(g_pal_ipc_cmd),
             "colors 0x%02x%02x%02xff 0x%02x%02x%02xff 0x%02x%02x%02x99 0x%02x%02x%02x80 "
             "0x%02x%02x%02xff 0x%02x%02x%02xff 0x%02x%02x%02xd8 0x%02x%02x%02xa0\n",
             accent.r, accent.g, accent.b,
             accent.r, accent.g, accent.b,
             c1.r, c1.g, c1.b,
             c1.r, c1.g, c1.b,
             accent.r, accent.g, accent.b,
             bg.r, bg.g, bg.b,
             fg.r, fg.g, fg.b,
             accent.r, accent.g, accent.b);
    ipc_send_cmd(g_pal_ipc_cmd);
}

static void pal_refresh_from_argb(const char *wp, const uint32_t *argb, int w, int h) {
    g_pal_watch.cfg_stamp = cfg_stat_path("/etc/progressive/config.py");
    g_pal_watch.wp_stamp = cfg_stat_path(wp);
    snprintf(g_pal_watch.wp_path, sizeof(g_pal_watch.wp_path), "%.383s", wp);
    g_pal_watch.valid = true;

    if (!g_cfg.auto_palette || !argb || w <= 0 || h <= 0) return;
    PalRGB bg, fg, c1, accent, sec, ansi[16];
    if (pal_generate_from_argb32(argb, w, h, &bg, &fg, &c1, &accent, &sec, ansi))
        pal_commit(bg, fg, c1, accent, sec, ansi);
}

static void pal_refresh(void) {
    char wp[384] = "";
    ln_find_wallpaper_path(wp, sizeof(wp));
    g_pal_watch.cfg_stamp = cfg_stat_path("/etc/progressive/config.py");
    g_pal_watch.wp_stamp = cfg_stat_path(wp);
    snprintf(g_pal_watch.wp_path, sizeof(g_pal_watch.wp_path), "%.383s", wp);
    g_pal_watch.valid = true;

    if (!g_cfg.auto_palette || !wp[0]) return;

    PalRGB bg, fg, c1, accent, sec, ansi[16];
    int tw = 0, th = 0;
    uint32_t *tpx = pal_try_load_wp_thumb(wp, &tw, &th);
    if (tpx) {
        bool ok = pal_generate_from_argb32(tpx, tw, th, &bg, &fg, &c1, &accent, &sec, ansi);
        free(tpx);
        if (ok) { pal_commit(bg, fg, c1, accent, sec, ansi); return; }
    }
    if (pal_generate_from_image(wp, &bg, &fg, &c1, &accent, &sec, ansi))
        pal_commit(bg, fg, c1, accent, sec, ansi);
}

static bool pal_sources_changed(void) {
    if (!g_cfg.auto_palette) return false;
    CfgStamp cs = cfg_stat_path("/etc/progressive/config.py");
    if (cs.exists != g_pal_watch.cfg_stamp.exists ||
        cs.mtime_sec != g_pal_watch.cfg_stamp.mtime_sec ||
        cs.mtime_nsec != g_pal_watch.cfg_stamp.mtime_nsec ||
        cs.size != g_pal_watch.cfg_stamp.size) {
        return true;
    }
    char wp[384] = "";
    ln_find_wallpaper_path(wp, sizeof(wp));
    if (strcmp(wp, g_pal_watch.wp_path) != 0)
        return true;
    CfgStamp ws = cfg_stat_path(wp);
    if (ws.exists != g_pal_watch.wp_stamp.exists ||
        ws.mtime_sec != g_pal_watch.wp_stamp.mtime_sec ||
        ws.mtime_nsec != g_pal_watch.wp_stamp.mtime_nsec ||
        ws.size != g_pal_watch.wp_stamp.size) {
        return true;
    }
    return false;
}

#endif

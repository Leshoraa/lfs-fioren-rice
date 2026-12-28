/*
 * fioren-lock — lightweight Wayland session lockscreen (ext-session-lock-v1)
 * Flat OLED editorial aesthetic with cached backdrop/text layers, smooth
 * self-rotating Progressive-style orbital rings, natural animations,
 * top-capsule morphing music controller (Super+N or hover), and bottom-left
 * track indicator.
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <pwd.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <jpeglib.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "ext-session-lock-v1-client-protocol.h"

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#include "../fioren-bar/stb_image.h"
#pragma GCC diagnostic pop

#ifndef AUTH_HELPER_PATH
#define AUTH_HELPER_PATH "/usr/local/libexec/fioren-lock-auth"
#endif

#define ORBIT_R_MAIN     416.0
#define ORBIT_OMEGA        0.16   /* rad/s: calm full revolution ~39s */
#define ORBIT_IDLE_DT      0.032  /* ~31 FPS idle orbit pacing (silky & ultra-light) */
#define CAP_W_CLOSED     290.0
#define CAP_H_CLOSED      34.0
#define CAP_W_OPEN       396.0
#define CAP_H_OPEN       114.0
#define CAP_Y             22.0
#define MAX_SHOW_DOTS     10

typedef struct { double r, g, b, a; } Color;

typedef struct {
    Color bg, fg, accent, secondary, err, dim;
    const char *font_main;
    const char *font_serif;
} Theme;

typedef struct {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h;
    bool busy;
} ShmBuf;

typedef struct OutputLock {
    struct wl_list link;
    uint32_t name;
    struct wl_output *output;
    struct wl_surface *surface;
    struct ext_session_lock_surface_v1 *lock_surface;
    struct wl_callback *frame_cb;
    int w, h;
    bool configured;
    ShmBuf bufs[2];
    /* Pre-baked caches: zero radial gradients & zero Pango layout work per frame! */
    cairo_surface_t *bg_surf;
    cairo_surface_t *static_surf;
    cairo_surface_t *cap_surf;
    int cache_w, cache_h;
    bool static_dirty;
    bool cap_dirty;
    int full_damage;
} OutputLock;

/* Wayland globals */
static struct wl_display *g_dpy = NULL;
static struct wl_registry *g_reg = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_keyboard *g_kb = NULL;
static struct wl_pointer *g_ptr = NULL;
static struct ext_session_lock_manager_v1 *g_lock_mgr = NULL;
static struct ext_session_lock_v1 *g_lock = NULL;
static struct wl_list g_outputs;

static struct xkb_context *g_xkb_ctx = NULL;
static struct xkb_keymap *g_xkb_km = NULL;
static struct xkb_state *g_xkb_st = NULL;

/* Theme & system info */
static Theme g_theme;
static char g_user[64] = "user";
static char g_host[32] = "LFS";
static char g_wp_path[512] = "";
static char g_media[192] = "";
static char g_media_artist[96] = "";
static char g_media_title[128] = "";
static bool g_media_active = false;
static bool g_media_playing = false;

static int g_bat_pct = -1;
static bool g_ac_online = false;
static int g_temp_c = -1;
static bool g_wifi_on = false;
static double g_sys_poll_ts = -100.0;

/* Media controller (top-capsule morph) state */
static bool g_media_pinned = false;
static bool g_media_hover = false;
static bool g_media_want = false;
static double g_media_anim = 0.0;
static double g_media_anim_from = 0.0;
static double g_media_anim_ts = -100.0;
static double g_media_poll_ts = -100.0;
static double g_media_recheck_ts = -100.0;
static int g_media_btn_hover = -1;
static double g_ptr_x = -1.0, g_ptr_y = -1.0;
static bool g_ptr_inside = false;
static int g_last_w = 1920, g_last_h = 1200;

/* Password & lock state */
static char g_pw[256];
static size_t g_pw_len = 0;
static int g_wrong_dots = 0;
static bool g_caps = false;
static bool g_ctrl = false;
static bool g_super = false;
static bool g_alt = false;
static bool g_wrong = false;
static bool g_running = true;
static bool g_locked = false;
static bool g_unlocking = false;
static int g_exit_code = 0;

/* Animation state */
static double g_start_ts = 0.0;
static bool g_first_frame_pending = true;
static double g_unlock_ts = -100.0;
static double g_shake_ts = -100.0;
static double g_wrong_ts = -100.0;
static double g_err_anim = 0.0;
static double g_err_from = 0.0;
static double g_err_ts = -100.0;
static double g_focus_anim = 0.0;
static double g_focus_from = 0.0;
static double g_focus_ts = -100.0;
static bool g_focus_want = false;
static double g_bullet_ts[MAX_SHOW_DOTS];
static double g_orbit_nudge = 0.0;
static double g_orbit_nudge_from = 0.0;
static double g_orbit_nudge_target = 0.0;
static double g_orbit_nudge_ts = -100.0;
static double g_caret_t0 = 0.0;
static double g_last_orbit_draw = -100.0;
static int g_last_min = -1;
static bool g_dirty = true;

/* Cached Pango font descriptions / layouts inside password & media drawer */
static void mark_all_static_dirty(void) {
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        ol->static_dirty = true;
        ol->full_damage = 2;
    }
}
static void mark_all_cap_dirty(void) {
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        ol->cap_dirty = true;
        ol->full_damage = 2;
    }
}

/* Utilities */
static void wipe_mem(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double ease_out_cubic(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

static double ease_in_out_cubic(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    return t < 0.5 ? 4.0 * t * t * t : 1.0 - pow(-2.0 * t + 2.0, 3.0) * 0.5;
}

static double spring_pop(double dt) {
    if (dt < 0.0) return 0.25;
    if (dt >= 0.22) return 1.0;
    double t = dt / 0.22;
    return 1.0 - exp(-7.5 * t) * cos(t * 5.2) * 0.72;
}

static double lock_scale(int W, int H) {
    double sc = fmin((double)W / 1920.0, (double)H / 1200.0);
    if (sc < 0.65) sc = 0.65;
    if (sc > 1.50) sc = 1.50;
    return sc;
}

static Color hex_col(const char *hex, double a) {
    if (*hex == '#') hex++;
    unsigned int v = 0;
    sscanf(hex, "%x", &v);
    return (Color){
        ((v >> 16) & 0xff) / 255.0,
        ((v >> 8) & 0xff) / 255.0,
        (v & 0xff) / 255.0,
        a
    };
}

static Color with_a(Color c, double a) { c.a = a; return c; }

static Color mix_col(Color a, Color b, double t) {
    if (t <= 0.0) return a;
    if (t >= 1.0) return b;
    return (Color){
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        a.a + (b.a - a.a) * t
    };
}

static void set_c(cairo_t *cr, Color c) { cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a); }

static bool read_line_file(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    if (!fgets(out, (int)cap, f)) { fclose(f); return false; }
    fclose(f);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ')) out[--n] = 0;
    return n > 0;
}

static int count_utf8_cp(const char *s, size_t len) {
    int n = 0;
    for (size_t i = 0; i < len; i++)
        if (((unsigned char)s[i] & 0xC0) != 0x80) n++;
    return n;
}

static void load_theme(void) {
    g_theme.bg         = hex_col("#0b0b0c", 1.0);
    g_theme.fg         = hex_col("#dbdcde", 1.0);
    g_theme.accent     = hex_col("#959798", 1.0);
    g_theme.secondary  = hex_col("#8c8d8f", 1.0);
    g_theme.err        = hex_col("#9c8686", 1.0);
    g_theme.dim        = hex_col("#4e4f52", 1.0);
    g_theme.font_main  = "JetBrainsMono Nerd Font";
    g_theme.font_serif = "Georgia, Noto Serif, serif";

    FILE *f = fopen("/tmp/fioren-theme/colors", "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char val[64];
        if (sscanf(line, "background = %63s", val) == 1) g_theme.bg = hex_col(val, 1.0);
        else if (sscanf(line, "foreground = %63s", val) == 1) g_theme.fg = hex_col(val, 1.0);
        else if (sscanf(line, "cursor-color = %63s", val) == 1) g_theme.accent = hex_col(val, 1.0);
        else if (sscanf(line, "palette = 1=%63s", val) == 1) g_theme.err = hex_col(val, 1.0);
        else if (sscanf(line, "palette = 8=%63s", val) == 1) g_theme.dim = hex_col(val, 1.0);
        else if (sscanf(line, "palette = 13=%63s", val) == 1) g_theme.secondary = hex_col(val, 1.0);
    }
    fclose(f);
}

static void load_wallpaper_path(void) {
    g_wp_path[0] = 0;
    if (read_line_file("/etc/fioren-wallpaper", g_wp_path, sizeof(g_wp_path)) &&
        access(g_wp_path, R_OK) == 0)
        return;
    snprintf(g_wp_path, sizeof(g_wp_path), "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg");
    if (access(g_wp_path, R_OK) != 0)
        g_wp_path[0] = 0;
}

/* Media helpers */
static void refresh_media(void) {
    g_media_poll_ts = now_sec();
    char prev_line[192];
    bool prev_play = g_media_playing;
    snprintf(prev_line, sizeof(prev_line), "%s", g_media);

    g_media[0] = 0;
    g_media_artist[0] = 0;
    g_media_title[0] = 0;
    g_media_active = false;
    g_media_playing = false;
    FILE *mp = popen("playerctl metadata --format '{{status}}\t{{artist}}\t{{title}}' 2>/dev/null", "r");
    if (mp) {
        char line[384];
        if (fgets(line, sizeof(line), mp)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
            char *t1 = strchr(line, '\t');
            if (t1) {
                *t1++ = 0;
                char *t2 = strchr(t1, '\t');
                if (t2) *t2++ = 0;
                if (!strcmp(line, "Playing") || !strcmp(line, "Paused")) {
                    g_media_active = true;
                    g_media_playing = !strcmp(line, "Playing");
                    if (t1[0]) snprintf(g_media_artist, sizeof(g_media_artist), "%.95s", t1);
                    if (t2 && t2[0]) snprintf(g_media_title, sizeof(g_media_title), "%.127s", t2);
                    if (g_media_artist[0] && g_media_title[0])
                        snprintf(g_media, sizeof(g_media), "%s \u2014 %s", g_media_artist, g_media_title);
                    else if (g_media_title[0])
                        snprintf(g_media, sizeof(g_media), "%s", g_media_title);
                    else if (g_media_artist[0])
                        snprintf(g_media, sizeof(g_media), "%s", g_media_artist);
                }
            }
        }
        pclose(mp);
    }
    if (strcmp(prev_line, g_media) != 0 || prev_play != g_media_playing)
        mark_all_static_dirty();
}

static void spawn_playerctl(const char *cmd) {
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t gp = fork();
        if (gp == 0) {
            int fd = open("/dev/null", O_RDWR);
            if (fd >= 0) {
                dup2(fd, STDIN_FILENO);
                dup2(fd, STDOUT_FILENO);
                dup2(fd, STDERR_FILENO);
                if (fd > 2) close(fd);
            }
            char *const args[] = { "playerctl", (char *)cmd, NULL };
            execvp("playerctl", args);
            _exit(127);
        }
        _exit(0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) ;
}

static void refresh_sys_info(bool force) {
    double now = now_sec();
    if (!force && now - g_sys_poll_ts < 5.0) return;
    g_sys_poll_ts = now;

    int old_bat = g_bat_pct, old_tmp = g_temp_c;
    bool old_ac = g_ac_online, old_wifi = g_wifi_on;

    g_bat_pct = -1;
    g_ac_online = false;
    const char *bat_paths[] = {
        "/sys/class/power_supply/BATT/capacity",
        "/sys/class/power_supply/BAT0/capacity",
        "/sys/class/power_supply/BAT1/capacity",
        NULL
    };
    for (int i = 0; bat_paths[i]; i++) {
        char buf[32];
        if (read_line_file(bat_paths[i], buf, sizeof(buf))) { g_bat_pct = atoi(buf); break; }
    }
    const char *ac_paths[] = {
        "/sys/class/power_supply/ACAD/online",
        "/sys/class/power_supply/AC/online",
        "/sys/class/power_supply/ADP0/online",
        "/sys/class/power_supply/ADP1/online",
        NULL
    };
    for (int i = 0; ac_paths[i]; i++) {
        char buf[32];
        if (read_line_file(ac_paths[i], buf, sizeof(buf))) { g_ac_online = (atoi(buf) != 0); break; }
    }

    g_temp_c = -1;
    for (int i = 0; i < 16; i++) {
        char np[96], tp[96], name[64], val[32];
        snprintf(np, sizeof(np), "/sys/class/hwmon/hwmon%d/name", i);
        snprintf(tp, sizeof(tp), "/sys/class/hwmon/hwmon%d/temp1_input", i);
        if (!read_line_file(np, name, sizeof(name)) || !read_line_file(tp, val, sizeof(val)))
            continue;
        int tc = (int)(strtol(val, NULL, 10) / 1000);
        if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp")) { g_temp_c = tc; break; }
        if (g_temp_c < 0 && !strcmp(name, "acpitz")) g_temp_c = tc;
    }

    g_wifi_on = false;
    FILE *f = fopen("/proc/net/wireless", "r");
    if (f) {
        char line[256];
        int ln = 0;
        while (fgets(line, sizeof(line), f)) {
            ln++;
            if (ln >= 3 && strchr(line, ':')) { g_wifi_on = true; break; }
        }
        fclose(f);
    }

    if (force || old_bat != g_bat_pct || old_tmp != g_temp_c ||
        old_ac != g_ac_online || old_wifi != g_wifi_on)
        mark_all_cap_dirty();
}

/* Smooth transition updaters */
static void update_anims(double now) {
    double mt = g_media_want ? 1.0 : 0.0;
    if (g_media_anim_ts < 0.0) {
        g_media_anim = mt;
    } else {
        double dur = g_media_want ? 0.22 : 0.17;
        double dt = now - g_media_anim_ts;
        if (dt >= dur) { g_media_anim = mt; g_media_anim_ts = -100.0; }
        else g_media_anim = g_media_anim_from + (mt - g_media_anim_from) * ease_out_cubic(dt / dur);
    }

    double et = g_wrong ? 1.0 : 0.0;
    if (g_err_ts < 0.0) {
        g_err_anim = et;
    } else {
        double dur = g_wrong ? 0.14 : 0.34;
        double dt = now - g_err_ts;
        if (dt >= dur) { g_err_anim = et; g_err_ts = -100.0; }
        else g_err_anim = g_err_from + (et - g_err_from) * ease_out_cubic(dt / dur);
    }

    double ft = g_focus_want ? 1.0 : 0.0;
    if (g_focus_ts < 0.0) {
        g_focus_anim = ft;
    } else {
        double dur = g_focus_want ? 0.18 : 0.22;
        double dt = now - g_focus_ts;
        if (dt >= dur) { g_focus_anim = ft; g_focus_ts = -100.0; }
        else g_focus_anim = g_focus_from + (ft - g_focus_from) * ease_out_cubic(dt / dur);
    }

    if (g_orbit_nudge_ts < 0.0) {
        g_orbit_nudge = g_orbit_nudge_target;
    } else {
        double dt = now - g_orbit_nudge_ts;
        if (dt >= 0.65) { g_orbit_nudge = g_orbit_nudge_target; g_orbit_nudge_ts = -100.0; }
        else g_orbit_nudge = g_orbit_nudge_from + (g_orbit_nudge_target - g_orbit_nudge_from) * ease_out_cubic(dt / 0.65);
    }
}

static void nudge_orbit(double delta) {
    double now = now_sec();
    update_anims(now);
    g_orbit_nudge_from = g_orbit_nudge;
    g_orbit_nudge_target += delta;
    g_orbit_nudge_ts = now;
}

static void set_media_want(bool want) {
    if (want == g_media_want) return;
    double now = now_sec();
    update_anims(now);
    g_media_want = want;
    g_media_anim_from = g_media_anim;
    g_media_anim_ts = now;
    if (want) refresh_media();
    nudge_orbit(want ? 0.14 : -0.05);
    g_dirty = true;
}

static void set_err_state(bool on) {
    if (on == g_wrong && g_err_ts < 0.0) return;
    double now = now_sec();
    update_anims(now);
    g_wrong = on;
    g_err_from = g_err_anim;
    g_err_ts = now;
    if (on) {
        g_wrong_ts = now;
        g_shake_ts = now;
        nudge_orbit(-0.18);
    }
    g_dirty = true;
}

static void sync_focus_state(void) {
    bool want = (g_pw_len > 0 && !g_wrong);
    if (want == g_focus_want) return;
    double now = now_sec();
    update_anims(now);
    g_focus_want = want;
    g_focus_from = g_focus_anim;
    g_focus_ts = now;
    g_dirty = true;
}

/* Fast vsync-driven animation vs calm ~31 FPS idle orbit rotation */
static bool fast_anim_active(double now) {
    if (g_unlocking) return true;
    if (now - g_start_ts < 0.40) return true;
    if (g_shake_ts > 0.0 && now - g_shake_ts < 0.48) return true;
    if (g_media_anim_ts >= 0.0 || g_err_ts >= 0.0 || g_focus_ts >= 0.0 || g_orbit_nudge_ts >= 0.0) return true;
    if (g_pw_len > 0) return true;
    for (int i = 0; i < MAX_SHOW_DOTS; i++)
        if (g_bullet_ts[i] > 0.0 && now - g_bullet_ts[i] < 0.24) return true;
    return false;
}

static void cap_rect(double cx, double *ox, double *oy, double *ow, double *oh) {
    *ow = CAP_W_CLOSED + (CAP_W_OPEN - CAP_W_CLOSED) * g_media_anim;
    *oh = CAP_H_CLOSED + (CAP_H_OPEN - CAP_H_CLOSED) * g_media_anim;
    *ox = cx - *ow * 0.5;
    *oy = CAP_Y;
}

static int media_hit_button(double vx, double vy, double vw) {
    double cx = vw * 0.5;
    double ox, oy, ow, oh;
    cap_rect(cx, &ox, &oy, &ow, &oh);
    double body_y = oy + 35.0;
    double body_h = oh - 35.0;
    double mbcy = body_y + body_h * 0.5;
    if (vy < oy + 34.0 || vy > oy + oh) return -1;
    double px_next = ox + ow - 28.0;
    double px_play = ox + ow - 60.0;
    double px_prev = ox + ow - 92.0;
    if (fabs(vy - mbcy) > 22.0) return -1;
    if (fabs(vx - px_prev) <= 15.0) return 0;
    if (fabs(vx - px_play) <= 16.5) return 1;
    if (fabs(vx - px_next) <= 15.0) return 2;
    return -1;
}

/* Wallpaper blur (3-pass separable box blur, runs ONCE on lock start) */
static void box_blur_h(const uint8_t *src, uint8_t *dst, int w, int h, int r) {
    double inv = 1.0 / (2 * r + 1);
    for (int y = 0; y < h; y++) {
        const uint8_t *row = src + (size_t)y * w * 4;
        uint8_t *orow = dst + (size_t)y * w * 4;
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) {
            int cx = i < 0 ? 0 : (i >= w ? w - 1 : i);
            sr += row[cx * 4 + 0]; sg += row[cx * 4 + 1]; sb += row[cx * 4 + 2];
        }
        for (int x = 0; x < w; x++) {
            orow[x * 4 + 0] = (uint8_t)(sr * inv + 0.5);
            orow[x * 4 + 1] = (uint8_t)(sg * inv + 0.5);
            orow[x * 4 + 2] = (uint8_t)(sb * inv + 0.5);
            orow[x * 4 + 3] = 255;
            int ox = x - r; if (ox < 0) ox = 0;
            int ix = x + r + 1; if (ix >= w) ix = w - 1;
            sr += row[ix * 4 + 0] - row[ox * 4 + 0];
            sg += row[ix * 4 + 1] - row[ox * 4 + 1];
            sb += row[ix * 4 + 2] - row[ox * 4 + 2];
        }
    }
}

static void box_blur_v(const uint8_t *src, uint8_t *dst, int w, int h, int r) {
    double inv = 1.0 / (2 * r + 1);
    for (int x = 0; x < w; x++) {
        int sr = 0, sg = 0, sb = 0;
        for (int i = -r; i <= r; i++) {
            int cy = i < 0 ? 0 : (i >= h ? h - 1 : i);
            const uint8_t *p = src + ((size_t)cy * w + x) * 4;
            sr += p[0]; sg += p[1]; sb += p[2];
        }
        for (int y = 0; y < h; y++) {
            uint8_t *op = dst + ((size_t)y * w + x) * 4;
            op[0] = (uint8_t)(sr * inv + 0.5);
            op[1] = (uint8_t)(sg * inv + 0.5);
            op[2] = (uint8_t)(sb * inv + 0.5);
            op[3] = 255;
            int oy = y - r; if (oy < 0) oy = 0;
            int iy = y + r + 1; if (iy >= h) iy = h - 1;
            const uint8_t *po = src + ((size_t)oy * w + x) * 4;
            const uint8_t *pi = src + ((size_t)iy * w + x) * 4;
            sr += pi[0] - po[0]; sg += pi[1] - po[1]; sb += pi[2] - po[2];
        }
    }
}

/* Drawing primitives */
static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0.0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0.0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, M_PI * 1.5);
    cairo_close_path(cr);
}

static PangoLayout *mk_layout(cairo_t *cr, const char *txt, const char *fam,
                              PangoWeight wt, PangoStyle st, double sz,
                              int ls, int *ow, int *oh) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *fd = pango_font_description_from_string(fam);
    pango_font_description_set_absolute_size(fd, sz * PANGO_SCALE);
    pango_font_description_set_weight(fd, wt);
    pango_font_description_set_style(fd, st);
    pango_layout_set_font_description(l, fd);
    pango_font_description_free(fd);
    if (ls != 0) {
        PangoAttrList *attrs = pango_attr_list_new();
        pango_attr_list_insert(attrs, pango_attr_letter_spacing_new(ls));
        pango_layout_set_attributes(l, attrs);
        pango_attr_list_unref(attrs);
    }
    pango_layout_set_text(l, txt, -1);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(l, &pw, &ph);
    if (ow) *ow = pw;
    if (oh) *oh = ph;
    return l;
}

static void draw_text_c(cairo_t *cr, const char *txt, const char *fam,
                        PangoWeight wt, PangoStyle st, double sz,
                        int ls, double cx, double cy, Color c) {
    int pw = 0, ph = 0;
    PangoLayout *l = mk_layout(cr, txt, fam, wt, st, sz, ls, &pw, &ph);
    cairo_move_to(cr, cx - pw * 0.5, cy - ph * 0.5);
    set_c(cr, c);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_text_l_ellip(cairo_t *cr, const char *txt, const char *fam,
                              PangoWeight wt, PangoStyle st, double sz,
                              int ls, double x, double cy, double max_w, Color c) {
    PangoLayout *l = mk_layout(cr, txt, fam, wt, st, sz, ls, NULL, NULL);
    pango_layout_set_single_paragraph_mode(l, TRUE);
    pango_layout_set_width(l, (int)(max_w * PANGO_SCALE));
    pango_layout_set_ellipsize(l, PANGO_ELLIPSIZE_END);
    int pw = 0, ph = 0;
    pango_layout_get_pixel_size(l, &pw, &ph);
    cairo_move_to(cr, x, cy - ph * 0.5);
    set_c(cr, c);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_text_r(cairo_t *cr, const char *txt, const char *fam,
                        PangoWeight wt, PangoStyle st, double sz,
                        int ls, double rx, double cy, Color c) {
    int pw = 0, ph = 0;
    PangoLayout *l = mk_layout(cr, txt, fam, wt, st, sz, ls, &pw, &ph);
    cairo_move_to(cr, rx - pw, cy - ph * 0.5);
    set_c(cr, c);
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_diamond(cairo_t *cr, double cx, double cy, double r, Color fill) {
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, M_PI * 0.25);
    rounded_rect(cr, -r, -r, r * 2.0, r * 2.0, r * 0.26);
    set_c(cr, fill);
    cairo_fill(cr);
    cairo_restore(cr);
}

struct LockJpgErr { struct jpeg_error_mgr pub; jmp_buf jb; };
static void lock_jpg_err(j_common_ptr cinfo) {
    longjmp(((struct LockJpgErr *)cinfo->err)->jb, 1);
}

static bool str_ends_jpg_ci(const char *s) {
    size_t n = strlen(s);
    return (n >= 4 && strcasecmp(s + n - 4, ".jpg") == 0) ||
           (n >= 5 && strcasecmp(s + n - 5, ".jpeg") == 0);
}

/* Fast DCT-downscaled JPEG decode (7020x4680 -> ~1755x1170 in ~35ms vs ~900ms stbi_load). */
static unsigned char *load_jpeg_fast_rgba(const char *path, int target_w, int target_h, int *ow, int *oh) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    struct jpeg_decompress_struct cinfo;
    struct LockJpgErr jerr;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = lock_jpg_err;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    int denom = 1;
    for (int d = 8; d >= 2; d /= 2) {
        if ((int)cinfo.image_width / d >= target_w && (int)cinfo.image_height / d >= target_h) {
            denom = d;
            break;
        }
    }
    cinfo.scale_num = 1;
    cinfo.scale_denom = (unsigned)denom;
    cinfo.out_color_space = JCS_RGB;
    cinfo.dct_method = JDCT_FASTEST;
    jpeg_start_decompress(&cinfo);

    int w = (int)cinfo.output_width, h = (int)cinfo.output_height;
    unsigned char *rgba = malloc((size_t)w * (size_t)h * 4);
    unsigned char *row = malloc((size_t)w * 3);
    if (!rgba || !row) {
        free(rgba); free(row);
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        int y = (int)cinfo.output_scanline;
        JSAMPROW rp = row;
        jpeg_read_scanlines(&cinfo, &rp, 1);
        unsigned char *dp = rgba + (size_t)y * (size_t)w * 4;
        for (int x = 0; x < w; x++) {
            dp[x * 4 + 0] = row[x * 3 + 0];
            dp[x * 4 + 1] = row[x * 3 + 1];
            dp[x * 4 + 2] = row[x * 3 + 2];
            dp[x * 4 + 3] = 255;
        }
    }
    free(row);
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    *ow = w; *oh = h;
    return rgba;
}

typedef struct {
    uint32_t magic;
    int32_t bw, bh;
    int64_t mtime_sec, fsize;
    uint32_t bg_rgb;
    char path[512];
} BgCacheHdr;

#define BG_CACHE_MAGIC 0x464C434Bu

static void bg_cache_file(char *out, size_t cap) {
    snprintf(out, cap, "/tmp/fioren-lock-bg-%u.raw", (unsigned)getuid());
}

static uint32_t theme_bg_u32(void) {
    uint32_t r = (uint32_t)(g_theme.bg.r * 255.0 + 0.5) & 0xFFu;
    uint32_t g = (uint32_t)(g_theme.bg.g * 255.0 + 0.5) & 0xFFu;
    uint32_t b = (uint32_t)(g_theme.bg.b * 255.0 + 0.5) & 0xFFu;
    return (r << 16) | (g << 8) | b;
}

/* Pre-bake wallpaper blur + vignette once per output size, cached in tmpfs (<1ms warm lock!). */
static cairo_surface_t *build_bg_surface(const char *wp_path, int W, int H) {
    cairo_surface_t *bg = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
    cairo_t *cr = cairo_create(bg);
    set_c(cr, g_theme.bg);
    cairo_paint(cr);

    int bw = W / 2, bh = H / 2;
    if (bw < 16) bw = 16;
    if (bh < 16) bh = 16;
    size_t pix_bytes = (size_t)bw * (size_t)bh * 4;

    struct stat wst;
    bool have_wp = (wp_path && wp_path[0] && stat(wp_path, &wst) == 0);
    uint32_t bg_u32 = theme_bg_u32();
    char cpath[128];
    bg_cache_file(cpath, sizeof(cpath));

    if (have_wp) {
        int fd = open(cpath, O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            BgCacheHdr hdr;
            if (read(fd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
                hdr.magic == BG_CACHE_MAGIC && hdr.bw == bw && hdr.bh == bh &&
                hdr.mtime_sec == (int64_t)wst.st_mtim.tv_sec &&
                hdr.fsize == (int64_t)wst.st_size &&
                hdr.bg_rgb == bg_u32 && strncmp(hdr.path, wp_path, sizeof(hdr.path)) == 0) {
                cairo_surface_t *small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, bw, bh);
                uint8_t *dst = cairo_image_surface_get_data(small);
                size_t got = 0;
                while (got < pix_bytes) {
                    ssize_t r = read(fd, dst + got, pix_bytes - got);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                close(fd);
                if (got == pix_bytes) {
                    cairo_surface_mark_dirty(small);
                    cairo_save(cr);
                    cairo_scale(cr, (double)W / bw, (double)H / bh);
                    cairo_set_source_surface(cr, small, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
                    cairo_paint(cr);
                    cairo_restore(cr);
                    cairo_surface_destroy(small);
                    cairo_destroy(cr);
                    cairo_surface_flush(bg);
                    return bg;
                }
                cairo_surface_destroy(small);
            } else {
                close(fd);
            }
        }
    }

    if (have_wp) {
        int iw = 0, ih = 0, ic = 0;
        bool from_stbi = false;
        unsigned char *raw = NULL;
        if (str_ends_jpg_ci(wp_path))
            raw = load_jpeg_fast_rgba(wp_path, bw, bh, &iw, &ih);
        if (!raw) {
            raw = stbi_load(wp_path, &iw, &ih, &ic, 4);
            from_stbi = (raw != NULL);
        }
        if (raw && iw > 0 && ih > 0) {
            uint8_t *bufA = calloc(pix_bytes, 1);
            uint8_t *bufB = calloc(pix_bytes, 1);
            if (bufA && bufB) {
                double src_ar = (double)iw / ih, dst_ar = (double)bw / bh;
                double sx0 = 0, sy0 = 0, sw = iw, sh = ih;
                if (src_ar > dst_ar) { sw = ih * dst_ar; sx0 = (iw - sw) * 0.5; }
                else { sh = iw / dst_ar; sy0 = (ih - sh) * 0.5; }
                for (int y = 0; y < bh; y++) {
                    int sy = (int)(sy0 + (y + 0.5) * sh / bh);
                    if (sy >= ih) sy = ih - 1;
                    for (int x = 0; x < bw; x++) {
                        int sx = (int)(sx0 + (x + 0.5) * sw / bw);
                        if (sx >= iw) sx = iw - 1;
                        const unsigned char *sp = raw + ((size_t)sy * iw + sx) * 4;
                        uint8_t *dp = bufA + ((size_t)y * bw + x) * 4;
                        dp[0] = sp[2]; dp[1] = sp[1]; dp[2] = sp[0]; dp[3] = 255;
                    }
                }
                for (int pass = 0; pass < 3; pass++) {
                    box_blur_h(bufA, bufB, bw, bh, 5);
                    box_blur_v(bufB, bufA, bw, bh, 5);
                }

                /* Bake alpha + vignette at half-res once, save raw to tmpfs for <1ms next locks! */
                cairo_surface_t *small = cairo_image_surface_create(CAIRO_FORMAT_RGB24, bw, bh);
                cairo_t *scr = cairo_create(small);
                set_c(scr, g_theme.bg);
                cairo_paint(scr);
                cairo_surface_t *wp = cairo_image_surface_create_for_data(
                    bufA, CAIRO_FORMAT_RGB24, bw, bh, bw * 4);
                cairo_set_source_surface(scr, wp, 0, 0);
                cairo_paint_with_alpha(scr, 0.72);
                cairo_surface_destroy(wp);

                cairo_pattern_t *vig = cairo_pattern_create_radial(
                    bw * 0.5, bh * 0.5, bh * 0.14, bw * 0.5, bh * 0.5, bw * 0.68);
                cairo_pattern_add_color_stop_rgba(vig, 0.0, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.24);
                cairo_pattern_add_color_stop_rgba(vig, 0.62, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.56);
                cairo_pattern_add_color_stop_rgba(vig, 1.0, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.86);
                cairo_set_source(scr, vig);
                cairo_paint(scr);
                cairo_pattern_destroy(vig);
                cairo_destroy(scr);
                cairo_surface_flush(small);

                cairo_save(cr);
                cairo_scale(cr, (double)W / bw, (double)H / bh);
                cairo_set_source_surface(cr, small, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
                cairo_paint(cr);
                cairo_restore(cr);

                char tmp_p[160];
                snprintf(tmp_p, sizeof(tmp_p), "%s.tmp.%d", cpath, (int)getpid());
                int out = open(tmp_p, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
                if (out >= 0) {
                    BgCacheHdr hdr;
                    memset(&hdr, 0, sizeof(hdr));
                    hdr.magic = BG_CACHE_MAGIC;
                    hdr.bw = bw; hdr.bh = bh;
                    hdr.mtime_sec = (int64_t)wst.st_mtim.tv_sec;
                    hdr.fsize = (int64_t)wst.st_size;
                    hdr.bg_rgb = bg_u32;
                    snprintf(hdr.path, sizeof(hdr.path), "%s", wp_path);
                    const uint8_t *sd = cairo_image_surface_get_data(small);
                    bool ok = (write(out, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr));
                    size_t sent = 0;
                    while (ok && sent < pix_bytes) {
                        ssize_t wr = write(out, sd + sent, pix_bytes - sent);
                        if (wr <= 0) { ok = false; break; }
                        sent += (size_t)wr;
                    }
                    close(out);
                    if (ok) rename(tmp_p, cpath);
                    else unlink(tmp_p);
                }
                cairo_surface_destroy(small);
                free(bufA);
                free(bufB);
                if (from_stbi) stbi_image_free(raw);
                else free(raw);
                cairo_destroy(cr);
                cairo_surface_flush(bg);
                return bg;
            }
            free(bufA);
            free(bufB);
            if (from_stbi) stbi_image_free(raw);
            else free(raw);
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(bg);
    return bg;
}

/* Pre-bake flat clock, date, divider lines, username, bottom track & hint */
static void rebuild_static_surface(OutputLock *ol) {
    int W = ol->w, H = ol->h;
    if (ol->static_surf) cairo_surface_destroy(ol->static_surf);
    ol->static_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t *cr = cairo_create(ol->static_surf);

    double sc = lock_scale(W, H);
    double vw = W / sc, vh = H / sc;
    double cx = vw * 0.5, cy = vh * 0.5;
    cairo_scale(cr, sc, sc);

    time_t tt = time(NULL);
    struct tm *tm = localtime(&tt);
    g_last_min = tm ? tm->tm_min : -1;
    char clock_s[16] = "00:00", date_s[64] = "";
    if (tm) {
        strftime(clock_s, sizeof(clock_s), "%I:%M", tm);
        strftime(date_s, sizeof(date_s), "%A  \u00b7  %d %B %Y", tm);
        for (char *p = date_s; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    }

    draw_text_c(cr, clock_s, g_theme.font_serif, PANGO_WEIGHT_NORMAL, PANGO_STYLE_ITALIC,
                148.0, 2000, cx, cy - 114.0, with_a(g_theme.fg, 0.96));
    draw_text_c(cr, date_s, g_theme.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                13.0, 3200, cx, cy - 22.0, with_a(g_theme.fg, 0.64));

    set_c(cr, with_a(g_theme.fg, 0.16));
    cairo_rectangle(cr, cx - 110.0, cy + 12.0, 94.0, 1.0);
    cairo_rectangle(cr, cx + 16.0, cy + 12.0, 94.0, 1.0);
    cairo_fill(cr);

    draw_text_c(cr, g_user, g_theme.font_serif, PANGO_WEIGHT_NORMAL, PANGO_STYLE_ITALIC,
                21.0, 800, cx, cy + 70.0, with_a(g_theme.fg, 0.88));

    char med_line[256];
    if (g_media[0])
        snprintf(med_line, sizeof(med_line), "%s   %s", g_media_playing ? "\U000f0387" : "\U000f03e4", g_media);
    else
        snprintf(med_line, sizeof(med_line), "\U000f0387   No media playing");
    draw_text_l_ellip(cr, med_line, g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                      11.0, 300, 34.0, vh - 30.0, vw * 0.48,
                      with_a(g_theme.fg, g_media[0] ? 0.56 : 0.46));

    draw_text_r(cr, "super+n media   \u00b7   enter unlock   \u00b7   esc clear", g_theme.font_main,
                PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 10.8, 400,
                vw - 34.0, vh - 30.0, with_a(g_theme.fg, 0.46));

    cairo_destroy(cr);
    cairo_surface_flush(ol->static_surf);
    ol->static_dirty = false;
}

/* Pre-bake top capsule status row (zero Pango per frame when collapsed!) */
static void rebuild_cap_surface(OutputLock *ol) {
    double sc = lock_scale(ol->w, ol->h);
    int cw = (int)ceil(CAP_W_CLOSED * sc) + 2;
    int ch = (int)ceil(CAP_H_CLOSED * sc) + 2;
    if (ol->cap_surf) cairo_surface_destroy(ol->cap_surf);
    ol->cap_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, cw, ch);
    cairo_t *cr = cairo_create(ol->cap_surf);
    cairo_scale(cr, sc, sc);

    char bat_s[32], tmp_s[32];
    if (g_bat_pct >= 0) snprintf(bat_s, sizeof(bat_s), "%s  %d%%", g_ac_online ? "\uf0e7" : "\uf241", g_bat_pct);
    else snprintf(bat_s, sizeof(bat_s), "\uf0e7  AC");
    if (g_temp_c >= 0) snprintf(tmp_s, sizeof(tmp_s), "%d\u00b0C", g_temp_c);
    else snprintf(tmp_s, sizeof(tmp_s), "--\u00b0C");

    double tcy = 17.0;
    draw_text_c(cr, g_host, g_theme.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                11.8, 1200, 36.0, tcy, with_a(g_theme.fg, 0.90));
    set_c(cr, with_a(g_theme.fg, 0.25));
    cairo_rectangle(cr, 68.0, tcy - 6.0, 1.0, 12.0);
    cairo_fill(cr);

    draw_text_c(cr, g_wifi_on ? "\U000f0928" : "\U000f092f", g_theme.font_main,
                PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 13.2, 0,
                92.0, tcy, with_a(g_theme.fg, g_wifi_on ? 0.84 : 0.40));
    draw_text_c(cr, tmp_s, g_theme.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                11.5, 0, 138.0, tcy, with_a(g_theme.fg, 0.74));
    set_c(cr, with_a(g_theme.fg, 0.25));
    cairo_rectangle(cr, 170.0, tcy - 6.0, 1.0, 12.0);
    cairo_fill(cr);

    draw_text_c(cr, bat_s, g_theme.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                11.8, 0, 216.0, tcy, with_a(g_theme.fg, 0.90));

    cairo_destroy(cr);
    cairo_surface_flush(ol->cap_surf);
    ol->cap_dirty = false;
}

static void draw_orbit_rings(cairo_t *cr, double cx, double cy, double r_main,
                             double phase, double err_t, double a) {
    Color base = mix_col(g_theme.fg, g_theme.err, err_t);
    Color sat  = mix_col(g_theme.accent, g_theme.err, err_t);

    cairo_save(cr);
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r_main, 0, 2.0 * M_PI);
    set_c(cr, with_a(sat, 0.05 * a));
    cairo_set_line_width(cr, 7.0);
    cairo_stroke(cr);

    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r_main, 0, 2.0 * M_PI);
    set_c(cr, with_a(base, (0.14 + 0.10 * err_t) * a));
    cairo_set_line_width(cr, 1.05);
    cairo_stroke(cr);

    /* Subtle tilted elliptical secondary orbit */
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, -0.21);
    cairo_scale(cr, 1.0, 0.50);
    cairo_new_path(cr);
    cairo_arc(cr, 0, 0, r_main * 1.12, 0, 2.0 * M_PI);
    set_c(cr, with_a(base, 0.08 * a));
    cairo_set_line_width(cr, 0.9);
    cairo_stroke(cr);
    double ang2 = -phase * 0.65 + 2.35;
    double sx2 = cos(ang2) * r_main * 1.12;
    double sy2 = sin(ang2) * r_main * 1.12;
    cairo_restore(cr);

    double cs = cos(-0.21), sn = sin(-0.21);
    double ex = cx + (sx2 * cs - (sy2 * 0.50) * sn);
    double ey = cy + (sx2 * sn + (sy2 * 0.50) * cs);
    cairo_new_path(cr);
    cairo_arc(cr, ex, ey, 6.0, 0, 2.0 * M_PI);
    set_c(cr, with_a(sat, 0.14 * a));
    cairo_fill(cr);
    cairo_new_path(cr);
    cairo_arc(cr, ex, ey, 2.4, 0, 2.0 * M_PI);
    set_c(cr, with_a(base, 0.72 * a));
    cairo_fill(cr);

    /* Primary diamond satellite + halo + trailing arc */
    double ang1 = phase - 0.85;
    double sx1 = cx + cos(ang1) * r_main;
    double sy1 = cy + sin(ang1) * r_main;
    cairo_new_path(cr);
    cairo_arc(cr, sx1, sy1, 10.5, 0, 2.0 * M_PI);
    set_c(cr, with_a(sat, 0.16 * a));
    cairo_fill(cr);
    draw_diamond(cr, sx1, sy1, 3.6, with_a(sat, 0.92 * a));

    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r_main, ang1 - 0.55, ang1);
    set_c(cr, with_a(sat, (0.36 + 0.16 * err_t) * a));
    cairo_set_line_width(cr, 1.35);
    cairo_stroke(cr);

    /* Opposite dot satellite */
    double ang3 = phase + M_PI - 0.85;
    cairo_new_path(cr);
    cairo_arc(cr, cx + cos(ang3) * r_main, cy + sin(ang3) * r_main, 2.1, 0, 2.0 * M_PI);
    set_c(cr, with_a(base, 0.42 * a));
    cairo_fill(cr);

    /* Inner hairline ring */
    cairo_new_path(cr);
    cairo_arc(cr, cx, cy, r_main - 26.0, 0, 2.0 * M_PI);
    set_c(cr, with_a(base, 0.055 * a));
    cairo_set_line_width(cr, 0.8);
    cairo_stroke(cr);

    cairo_restore(cr);
}

/* SHM double buffer management */
static void buf_release(void *data, struct wl_buffer *wl_buf) {
    (void)wl_buf;
    ShmBuf *b = data;
    b->busy = false;
}
static const struct wl_buffer_listener g_buf_listener = { .release = buf_release };

static void buf_destroy(ShmBuf *b) {
    if (b->buf) wl_buffer_destroy(b->buf);
    if (b->data && b->data != MAP_FAILED) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static ShmBuf *acquire_buf(OutputLock *ol) {
    int idx = -1;
    for (int i = 0; i < 2; i++) {
        if (!ol->bufs[i].busy) { idx = i; break; }
    }
    if (idx < 0) return NULL;
    ShmBuf *b = &ol->bufs[idx];
    if (b->buf && b->w == ol->w && b->h == ol->h) return b;
    buf_destroy(b);

    size_t stride = (size_t)ol->w * 4;
    size_t size = stride * (size_t)ol->h;
    int fd = memfd_create("fioren-lock", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return NULL; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return NULL; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    b->buf = wl_shm_pool_create_buffer(pool, 0, ol->w, ol->h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!b->buf) { munmap(data, size); return NULL; }
    wl_buffer_add_listener(b->buf, &g_buf_listener, b);
    b->data = data;
    b->size = size;
    b->w = ol->w;
    b->h = ol->h;
    ol->full_damage = 2;
    return b;
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t t) {
    (void)t;
    OutputLock *ol = data;
    wl_callback_destroy(cb);
    if (ol->frame_cb == cb) ol->frame_cb = NULL;
    if (fast_anim_active(now_sec())) g_dirty = true;
}
static const struct wl_callback_listener g_frame_cb_l = { .done = on_frame_done };

static void ensure_caches(OutputLock *ol) {
    if (!ol->bg_surf || ol->cache_w != ol->w || ol->cache_h != ol->h) {
        if (ol->bg_surf) cairo_surface_destroy(ol->bg_surf);
        ol->bg_surf = build_bg_surface(g_wp_path, ol->w, ol->h);
        ol->cache_w = ol->w;
        ol->cache_h = ol->h;
        ol->static_dirty = true;
        ol->cap_dirty = true;
        ol->full_damage = 2;
    }
    if (!ol->static_surf || ol->static_dirty)
        rebuild_static_surface(ol);
    if (!ol->cap_surf || ol->cap_dirty)
        rebuild_cap_surface(ol);
}

static void render_output(OutputLock *ol, bool need_cb) {
    if (!ol->configured || !ol->lock_surface || ol->w <= 0 || ol->h <= 0) return;
    ShmBuf *b = acquire_buf(ol);
    if (!b) return;

    ensure_caches(ol);

    double now = now_sec();
    if (g_first_frame_pending) {
        g_first_frame_pending = false;
        g_start_ts = now;
        g_caret_t0 = now;
        g_orbit_nudge_from = -0.22;
        g_orbit_nudge = -0.22;
        g_orbit_nudge_target = 0.0;
        g_orbit_nudge_ts = now;
    }
    update_anims(now);

    double in_e = ease_out_cubic((now - g_start_ts) / 0.38);
    double out_e = g_unlocking ? ease_in_out_cubic((now - g_unlock_ts) / 0.26) : 0.0;
    double ui_a = in_e * (1.0 - out_e);
    bool fading = (ui_a < 0.999);
    double ui_scale = (0.965 + 0.035 * in_e) * (1.0 + 0.030 * out_e);
    double ring_scale = (0.945 + 0.055 * in_e) * (1.0 + 0.045 * out_e);
    double phase = 0.15 + (now - g_start_ts) * ORBIT_OMEGA + g_orbit_nudge;

    double shake_x = 0.0;
    if (g_shake_ts > 0.0) {
        double dt = now - g_shake_ts;
        if (dt >= 0.0 && dt < 0.46)
            shake_x = sin(dt * 44.0) * 10.5 * exp(-dt * 6.5);
    }

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, ol->w, ol->h, ol->w * 4);
    cairo_t *cr = cairo_create(cs);

    int W = ol->w, H = ol->h;
    double sc = lock_scale(W, H);
    double vw = W / sc, vh = H / sc;
    double cx = vw * 0.5, cy = vh * 0.5;

    /* Always paint pre-baked backdrop immediately (no black flash on frame 1 or unlock) */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(cr, ol->bg_surf, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    cairo_save(cr);
    cairo_scale(cr, sc, sc);

    /* Smooth continuously rotating orbit ring centered at (cx, cy) (strictly behind text) */
    draw_orbit_rings(cr, cx, cy, ORBIT_R_MAIN * ring_scale, phase, g_err_anim, ui_a);
    cairo_restore(cr);

    /* Cached static text layer (clock, date, divider lines, username, bottom hints) */
    if (!fading) {
        cairo_set_source_surface(cr, ol->static_surf, 0, 0);
        cairo_paint(cr);
    } else {
        cairo_save(cr);
        cairo_translate(cr, W * 0.5, H * 0.5);
        cairo_scale(cr, ui_scale, ui_scale);
        cairo_translate(cr, -W * 0.5, -H * 0.5);
        cairo_set_source_surface(cr, ol->static_surf, 0, 0);
        cairo_paint_with_alpha(cr, ui_a);
        cairo_restore(cr);
    }

    cairo_save(cr);
    cairo_scale(cr, sc, sc);

    /* Dynamic center divider diamond & password capsule */
    cairo_save(cr);
    if (fading) {
        cairo_translate(cr, cx, cy);
        cairo_scale(cr, ui_scale, ui_scale);
        cairo_translate(cr, -cx, -cy);
    }
    draw_diamond(cr, cx, cy + 12.5, 4.2, with_a(mix_col(g_theme.accent, g_theme.err, g_err_anim), 0.88 * ui_a));

    double box_w = 340.0, box_h = 52.0;
    double box_x = cx - box_w * 0.5 + shake_x;
    double box_y = cy + 102.0;

    double glow_a = fmax(0.10 * g_focus_anim, 0.18 * g_err_anim);
    if (glow_a > 0.005) {
        Color gc = mix_col(g_theme.accent, g_theme.err, g_err_anim);
        rounded_rect(cr, box_x - 3.5, box_y - 3.5, box_w + 7.0, box_h + 7.0, 13.0);
        set_c(cr, with_a(gc, glow_a * ui_a));
        cairo_fill(cr);
    }

    rounded_rect(cr, box_x, box_y, box_w, box_h, 10.0);
    set_c(cr, with_a(g_theme.bg, 0.88 * ui_a));
    cairo_fill_preserve(cr);
    Color bcol = mix_col(
        mix_col(with_a(g_theme.fg, 0.18), with_a(g_theme.fg, 0.42), g_focus_anim),
        with_a(g_theme.err, 0.88),
        g_err_anim
    );
    bcol.a *= ui_a;
    set_c(cr, bcol);
    cairo_set_line_width(cr, 1.15 + 0.30 * fmax(g_focus_anim, g_err_anim));
    cairo_stroke(cr);

    double bcy = box_y + box_h * 0.5;
    Color lock_ic = mix_col(mix_col(g_theme.accent, g_theme.fg, g_focus_anim), g_theme.err, g_err_anim);
    draw_text_c(cr, "\uf023", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                13.5, 0, box_x + 28.0, bcy, with_a(lock_ic, 0.85 * ui_a));

    bool show_err_dots = (g_wrong || g_err_anim > 0.05) && g_pw_len == 0 && g_wrong_dots > 0;
    if (g_pw_len == 0 && !show_err_dots) {
        draw_text_c(cr, "Enter password", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                    12.5, 600, cx, bcy, with_a(g_theme.fg, 0.38 * ui_a));
    } else if (show_err_dots) {
        int show = g_wrong_dots > MAX_SHOW_DOTS ? MAX_SHOW_DOTS : g_wrong_dots;
        double gap = 22.0;
        double sx = cx + shake_x - (show - 1) * gap * 0.5;
        for (int i = 0; i < show; i++)
            draw_diamond(cr, sx + i * gap, bcy, 4.4, with_a(g_theme.err, 0.90 * g_err_anim * ui_a));
    } else {
        int n = count_utf8_cp(g_pw, g_pw_len);
        int show = n > MAX_SHOW_DOTS ? MAX_SHOW_DOTS : n;
        double gap = 22.0;
        double sx = cx + shake_x - (show - 1) * gap * 0.5 - 4.0;
        for (int i = 0; i < show; i++) {
            double p = spring_pop(now - g_bullet_ts[i]);
            draw_diamond(cr, sx + i * gap, bcy, 4.4 * p, with_a(g_theme.fg, 0.94 * ui_a));
        }
        double ca = 0.22 + 0.66 * (0.5 + 0.5 * cos((now - g_caret_t0) * 5.6));
        set_c(cr, with_a(g_theme.accent, ca * ui_a));
        cairo_rectangle(cr, sx + show * gap - 6.0, bcy - 9.0, 1.4, 18.0);
        cairo_fill(cr);
    }

    Color arr_ic = mix_col(g_theme.fg, g_theme.err, g_err_anim);
    draw_text_c(cr, "\uf061", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                12.5, 0, box_x + box_w - 26.0, bcy,
                with_a(arr_ic, (g_pw_len > 0 ? 0.78 : 0.32) * ui_a));

    if (g_err_anim > 0.02) {
        draw_text_c(cr, "Incorrect password", g_theme.font_main,
                    PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 11.4, 600,
                    cx, box_y + box_h + 24.0, with_a(g_theme.err, 0.94 * g_err_anim * ui_a));
    } else if (g_caps) {
        draw_text_c(cr, "Caps Lock is on", g_theme.font_main,
                    PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 10.8, 600,
                    cx, box_y + box_h + 24.0, with_a(g_theme.accent, 0.82 * ui_a));
    } else if (g_pw_len == 0) {
        draw_text_c(cr, "press any key to unlock", g_theme.font_main,
                    PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 10.6, 800,
                    cx, box_y + box_h + 24.0, with_a(g_theme.fg, 0.44 * ui_a));
    }
    cairo_restore(cr);

    /* Top floating status capsule (blits cached row + morphing media drawer) */
    {
        double cap_x, cap_y, cap_w, cap_h;
        cap_rect(cx, &cap_x, &cap_y, &cap_w, &cap_h);
        double ma = g_media_anim;

        rounded_rect(cr, cap_x, cap_y, cap_w, cap_h, 8.0 + 1.0 * ma);
        set_c(cr, with_a(g_theme.bg, (0.86 + 0.08 * ma) * ui_a));
        cairo_fill_preserve(cr);
        set_c(cr, with_a(g_theme.fg, (0.16 + 0.06 * ma) * ui_a));
        cairo_set_line_width(cr, 1.15);
        cairo_stroke(cr);

        double row_x = cx - CAP_W_CLOSED * 0.5;
        cairo_save(cr);
        cairo_translate(cr, row_x, cap_y);
        cairo_scale(cr, 1.0 / sc, 1.0 / sc);
        cairo_set_source_surface(cr, ol->cap_surf, 0, 0);
        cairo_paint_with_alpha(cr, ui_a);
        cairo_restore(cr);

        draw_text_c(cr, "\uf023", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                    11.5, 0, row_x + 266.0, cap_y + 17.0,
                    with_a(mix_col(g_theme.accent, g_theme.err, g_err_anim), 0.92 * ui_a));

        if (ma > 0.02) {
            double body_a = fmax(0.0, (ma - 0.18) / 0.82) * ui_a;
            if (body_a > 0.01) {
                cairo_save(cr);
                rounded_rect(cr, cap_x, cap_y, cap_w, cap_h, 9.0);
                cairo_clip(cr);

                set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                cairo_rectangle(cr, cap_x + 16.0, cap_y + 34.0, cap_w - 32.0, 1.0);
                cairo_fill(cr);

                double body_y = cap_y + 35.0;
                double body_h = cap_h - 35.0;
                double mbcy = body_y + body_h * 0.5;
                double bs = 44.0;
                double ix = cap_x + 16.0;
                double iy = mbcy - bs * 0.5;

                rounded_rect(cr, ix, iy, bs, bs, 7.0);
                set_c(cr, with_a(g_theme.fg, 0.14 * body_a));
                cairo_set_line_width(cr, 0.9);
                cairo_stroke(cr);
                draw_text_c(cr, "\U000f0387", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                            15.5, 0, ix + bs * 0.5, mbcy,
                            with_a(g_media_active ? g_theme.accent : g_theme.fg,
                                   (g_media_active ? 0.95 : 0.48) * body_a));

                double px_next = cap_x + cap_w - 28.0;
                double px_play = cap_x + cap_w - 60.0;
                double px_prev = cap_x + cap_w - 92.0;

                double tx = ix + bs + 13.0;
                double max_tw = (px_prev - 22.0) - tx;
                if (max_tw > 20.0) {
                    const char *art = (g_media_active && g_media_artist[0]) ? g_media_artist : "No Media";
                    char status_s[192];
                    if (g_media_active && g_media_title[0])
                        snprintf(status_s, sizeof(status_s), "%s  \u00b7  %s", g_media_title,
                                 g_media_playing ? "Playing" : "Paused");
                    else
                        snprintf(status_s, sizeof(status_s), "Idle");

                    draw_text_l_ellip(cr, art, g_theme.font_serif, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC,
                                      14.5, 200, tx, mbcy - 9.5, max_tw,
                                      with_a(g_theme.fg, (g_media_active ? 0.96 : 0.68) * body_a));
                    draw_text_l_ellip(cr, status_s, g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                      10.2, 100, tx, mbcy + 10.0, max_tw,
                                      with_a(g_theme.fg, 0.62 * body_a));
                }

                if (g_media_btn_hover == 0) {
                    cairo_new_path(cr);
                    cairo_arc(cr, px_prev, mbcy, 12.5, 0, 2.0 * M_PI);
                    set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                    cairo_fill(cr);
                }
                draw_text_c(cr, "\uf048", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                            11.5, 0, px_prev, mbcy, with_a(g_theme.fg, (g_media_btn_hover == 0 ? 0.98 : 0.80) * body_a));

                cairo_new_path(cr);
                cairo_arc(cr, px_play, mbcy, g_media_btn_hover == 1 ? 14.5 : 13.5, 0, 2.0 * M_PI);
                set_c(cr, with_a(g_theme.accent, (g_media_btn_hover == 1 ? 1.0 : 0.94) * body_a));
                cairo_fill(cr);
                draw_text_c(cr, g_media_playing ? "\uf04c" : "\uf04b", g_theme.font_main,
                            PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL, 10.5, 0,
                            g_media_playing ? px_play : px_play + 0.8, mbcy, with_a(g_theme.bg, body_a));

                if (g_media_btn_hover == 2) {
                    cairo_new_path(cr);
                    cairo_arc(cr, px_next, mbcy, 12.5, 0, 2.0 * M_PI);
                    set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                    cairo_fill(cr);
                }
                draw_text_c(cr, "\uf051", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                            11.5, 0, px_next, mbcy, with_a(g_theme.fg, (g_media_btn_hover == 2 ? 0.98 : 0.80) * body_a));

                cairo_restore(cr);
            }
        }
    }

    cairo_restore(cr);
    cairo_surface_flush(cs);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    b->busy = true;
    wl_surface_attach(ol->surface, b->buf, 0, 0);
    if (ol->full_damage > 0 || fading || g_media_anim > 0.01) {
        wl_surface_damage_buffer(ol->surface, 0, 0, ol->w, ol->h);
        if (ol->full_damage > 0) ol->full_damage--;
    } else {
        /* Damage only the orbit + password center box during steady-state rotation */
        int rx = (int)((cx - ORBIT_R_MAIN * 1.16) * sc) - 16;
        int ry = (int)((cy - ORBIT_R_MAIN * 1.04) * sc) - 16;
        int rw = (int)(ORBIT_R_MAIN * 2.32 * sc) + 32;
        int rh = (int)(ORBIT_R_MAIN * 2.08 * sc) + 32;
        if (rx < 0) rx = 0;
        if (ry < 0) ry = 0;
        if (rx + rw > ol->w) rw = ol->w - rx;
        if (ry + rh > ol->h) rh = ol->h - ry;
        wl_surface_damage_buffer(ol->surface, rx, ry, rw, rh);
        /* Also damage top lock icon when error animation transitions */
        if (g_err_anim > 0.01 || g_err_ts >= 0.0) {
            int cx0 = (int)((cx - CAP_W_OPEN * 0.5) * sc) - 8;
            int cy0 = (int)(CAP_Y * sc) - 4;
            wl_surface_damage_buffer(ol->surface, cx0, cy0,
                                     (int)(CAP_W_OPEN * sc) + 16, (int)(CAP_H_CLOSED * sc) + 12);
        }
    }

    if (need_cb && !ol->frame_cb) {
        ol->frame_cb = wl_surface_frame(ol->surface);
        wl_callback_add_listener(ol->frame_cb, &g_frame_cb_l, ol);
    }
    wl_surface_commit(ol->surface);
    g_last_orbit_draw = now;
}

static void render_all(void) {
    bool need_cb = fast_anim_active(now_sec());
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        if (!ol->configured || !ol->surface) continue;
        render_output(ol, need_cb);
    }
    wl_display_flush(g_dpy);
}

/* Password verification via setuid helper */
static bool verify_password(void) {
    if (g_pw_len == 0) return false;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[1]);
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);
        char *const args[] = { (char *)AUTH_HELPER_PATH, NULL };
        execv(AUTH_HELPER_PATH, args);
        _exit(127);
    }
    close(pfd[0]);
    (void)!write(pfd[1], g_pw, g_pw_len);
    (void)!write(pfd[1], "\n", 1);
    close(pfd[1]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) ;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static void clear_pw(void) {
    wipe_mem(g_pw, sizeof(g_pw));
    g_pw_len = 0;
    for (int i = 0; i < MAX_SHOW_DOTS; i++) g_bullet_ts[i] = -100.0;
}

static void pop_utf8(void) {
    while (g_pw_len > 0) {
        unsigned char c = (unsigned char)g_pw[--g_pw_len];
        g_pw[g_pw_len] = 0;
        if ((c & 0xC0) != 0x80) break;
    }
    int n = count_utf8_cp(g_pw, g_pw_len);
    if (n >= 0 && n < MAX_SHOW_DOTS) g_bullet_ts[n] = -100.0;
}

/* Wayland keyboard listener */
static void kb_keymap(void *data, struct wl_keyboard *kb, uint32_t fmt, int32_t fd, uint32_t size) {
    (void)data; (void)kb;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *s = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (s == MAP_FAILED) { close(fd); return; }
    struct xkb_keymap *km = xkb_keymap_new_from_string(g_xkb_ctx, s, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(s, size);
    close(fd);
    if (!km) return;
    struct xkb_state *st = xkb_state_new(km);
    if (!st) { xkb_keymap_unref(km); return; }
    if (g_xkb_st) xkb_state_unref(g_xkb_st);
    if (g_xkb_km) xkb_keymap_unref(g_xkb_km);
    g_xkb_km = km;
    g_xkb_st = st;
}

static void kb_enter(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *s, struct wl_array *keys) {
    (void)data; (void)kb; (void)serial; (void)s; (void)keys;
}
static void kb_leave(void *data, struct wl_keyboard *kb, uint32_t serial, struct wl_surface *s) {
    (void)data; (void)kb; (void)serial; (void)s;
}
static void kb_modifiers(void *data, struct wl_keyboard *kb, uint32_t serial,
                         uint32_t dep, uint32_t lat, uint32_t lck, uint32_t grp) {
    (void)data; (void)kb; (void)serial;
    if (!g_xkb_st) return;
    xkb_state_update_mask(g_xkb_st, dep, lat, lck, 0, 0, grp);
    bool new_caps = xkb_state_mod_name_is_active(g_xkb_st, XKB_MOD_NAME_CAPS, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_ctrl = xkb_state_mod_name_is_active(g_xkb_st, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_super = xkb_state_mod_name_is_active(g_xkb_st, XKB_MOD_NAME_LOGO, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_alt = xkb_state_mod_name_is_active(g_xkb_st, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (new_caps != g_caps) { g_caps = new_caps; g_dirty = true; }
}
static void kb_repeat_info(void *data, struct wl_keyboard *kb, int32_t rate, int32_t delay) {
    (void)data; (void)kb; (void)rate; (void)delay;
}

static void kb_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time_ms,
                   uint32_t key, uint32_t state) {
    (void)data; (void)kb; (void)serial; (void)time_ms;
    if (g_unlocking || state != WL_KEYBOARD_KEY_STATE_PRESSED || !g_xkb_st) return;

    uint32_t kc = key + 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_st, kc);
    g_caret_t0 = now_sec();

    /* Allow ONLY Super+N to toggle the top-bar music controller; swallow all other Super/Alt chords. */
    if (g_super && (sym == XKB_KEY_n || sym == XKB_KEY_N)) {
        g_media_pinned = !g_media_pinned;
        set_media_want(g_media_pinned || g_media_hover);
        return;
    }
    if (g_super || g_alt) return;

    if (sym == XKB_KEY_Escape || (g_ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U || sym == XKB_KEY_c || sym == XKB_KEY_C))) {
        clear_pw();
        g_wrong_dots = 0;
        set_err_state(false);
        sync_focus_state();
        g_dirty = true;
        return;
    }
    if (sym == XKB_KEY_BackSpace) {
        pop_utf8();
        g_wrong_dots = 0;
        set_err_state(false);
        sync_focus_state();
        g_dirty = true;
        return;
    }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        if (g_pw_len == 0) return;
        if (verify_password()) {
            clear_pw();
            g_wrong_dots = 0;
            g_exit_code = 0;
            g_unlocking = true;
            g_unlock_ts = now_sec();
            nudge_orbit(0.42);
            g_dirty = true;
        } else {
            int dots = count_utf8_cp(g_pw, g_pw_len);
            g_wrong_dots = dots > MAX_SHOW_DOTS ? MAX_SHOW_DOTS : dots;
            clear_pw();
            set_err_state(true);
            sync_focus_state();
        }
        return;
    }
    if (g_ctrl) return;

    char u8[16];
    int n = xkb_state_key_get_utf8(g_xkb_st, kc, u8, sizeof(u8));
    if (n > 0 && (unsigned char)u8[0] >= 0x20 && u8[0] != 0x7f) {
        if (g_pw_len + (size_t)n < sizeof(g_pw)) {
            int prev_cp = count_utf8_cp(g_pw, g_pw_len);
            memcpy(g_pw + g_pw_len, u8, (size_t)n);
            g_pw_len += (size_t)n;
            g_pw[g_pw_len] = 0;
            if (prev_cp < MAX_SHOW_DOTS) g_bullet_ts[prev_cp] = now_sec();
            g_wrong_dots = 0;
            set_err_state(false);
            sync_focus_state();
            nudge_orbit(0.028);
            g_dirty = true;
        }
        wipe_mem(u8, sizeof(u8));
    }
}

static const struct wl_keyboard_listener g_kb_l = {
    .keymap = kb_keymap,
    .enter = kb_enter,
    .leave = kb_leave,
    .key = kb_key,
    .modifiers = kb_modifiers,
    .repeat_info = kb_repeat_info,
};

/* Wayland pointer listener */
static void update_pointer_hover(void) {
    if (g_unlocking || !g_ptr_inside || g_last_w <= 0 || g_last_h <= 0) {
        if (g_media_hover || g_media_btn_hover != -1) {
            g_media_hover = false;
            g_media_btn_hover = -1;
            set_media_want(g_media_pinned);
            g_dirty = true;
        }
        return;
    }
    double sc = lock_scale(g_last_w, g_last_h);
    double vw = g_last_w / sc;
    double cx = vw * 0.5;
    double vx = g_ptr_x / sc;
    double vy = g_ptr_y / sc;

    double ox, oy, ow, oh;
    cap_rect(cx, &ox, &oy, &ow, &oh);
    bool hover = (vx >= ox - 10.0 && vx <= ox + ow + 10.0 && vy >= 0.0 && vy <= oy + oh + 10.0);
    int btn = (g_media_want || g_media_anim > 0.35) ? media_hit_button(vx, vy, vw) : -1;

    if (hover != g_media_hover) {
        g_media_hover = hover;
        set_media_want(g_media_pinned || g_media_hover);
    }
    if (btn != g_media_btn_hover) {
        g_media_btn_hover = btn;
        g_dirty = true;
    }
}

static void ptr_enter(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s,
                      wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)p; (void)serial; (void)s;
    g_ptr_inside = true;
    g_ptr_x = wl_fixed_to_double(sx);
    g_ptr_y = wl_fixed_to_double(sy);
    update_pointer_hover();
}
static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)data; (void)p; (void)serial; (void)s;
    g_ptr_inside = false;
    update_pointer_hover();
}
static void ptr_motion(void *data, struct wl_pointer *p, uint32_t time_ms,
                       wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)p; (void)time_ms;
    g_ptr_inside = true;
    g_ptr_x = wl_fixed_to_double(sx);
    g_ptr_y = wl_fixed_to_double(sy);
    update_pointer_hover();
}
static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time_ms,
                       uint32_t button, uint32_t state) {
    (void)data; (void)p; (void)serial; (void)time_ms;
    if (g_unlocking || state != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
    if (!(g_media_want || g_media_anim > 0.35)) return;
    double sc = lock_scale(g_last_w, g_last_h);
    int btn = media_hit_button(g_ptr_x / sc, g_ptr_y / sc, g_last_w / sc);
    if (btn == 0) spawn_playerctl("previous");
    else if (btn == 1) spawn_playerctl("play-pause");
    else if (btn == 2) spawn_playerctl("next");
    else return;
    g_media_recheck_ts = now_sec() + 0.14;
    nudge_orbit(btn == 0 ? -0.09 : 0.09);
    g_dirty = true;
}
static void ptr_axis(void *data, struct wl_pointer *p, uint32_t time_ms, uint32_t axis, wl_fixed_t val) {
    (void)data; (void)p; (void)time_ms; (void)axis; (void)val;
}
static void ptr_frame(void *data, struct wl_pointer *p) { (void)data; (void)p; }
static void ptr_axis_src(void *data, struct wl_pointer *p, uint32_t src) { (void)data; (void)p; (void)src; }
static void ptr_axis_stop(void *data, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)data; (void)p; (void)t; (void)a; }
static void ptr_axis_disc(void *data, struct wl_pointer *p, uint32_t a, int32_t d) { (void)data; (void)p; (void)a; (void)d; }

static const struct wl_pointer_listener g_ptr_l = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_disc,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_kb) {
        g_kb = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_kb, &g_kb_l, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_kb) {
        wl_keyboard_destroy(g_kb);
        g_kb = NULL;
    }
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_ptr) {
        g_ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_ptr, &g_ptr_l, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_ptr) {
        wl_pointer_destroy(g_ptr);
        g_ptr = NULL;
    }
}
static void seat_name(void *data, struct wl_seat *seat, const char *name) {
    (void)data; (void)seat; (void)name;
}
static const struct wl_seat_listener g_seat_l = {
    .capabilities = seat_caps,
    .name = seat_name,
};

/* Session lock surface listener */
static void ls_configure(void *data, struct ext_session_lock_surface_v1 *ls,
                         uint32_t serial, uint32_t width, uint32_t height) {
    OutputLock *ol = data;
    ext_session_lock_surface_v1_ack_configure(ls, serial);
    ol->w = (int)width;
    ol->h = (int)height;
    if (ol->w > 0 && ol->h > 0) {
        g_last_w = ol->w;
        g_last_h = ol->h;
    }
    ol->configured = true;
    ol->full_damage = 2;
    g_dirty = true;
}
static const struct ext_session_lock_surface_v1_listener g_ls_l = {
    .configure = ls_configure,
};

static void output_lock_create_surface(OutputLock *ol) {
    if (!g_lock || !g_comp || ol->lock_surface) return;
    ol->surface = wl_compositor_create_surface(g_comp);
    ol->lock_surface = ext_session_lock_v1_get_lock_surface(g_lock, ol->surface, ol->output);
    ext_session_lock_surface_v1_add_listener(ol->lock_surface, &g_ls_l, ol);
}

static void output_lock_destroy(OutputLock *ol) {
    if (ol->frame_cb) wl_callback_destroy(ol->frame_cb);
    buf_destroy(&ol->bufs[0]);
    buf_destroy(&ol->bufs[1]);
    if (ol->bg_surf) cairo_surface_destroy(ol->bg_surf);
    if (ol->static_surf) cairo_surface_destroy(ol->static_surf);
    if (ol->cap_surf) cairo_surface_destroy(ol->cap_surf);
    if (ol->lock_surface) ext_session_lock_surface_v1_destroy(ol->lock_surface);
    if (ol->surface) wl_surface_destroy(ol->surface);
    if (ol->output) wl_output_destroy(ol->output);
    wl_list_remove(&ol->link);
    free(ol);
}

static void lock_locked(void *data, struct ext_session_lock_v1 *lock) {
    (void)data; (void)lock;
    g_locked = true;
}
static void lock_finished(void *data, struct ext_session_lock_v1 *lock) {
    (void)data; (void)lock;
    g_running = false;
    g_exit_code = 1;
}
static const struct ext_session_lock_v1_listener g_lock_l = {
    .locked = lock_locked,
    .finished = lock_finished,
};

static void out_geometry(void *data, struct wl_output *o, int32_t x, int32_t y,
                         int32_t pw, int32_t ph, int32_t sp, const char *make,
                         const char *model, int32_t tr) {
    (void)data; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)sp; (void)make; (void)model; (void)tr;
}
static void out_mode(void *data, struct wl_output *o, uint32_t flags,
                     int32_t w, int32_t h, int32_t refresh) {
    (void)o; (void)refresh;
    OutputLock *ol = data;
    if ((flags & WL_OUTPUT_MODE_CURRENT) && w > 0 && h > 0 && !ol->configured) {
        ol->w = w;
        ol->h = h;
    }
}
static void out_done(void *data, struct wl_output *o) { (void)data; (void)o; }
static void out_scale(void *data, struct wl_output *o, int32_t f) { (void)data; (void)o; (void)f; }
static void out_name(void *data, struct wl_output *o, const char *n) { (void)data; (void)o; (void)n; }
static void out_desc(void *data, struct wl_output *o, const char *d) { (void)data; (void)o; (void)d; }
static const struct wl_output_listener g_out_l = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
    .name = out_name,
    .description = out_desc,
};

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    (void)data;
    if (!strcmp(iface, wl_compositor_interface.name)) {
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(g_seat, &g_seat_l, NULL);
    } else if (!strcmp(iface, ext_session_lock_manager_v1_interface.name)) {
        g_lock_mgr = wl_registry_bind(reg, name, &ext_session_lock_manager_v1_interface, 1);
    } else if (!strcmp(iface, wl_output_interface.name)) {
        OutputLock *ol = calloc(1, sizeof(*ol));
        if (!ol) return;
        ol->name = name;
        ol->output = wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
        wl_output_add_listener(ol->output, &g_out_l, ol);
        wl_list_insert(&g_outputs, &ol->link);
        if (g_lock) output_lock_create_surface(ol);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg;
    OutputLock *ol, *tmp;
    wl_list_for_each_safe(ol, tmp, &g_outputs, link) {
        if (ol->name == name) output_lock_destroy(ol);
    }
}
static const struct wl_registry_listener g_reg_l = {
    .global = reg_global,
    .global_remove = reg_remove,
};

int main(void) {
    signal(SIGPIPE, SIG_IGN);
    wl_list_init(&g_outputs);
    for (int i = 0; i < MAX_SHOW_DOTS; i++) g_bullet_ts[i] = -100.0;

    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_name && pw->pw_name[0])
        snprintf(g_user, sizeof(g_user), "%s", pw->pw_name);
    if (gethostname(g_host, sizeof(g_host)) == 0) {
        g_host[sizeof(g_host) - 1] = 0;
        for (char *p = g_host; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    }

    load_theme();
    load_wallpaper_path();
    refresh_sys_info(true);

    g_xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) {
        fprintf(stderr, "fioren-lock: cannot connect to Wayland display\n");
        return 1;
    }
    g_reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(g_reg, &g_reg_l, NULL);
    wl_display_roundtrip(g_dpy);

    if (!g_comp || !g_shm || !g_seat || !g_lock_mgr) {
        fprintf(stderr, "fioren-lock: compositor missing required Wayland interfaces (ext-session-lock-v1)\n");
        return 1;
    }

    /* Fetch wl_output current modes and pre-bake backdrop/text/SHM caches BEFORE locking
     * so locked_bg never flashes black while decoding and blurring the wallpaper. */
    wl_display_roundtrip(g_dpy);
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        if (ol->w <= 0 || ol->h <= 0) {
            ol->w = g_last_w;
            ol->h = g_last_h;
        }
        ensure_caches(ol);
        (void)acquire_buf(ol);
    }

    g_start_ts = now_sec();
    g_caret_t0 = g_start_ts;
    g_orbit_nudge_from = -0.22;
    g_orbit_nudge = -0.22;
    g_orbit_nudge_target = 0.0;
    g_orbit_nudge_ts = g_start_ts;
    g_first_frame_pending = true;

    g_lock = ext_session_lock_manager_v1_lock(g_lock_mgr);
    ext_session_lock_v1_add_listener(g_lock, &g_lock_l, NULL);

    wl_list_for_each(ol, &g_outputs, link)
        output_lock_create_surface(ol);

    wl_display_roundtrip(g_dpy);
    if (g_dirty) { g_dirty = false; render_all(); }
    /* Defer playerctl popen until after frame 1 is committed so lock appears instantaneously. */
    g_media_recheck_ts = now_sec() + 0.05;

    int wfd = wl_display_get_fd(g_dpy);
    while (g_running) {
        double now = now_sec();
        if (g_unlocking && now - g_unlock_ts >= 0.26) {
            g_running = false;
            break;
        }
        if (g_wrong && now - g_wrong_ts >= 2.6)
            set_err_state(false);
        if (g_media_recheck_ts > 0.0 && now >= g_media_recheck_ts) {
            g_media_recheck_ts = -100.0;
            refresh_media();
            g_dirty = true;
        } else if (g_media_want && now - g_media_poll_ts >= 2.0) {
            refresh_media();
            g_dirty = true;
        }
        time_t tt = time(NULL);
        struct tm *tm = localtime(&tt);
        if (tm && tm->tm_min != g_last_min) {
            refresh_sys_info(false);
            mark_all_static_dirty();
            g_dirty = true;
        }

        bool any_cb = false;
        wl_list_for_each(ol, &g_outputs, link)
            if (ol->frame_cb) any_cb = true;

        bool fast = fast_anim_active(now);
        if (!fast && now - g_last_orbit_draw >= ORBIT_IDLE_DT)
            g_dirty = true;

        if (g_dirty && (!fast || !any_cb)) {
            g_dirty = false;
            render_all();
            any_cb = false;
            wl_list_for_each(ol, &g_outputs, link)
                if (ol->frame_cb) any_cb = true;
        }

        /* Clean event/vsync sleep — NEVER busy-polls! */
        int poll_ms = 500;
        if (fast && any_cb) {
            poll_ms = 250; /* compositor frame callback wakes us at exact vsync */
        } else if (fast) {
            poll_ms = 16;
        } else {
            double rem_orb = ORBIT_IDLE_DT - (now - g_last_orbit_draw);
            poll_ms = rem_orb > 0.002 ? (int)(rem_orb * 1000.0) + 1 : 2;
        }
        if (g_unlocking) {
            int rem = (int)((0.26 - (now - g_unlock_ts)) * 1000.0) + 2;
            if (rem < 1) rem = 1;
            if (rem < poll_ms) poll_ms = rem;
        }
        if (g_wrong) {
            int rem = (int)((2.6 - (now - g_wrong_ts)) * 1000.0) + 10;
            if (rem < 10) rem = 10;
            if (rem < poll_ms) poll_ms = rem;
        }
        if (g_media_recheck_ts > 0.0) {
            int rem = (int)((g_media_recheck_ts - now) * 1000.0) + 10;
            if (rem < 15) rem = 15;
            if (rem < poll_ms) poll_ms = rem;
        } else if (g_media_want) {
            int rem = (int)((2.0 - (now - g_media_poll_ts)) * 1000.0) + 15;
            if (rem < 100) rem = 100;
            if (rem < poll_ms) poll_ms = rem;
        }

        while (wl_display_prepare_read(g_dpy) != 0)
            wl_display_dispatch_pending(g_dpy);
        wl_display_flush(g_dpy);
        struct pollfd pfd = { .fd = wfd, .events = POLLIN };
        int pr = poll(&pfd, 1, poll_ms);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            wl_display_read_events(g_dpy);
            wl_display_dispatch_pending(g_dpy);
        } else {
            wl_display_cancel_read(g_dpy);
            if (pr < 0 && errno != EINTR) break;
        }
    }

    clear_pw();
    if (g_exit_code == 0 && g_lock && g_locked) {
        ext_session_lock_v1_unlock_and_destroy(g_lock);
        g_lock = NULL;
        wl_display_roundtrip(g_dpy);
    } else if (g_lock) {
        ext_session_lock_v1_destroy(g_lock);
        g_lock = NULL;
    }

    OutputLock *tmp;
    wl_list_for_each_safe(ol, tmp, &g_outputs, link)
        output_lock_destroy(ol);
    if (g_kb) wl_keyboard_destroy(g_kb);
    if (g_ptr) wl_pointer_destroy(g_ptr);
    if (g_seat) wl_seat_destroy(g_seat);
    if (g_lock_mgr) ext_session_lock_manager_v1_destroy(g_lock_mgr);
    if (g_shm) wl_shm_destroy(g_shm);
    if (g_comp) wl_compositor_destroy(g_comp);
    if (g_reg) wl_registry_destroy(g_reg);
    if (g_dpy) wl_display_disconnect(g_dpy);
    if (g_xkb_st) xkb_state_unref(g_xkb_st);
    if (g_xkb_km) xkb_keymap_unref(g_xkb_km);
    if (g_xkb_ctx) xkb_context_unref(g_xkb_ctx);
    return g_exit_code;
}

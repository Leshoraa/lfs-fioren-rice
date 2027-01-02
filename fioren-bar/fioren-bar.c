#define _GNU_SOURCE
#include <alsa/asoundlib.h>
#include <cairo/cairo.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input-event-codes.h>
#ifdef __GLIBC__
#include <malloc.h>
#endif
#include <math.h>
#include <pango/pangocairo.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "proto.h"
#include "fioren_http.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"

#define MAX_TAGS 26
#define MAX_HITS 128
#define CAVA_BARS 9

typedef struct {
    double r, g, b, a;
} Color;

typedef struct {
    Color bg;          /* @background (#0B0B0C) alpha 0.85 */
    Color fg;          /* @foreground (#DBDCDE) */
    Color fg_clock;    /* alpha(@foreground, 0.62) */
    Color fg_ws_idle;  /* alpha(@foreground, 0.45) */
    Color fg_ws_occ;   /* alpha(@foreground, 0.85) */
    Color color0;      /* @color0 (#0B0B0C) */
    Color color1;      /* @color1 (#8F9092) */
    Color color12;     /* @color12 (#959798) */
    Color secondary;   /* @secondary (#8C8D8F) */
    Color border;      /* alpha(mix(@color1, #000000, 0.68), 0.85) */
} Palette;

typedef enum {
    HIT_NONE = 0,
    HIT_CLOCK,
    HIT_WS,
    HIT_SOUND,
    HIT_MIC,
    HIT_MEDIA,
    HIT_MEDIA_SEEK,
    HIT_MEDIA_CARD,
    HIT_NET,
    HIT_BAT,
    HIT_BAT_DRAWER,
    HIT_BL,
    HIT_PROFILE,
    HIT_LN_APPS,
    HIT_LN_RUN,
    HIT_LN_WALLS,
    HIT_LN_CLIP,
    HIT_LN_ROW,
    HIT_WP_CARD,
    HIT_CLIP_CARD,
    HIT_CLIP_PIN,
    HIT_CLIP_DEL,
    HIT_CLIP_CLEAR,
    HIT_CLIP_FILTER,
    HIT_CLIP_COPY,
    HIT_CLIP_BACK,
    HIT_CC_WIFI,
    HIT_CC_BT,
    HIT_CC_DND,
    HIT_CC_BOOST,
    HIT_CC_CHARGE,
    HIT_CC_MODE3D,
    HIT_CC_PROFILE,
    HIT_CC_SLIDER,
    HIT_CC_MEDIA_PREV,
    HIT_CC_MEDIA_TOGGLE,
    HIT_CC_MEDIA_NEXT,
    HIT_CC_NT_CLEAR,
    HIT_CC_NT_CLEAR_APP,
    HIT_CC_NT_GROUP,
    HIT_CC_NT_COLLAPSE,
    HIT_CC_NT_BODY_TOGGLE,
    HIT_CC_NT_DEL,
    HIT_PWR_CARD,
    HIT_PWR_CANCEL,
    HIT_PWR_CONFIRM,
    HIT_TOAST,
    HIT_REC,
    HIT_WF_BACK,
    HIT_WF_REFRESH,
    HIT_WF_RADIO,
    HIT_WF_ROW,
    HIT_WF_SAVED_ROW,
    HIT_WF_ACT,
    HIT_WF_FIELD,
    HIT_WF_EYE,
    HIT_WF_ADV,
    HIT_WF_OPT,
    HIT_WF_TOGGLE,
    HIT_WF_PORTAL_OPEN,
    HIT_WF_PORTAL_CHECK,
    HIT_WF_ERR_ACT,
} HitKind;

typedef struct {
    double x, y, w, h;
    HitKind kind;
    int arg;
} HitBox;

typedef struct {
    bool active;
    bool urgent;
    int windows;
} TagInfo;

typedef struct {
    int type;       /* 0=none, 1=wifi, 2=eth */
    int pct;        /* 0..100 for wifi (icon tier only) */
    uint64_t rx_prev, tx_prev;
    double speed_ts;
    char ifname[64];
    char speed[48]; /* " 12K  48K" (matches Arch network#speed, NO %) */
} NetState;

typedef struct {
    bool muted;
    int vol;        /* 0..100 if available, -1 if no audio backend */
    bool mic_present;
    bool mic_muted;
    int mic_vol;    /* 0..100 if available, -1 if no capture control */
} SoundState;

typedef struct {
    bool active;    /* Playing, or Paused with MANUAL_PAUSE_FILE */
    bool playing;
    bool paused;
    char status[24];
    char artist[96];
    char title[128];
    char full_artist[128];
    char full_title[192];
    char art_url[512];
    int64_t length_us;
} MediaState;

typedef struct {
    bool present;
    int cap;
    char status[24];
    char dir[320];
} BatState;

typedef struct {
    bool present;
    int pct;
    long max_raw;
    char dir[320];
} BacklightState;

typedef struct {
    bool present;
    int temp_c;
    char path[320];
} TempState;

typedef struct {
    bool present;
    char name[32];  /* quiet / balanced / performance / power */
    char path[160];
} ProfileState;

#define PROFILE_STATE_FILE "/etc/fioren-power-profile"

typedef struct {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h;
} ShmBuf;

static volatile sig_atomic_t g_running = 1;
static volatile sig_atomic_t g_reload = 0;
static volatile sig_atomic_t g_toggle_launcher = 0;
static volatile sig_atomic_t g_toggle_walls = 0;
static volatile sig_atomic_t g_toggle_clip = 0;
static volatile sig_atomic_t g_toggle_control = 0;
static volatile sig_atomic_t g_toggle_power = 0;
static volatile sig_atomic_t g_open_power = 0;
static volatile sig_atomic_t g_rec_check = 0;
static volatile sig_atomic_t g_bl_check = 0;
static volatile sig_atomic_t g_vol_check = 0;
static volatile sig_atomic_t g_mic_check = 0;

typedef struct {
    bool active;
    pid_t pid;
    int64_t start_wall_ms;
    int elapsed_sec;
} RecState;
static RecState g_rec = {0};
static bool g_cc_3d_mode = true;
static char g_ipc_wp_path[384] = "";
static char g_pal_ipc_cmd[256] = "";
static bool g_wp_restored_once = false;

static Palette g_pal;
static uint64_t g_pal_gen = 1;
static void panel_cache_free(void);

static inline void bar_trim_heap(void) {
#ifdef __GLIBC__
    malloc_trim(0);
#endif
}

/* Wayland state */
static struct wl_display *g_dpy = NULL;
static struct wl_registry *g_reg = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct wl_seat *g_seat = NULL;
static uint32_t g_seat_ver = 0;
static struct wl_pointer *g_ptr = NULL;
static struct zwlr_layer_shell_v1 *g_layer_shell = NULL;
static uint32_t g_layer_shell_ver = 0;
static struct wp_viewporter *g_viewporter = NULL;
static struct wp_viewport *g_viewport = NULL;
static struct wp_fractional_scale_manager_v1 *g_frac_mgr = NULL;
static struct wp_fractional_scale_v1 *g_frac_obj = NULL;
static struct wl_surface *g_surface = NULL;
static struct zwlr_layer_surface_v1 *g_layer = NULL;
static bool g_layer_overlay = false;
static bool g_configured = false;
static bool g_layer_need_recreate = false;
static double g_layer_recreate_at = 0.0;
static int g_cur_w = 0, g_cur_h = 0;
static int g_excl_h = 0;
static int g_output_scale = 1;
static double g_frac_scale = 0.0;

/* Animation scalar helpers (durations loaded from /etc/fioren-bar/config.conf) */

typedef struct {
    double cur, from, to, t0, dur;
    bool anim;
} AnimScalar;

static AnimScalar g_ws_act[MAX_TAGS];
static AnimScalar g_ws_hov[MAX_TAGS];
static AnimScalar g_snd_anim = {0};
static AnimScalar g_net_anim = {0};
static AnimScalar g_bat_anim = {0};
static AnimScalar g_rec_anim = {0};
static AnimScalar g_media_card_anim = {0};
static AnimScalar g_media_seek_anim = {0};

static double anim_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void anim_set_target_dur(AnimScalar *a, double target, double dur) {
    if (fabs(a->to - target) < 1e-4 && (a->anim || fabs(a->cur - target) < 1e-4))
        return;
    a->from = a->cur;
    a->to = target;
    a->dur = dur;
    a->t0 = anim_now_sec();
    a->anim = true;
}

static double ease_out_cubic(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    double inv = 1.0 - t;
    return 1.0 - inv * inv * inv;
}

static double ease_in_out_quad(double t) {
    if (t <= 0.0) return 0.0;
    if (t >= 1.0) return 1.0;
    return (t < 0.5) ? (2.0 * t * t) : (1.0 - 2.0 * (1.0 - t) * (1.0 - t));
}

static bool anim_tick_ease(AnimScalar *a, bool in_out_close) {
    if (!a->anim) return false;
    double dur = a->dur > 0.001 ? a->dur : 0.22;
    double p = (anim_now_sec() - a->t0) / dur;
    if (p >= 1.0) {
        a->cur = a->to;
        a->anim = false;
        return true;
    }
    if (p < 0.0) p = 0.0;
    double e = (in_out_close && a->to < a->from) ? ease_in_out_quad(p) : ease_out_cubic(p);
    a->cur = a->from + (a->to - a->from) * e;
    return true;
}

static bool anim_tick(AnimScalar *a) {
    return anim_tick_ease(a, false);
}

static Color lerp_color(Color a, Color b, double t) {
    if (t < 0.0) t = 0.0;
    if (t > 1.0) t = 1.0;
    return (Color){ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                    a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}

static bool ui_anims_active(void) {
    if (g_snd_anim.anim || g_net_anim.anim || g_bat_anim.anim || g_rec_anim.anim ||
        g_media_card_anim.anim || g_media_seek_anim.anim) return true;
    for (int i = 0; i < MAX_TAGS; i++)
        if (g_ws_act[i].anim || g_ws_hov[i].anim) return true;
    return false;
}

static bool ui_anims_tick(void) {
    bool ch = false;
    ch |= anim_tick(&g_snd_anim);
    ch |= anim_tick(&g_net_anim);
    ch |= anim_tick(&g_bat_anim);
    ch |= anim_tick(&g_rec_anim);
    ch |= anim_tick_ease(&g_media_card_anim, true);
    ch |= anim_tick(&g_media_seek_anim);
    for (int i = 0; i < MAX_TAGS; i++) {
        ch |= anim_tick(&g_ws_act[i]);
        ch |= anim_tick(&g_ws_hov[i]);
    }
    return ch;
}
static uint32_t g_ptr_serial = 0;
static double g_ptr_x = -1, g_ptr_y = -1;
static int g_ws_hover = -1;
static bool g_sound_hover = false;
static bool g_net_hover = false;
static bool g_bat_hover = false;
static double g_scroll_acc_vol = 0.0;
static double g_scroll_acc_mic = 0.0;
static double g_scroll_acc_bl = 0.0;
static double g_scroll_acc_wp = 0.0;
static double g_scroll_acc_clip = 0.0;
static bool g_clock_alt = false;
static _Atomic bool g_dirty = true;

/* Forward declarations for notify.h (included after g_frac_listener) */
static void osd_show_volume(int vol, bool muted);
static void osd_show_mic(int vol, bool muted);
static void osd_show_brightness(int pct);
static void osd_show_profile(const char *prof);
static bool nt_is_toast_surface(struct wl_surface *surf);
static void nt_set_ptr_surface(struct wl_surface *surf, double x, double y);
static void nt_clear_ptr_surface(struct wl_surface *surf);
static bool nt_ptr_is_toast(void);
static void nt_toast_motion(double x, double y);
static void nt_toast_click_cur(void);
static void nt_apply_config_geom(void);
static void nt_remove_toast_at(int idx, uint32_t reason);
static void nt_click_toast_at(int idx);
static bool nt_has_critical_toast(void);
static void nt_dock_measure_rows(cairo_t *cr, int compact_w, int *out_w, int *out_h,
                                 double *out_osd_h, double card_h[8]);
static void nt_dock_sync_geom(int compact_w, int target_w, int target_h, bool update_state,
                              double *out_bar_w, double *out_bar_h, double *out_alpha);
static void nt_dock_draw(cairo_t *cr, double x, double y, double w, double a,
                         double osd_h, const double card_h[8]);
static bool nt_dock_needs_frame(void);
static bool nt_dock_geom_animating(void);
static void nt_dock_canvas_bounds(double cur_w, double cur_h, int *out_w, int *out_h);
static double nt_dock_last_open_h(void);
static bool nt_dock_has_ghost(void);
static bool nt_dock_has_active_content(void);
static void nt_dock_set_blend_alpha(double a);
static void nt_dock_clear_blend(void);
static void nt_dock_handoff_from_panel(double cur_w, double cur_ext_h,
                                       double target_w, double target_h, double start_a);
static void cc_refresh_state(bool force);
static void cc_mcache_invalidate(void);
static int cc_split_poll_ms(void);

/* Wayland VSync frame callback for smooth animations & drain bar */
static struct wl_callback *g_frame_cb = NULL;
static double g_last_render_ts = 0.0;

/* Progressive IPC */
static int g_ipc_fd = -1;
static char g_ipc_buf[16384];
static size_t g_ipc_len = 0;
static double g_ipc_retry_at = 0.0;

/* Bar data */
static TagInfo g_tags[MAX_TAGS];
static int g_num_tags = 5;
static SoundState g_sound = { .muted = false, .vol = -1, .mic_present = false, .mic_muted = false, .mic_vol = -1 };
static MediaState g_media;
static bool g_media_hover = false;
static double g_media_hover_leave_ts = 0.0;
static bool g_media_card_want = false;
static bool g_media_seek_hover = false;
static bool g_media_seek_dragging = false;
static double g_media_seek_x = 0.0;
static double g_media_seek_w = 100.0;
static double g_media_seek_hov_x = 0.0;
static double g_media_seek_last_x = 0.0;
static double g_media_pos_sec = 0.0;
static double g_media_pos_ts = 0.0;
#define MEDIA_CARD_W 432.0
#define MEDIA_CARD_H 104.0
static cairo_surface_t *g_media_art_surf = NULL;
static char g_media_art_loaded_url[512] = "";
static time_t g_media_art_mtime = 0;
static pid_t g_media_art_pid = -1;
static double g_media_art_start_ts = 0.0;
static char g_media_art_fetch_url[512] = "";
static char g_media_art_failed_url[512] = "";
static int g_cava_bars[CAVA_BARS];
static bool g_cava_live = false;
static bool g_cava_show = false; /* true when live stream active or manual-pause flat bars */
static int g_has_cava = -1;      /* cached $PATH lookup: -1=unknown, 0=no, 1=yes */
static int g_pctl_fd = -1;
static pid_t g_pctl_pid = -1;
static char g_pctl_buf[2048];
static size_t g_pctl_len = 0;
static double g_pctl_retry_at = 0.0;
static int g_cava_fd = -1;
static pid_t g_cava_pid = -1;
static char g_cava_conf[128] = "";
static char g_cava_buf[512];
static size_t g_cava_len = 0;
static double g_cava_retry_at = 0.0;
static NetState g_net;
static BatState g_bat;
static BacklightState g_bl;
static TempState g_temp;
static ProfileState g_prof;
static char g_weather[32] = "";
static double g_weather_next = 0.0;
static HitBox g_hits[MAX_HITS];
static int g_nhits = 0;

static void on_sig(int sig) {
    if (sig == SIGUSR2)
        g_reload = 1;
    else if (sig == SIGUSR1)
        g_toggle_launcher = 1;
    else if (sig == SIGRTMIN + 1)
        g_toggle_walls = 1;
    else if (sig == SIGRTMIN + 2)
        g_toggle_clip = 1;
    else if (sig == SIGRTMIN + 3)
        g_toggle_control = 1;
    else if (sig == SIGRTMIN + 4)
        g_toggle_power = 1;
    else if (sig == SIGRTMIN + 5)
        g_rec_check = 1;
    else if (sig == SIGRTMIN + 6)
        g_bl_check = 1;
    else if (sig == SIGRTMIN + 7)
        g_open_power = 1;
    else if (sig == SIGRTMIN + 8)
        g_vol_check = 1;
    else if (sig == SIGRTMIN + 9)
        g_mic_check = 1;
    else
        g_running = 0;
}

static Color hex_color(const char *s, double alpha) {
    Color c = {0, 0, 0, alpha};
    if (!s) return c;
    while (*s == ' ' || *s == '\t' || *s == '\'' || *s == '"') s++;
    if (*s == '#') s++;
    unsigned r = 0, g = 0, b = 0;
    if (sscanf(s, "%02x%02x%02x", &r, &g, &b) == 3) {
        c.r = r / 255.0;
        c.g = g / 255.0;
        c.b = b / 255.0;
    }
    return c;
}

static Color with_alpha(Color c, double a) {
    c.a = a;
    return c;
}

static Color mix_black(Color c, double t, double a) {
    Color r = { c.r * (1.0 - t), c.g * (1.0 - t), c.b * (1.0 - t), a };
    return r;
}

static void load_palette_file(const char *path, Color *bg, Color *fg, Color *c0, Color *c1, Color *c12, Color *sec) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[64];
        if (sscanf(line, " @define-color %63s %63[^; \t\r\n]", k, v) == 2 ||
            sscanf(line, " %63[^= \t] = %63[^ \t\r\n]", k, v) == 2) {
            if (!strcmp(k, "background")) *bg = hex_color(v, 1.0);
            else if (!strcmp(k, "foreground")) *fg = hex_color(v, 1.0);
            else if (!strcmp(k, "color0")) *c0 = hex_color(v, 1.0);
            else if (!strcmp(k, "color1")) *c1 = hex_color(v, 1.0);
            else if (!strcmp(k, "color12") || !strcmp(k, "accent")) *c12 = hex_color(v, 1.0);
            else if (!strcmp(k, "secondary") || !strcmp(k, "accent2")) *sec = hex_color(v, 1.0);
        }
    }
    fclose(f);
}

#include "config.h"

static void pal_refresh(void);
static bool pal_sources_changed(void);
static void load_palette(void) {
    cfg_load_all();
    pal_refresh();
    g_pal_gen++;
}

/* Double-fork fire-and-forget subprocess spawners so we never need a global SIGCHLD
 * reaper (which would race with tracked children's waitpid() and clobber errno).
 * Environment sanitization runs inside /bin/sh after exec() to avoid non-async-signal-safe
 * setenv/unsetenv calls in a forked child of a multithreaded process. */
static void spawn_cmd(const char *cmd) {
    if (!cmd || !cmd[0]) return;
    static const char k_spawn_wrap[] =
        "unset ELECTRON_RUN_AS_NODE ELECTRON_NO_ATTACH_CONSOLE "
        "VSCODE_IPC_HOOK_CLI VSCODE_NLS_CONFIG VSCODE_CODE_CACHE_PATH; "
        "export NIXOS_OZONE_WL=\"${NIXOS_OZONE_WL:-1}\" "
        "ELECTRON_OZONE_PLATFORM_HINT=\"${ELECTRON_OZONE_PLATFORM_HINT:-auto}\" "
        "MOZ_ENABLE_WAYLAND=\"${MOZ_ENABLE_WAYLAND:-1}\" "
        "GDK_BACKEND=\"${GDK_BACKEND:-wayland}\" "
        "GTK_THEME=\"${GTK_THEME:-Adwaita:dark}\" "
        "GSETTINGS_BACKEND=\"${GSETTINGS_BACKEND:-keyfile}\" "
        "QT_QPA_PLATFORM=\"${QT_QPA_PLATFORM:-wayland}\"; "
        "exec /bin/sh -c \"$1\"";
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t gp = fork();
        if (gp == 0) {
            setsid();
            signal(SIGPIPE, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            execl("/bin/sh", "/bin/sh", "-c", k_spawn_wrap, "_", cmd, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void spawn_argv_detached(char *const argv[]) {
    if (!argv || !argv[0]) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t gp = fork();
        if (gp == 0) {
            setsid();
            signal(SIGPIPE, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, STDIN_FILENO);
                dup2(dn, STDOUT_FILENO);
                dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void open_battery_monitor(void) {
    char cand[384] = "";
    const char *home = getenv("HOME");
    if (access("/usr/local/bin/battop", X_OK) == 0) {
        snprintf(cand, sizeof(cand), "/usr/local/bin/battop");
    } else if (home && home[0]) {
        snprintf(cand, sizeof(cand), "%s/.local/bin/battop", home);
        if (access(cand, X_OK) != 0) {
            snprintf(cand, sizeof(cand), "%s/.nix-profile/bin/battop", home);
            if (access(cand, X_OK) != 0) cand[0] = '\0';
        }
    }
    if (!cand[0] && access("/usr/bin/battop", X_OK) == 0)
        snprintf(cand, sizeof(cand), "/usr/bin/battop");

    if (cand[0]) {
        char *const argv[] = { "underterm", "-T", "battop", "-e", cand, NULL };
        spawn_argv_detached(argv);
        return;
    }
    char *const argv[] = { "underterm", "-T", "btop", "-e", "btop", NULL };
    spawn_argv_detached(argv);
}

/* Tracked abandoned children (e.g. setuid or slow-exiting helpers) reaped in main loop. */
static pid_t g_abandoned_pids[64];
static int g_n_abandoned_pids = 0;

static void reap_abandoned_children(void) {
    int out = 0;
    for (int i = 0; i < g_n_abandoned_pids; i++) {
        pid_t p = g_abandoned_pids[i];
        if (p <= 0) continue;
        int st = 0;
        if (waitpid(p, &st, WNOHANG) == 0)
            g_abandoned_pids[out++] = p;
    }
    g_n_abandoned_pids = out;
}

static void track_abandoned_child(pid_t pid) {
    if (pid <= 0) return;
    reap_abandoned_children();
    if (g_n_abandoned_pids < (int)(sizeof(g_abandoned_pids) / sizeof(g_abandoned_pids[0])))
        g_abandoned_pids[g_n_abandoned_pids++] = pid;
}

static void sleep_ms_eintr(long ms) {
    struct timespec ts = { ms / 1000, (ms % 1000) * 1000000L }, rem = { 0, 0 };
    while (nanosleep(&ts, &rem) < 0 && errno == EINTR) ts = rem;
}

/* Reap a tracked child process with bounded escalation so stops never leak zombies or hang. */
static void reap_child_bounded(pid_t pid) {
    if (pid <= 0) return;
    int st = 0;
    pid_t wr = waitpid(pid, &st, WNOHANG);
    if (wr == pid || (wr < 0 && errno == ECHILD)) return;
    if (kill(pid, SIGTERM) < 0 && errno == EPERM) {
        /* Privileged child (e.g. setuid helper): cannot signal, reap asynchronously later. */
        track_abandoned_child(pid);
        return;
    }
    for (int i = 0; i < 10; i++) {
        wr = waitpid(pid, &st, WNOHANG);
        if (wr == pid || (wr < 0 && errno == ECHILD)) return;
        sleep_ms_eintr(5);
    }
    if (kill(pid, SIGKILL) < 0 && errno == EPERM) {
        track_abandoned_child(pid);
        return;
    }
    for (int i = 0; i < 20; i++) {
        wr = waitpid(pid, &st, WNOHANG);
        if (wr == pid || (wr < 0 && errno == ECHILD)) return;
        sleep_ms_eintr(5);
    }
    track_abandoned_child(pid);
}

/* Run an argument vector directly (no shell) and capture stdout up to timeout_ms. */
static bool run_cmd_capture_timeout(char *const argv[], char *out, size_t cap, int timeout_ms) {
    if (!argv || !argv[0] || !out || cap == 0) return false;
    out[0] = 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) < 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        int fl = fcntl(pfd[1], F_GETFL, 0);
        if (fl >= 0) fcntl(pfd[1], F_SETFL, fl & ~O_NONBLOCK);
        if (pfd[0] != STDOUT_FILENO) close(pfd[0]);
        if (pfd[1] == STDOUT_FILENO) {
            fcntl(STDOUT_FILENO, F_SETFD, 0);
        } else {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        }
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
            if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);

    double deadline = anim_now_sec() + (double)(timeout_ms > 0 ? timeout_ms : 100) / 1000.0;
    size_t len = 0;
    bool eof = false;
    while (len + 1 < cap) {
        int rem_ms = (int)ceil((deadline - anim_now_sec()) * 1000.0);
        if (rem_ms <= 0) break;
        struct pollfd p = { .fd = pfd[0], .events = POLLIN };
        int pr = poll(&p, 1, rem_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) break;
        ssize_t r = read(pfd[0], out + len, cap - 1 - len);
        if (r > 0) {
            len += (size_t)r;
        } else if (r == 0) {
            eof = true;
            break;
        } else if (errno != EINTR && errno != EAGAIN && errno != EWOULDBLOCK) {
            break;
        }
    }
    close(pfd[0]);
    out[len] = 0;
    if (eof) {
        int st = 0;
        pid_t wr = waitpid(pid, &st, WNOHANG);
        if (wr == 0) reap_child_bounded(pid);
    } else {
        reap_child_bounded(pid);
    }
    return len > 0;
}

static void manual_pause_path(char *out, size_t cap) {
    bar_runtime_path("waybar_manual_pause", out, cap);
}

static void weather_cache_path(char *out, size_t cap) {
    bar_runtime_path("fioren-weather", out, cap);
}

static void media_art_tmp_path(char *out, size_t cap) {
    bar_runtime_path("fioren-bar-art.img", out, cap);
}

static void state_save_str(const char *path, const char *val);

/* ---- System readers (zero fork) ---- */

static bool read_small_file(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    if (!fgets(out, (int)cap, f)) {
        fclose(f);
        return false;
    }
    fclose(f);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' '))
        out[--n] = 0;
    return true;
}

static int bat_name_rank(const char *name) {
    if (!strcmp(name, "BATT") || !strcmp(name, "BAT0")) return 4;
    if (!strcmp(name, "BAT1") || !strcmp(name, "CMB0")) return 3;
    if (!strncmp(name, "BAT", 3) || !strncmp(name, "CMB", 3) || !strcmp(name, "macsmc-battery")) return 2;
    return 1;
}

static void detect_battery(void) {
    memset(&g_bat, 0, sizeof(g_bat));
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return;
    int best_rank = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !strncmp(de->d_name, "hid-", 4)) continue;
        char tp[384], tv[64];
        snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/type", de->d_name);
        if (!read_small_file(tp, tv, sizeof(tv)) || strcmp(tv, "Battery") != 0) continue;
        snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/scope", de->d_name);
        if (read_small_file(tp, tv, sizeof(tv)) && strcmp(tv, "Device") == 0) continue;
        snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/capacity", de->d_name);
        if (!read_small_file(tp, tv, sizeof(tv))) continue;
        int rank = bat_name_rank(de->d_name);
        if (rank > best_rank) {
            best_rank = rank;
            snprintf(g_bat.dir, sizeof(g_bat.dir), "/sys/class/power_supply/%.200s", de->d_name);
            g_bat.present = true;
        }
    }
    closedir(d);
}

static void update_battery(void) {
    if (!g_bat.present) return;
    char p[384], v[32];
    snprintf(p, sizeof(p), "%s/capacity", g_bat.dir);
    if (read_small_file(p, v, sizeof(v))) {
        int c = atoi(v);
        if (c < 0) c = 0;
        if (c > 100) c = 100;
        g_bat.cap = c;
    }
    snprintf(p, sizeof(p), "%s/status", g_bat.dir);
    if (!read_small_file(p, g_bat.status, sizeof(g_bat.status)))
        g_bat.status[0] = 0;
}

static int backlight_type_rank(const char *dir) {
    char p[384], v[32];
    snprintf(p, sizeof(p), "%s/type", dir);
    if (!read_small_file(p, v, sizeof(v))) return 1;
    if (!strcmp(v, "raw")) return 4;
    if (!strcmp(v, "platform")) return 3;
    if (!strcmp(v, "firmware")) return 2;
    return 1;
}

static void detect_backlight(void) {
    memset(&g_bl, 0, sizeof(g_bl));
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return;
    int best_rank = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char dir[320], p[384], v[32];
        snprintf(dir, sizeof(dir), "/sys/class/backlight/%.200s", de->d_name);
        snprintf(p, sizeof(p), "%s/max_brightness", dir);
        if (!read_small_file(p, v, sizeof(v))) continue;
        long mx = strtol(v, NULL, 10);
        if (mx <= 0) continue;
        int rank = backlight_type_rank(dir);
        if (rank > best_rank) {
            best_rank = rank;
            snprintf(g_bl.dir, sizeof(g_bl.dir), "%s", dir);
            g_bl.max_raw = mx;
            g_bl.present = true;
        }
    }
    closedir(d);
}

static void update_backlight(void) {
    if (!g_bl.present) return;
    char p[384], v1[32], v2[32];
    snprintf(p, sizeof(p), "%s/brightness", g_bl.dir);
    if (!read_small_file(p, v1, sizeof(v1))) {
        snprintf(p, sizeof(p), "%s/actual_brightness", g_bl.dir);
        if (!read_small_file(p, v1, sizeof(v1))) return;
    }
    long mx = g_bl.max_raw;
    if (mx <= 0) {
        snprintf(p, sizeof(p), "%s/max_brightness", g_bl.dir);
        if (!read_small_file(p, v2, sizeof(v2))) return;
        mx = strtol(v2, NULL, 10);
        g_bl.max_raw = mx;
    }
    long cur = strtol(v1, NULL, 10);
    if (mx > 0) {
        int pct = (int)lround((double)cur * 100.0 / (double)mx);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        g_bl.pct = pct;
    }
}

static void detect_temp(void) {
    memset(&g_temp, 0, sizeof(g_temp));
    const char *want[] = { "k10temp", "coretemp", "zenpower", "cpu_thermal", "thinkpad", "dell_smm", "acpitz", NULL };
    for (int k = 0; want[k]; k++) {
        DIR *d = opendir("/sys/class/hwmon");
        if (!d) break;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char np[320], name[64], tp[320], tv[32];
            snprintf(np, sizeof(np), "/sys/class/hwmon/%.63s/name", de->d_name);
            if (!read_small_file(np, name, sizeof(name)) || strcmp(name, want[k]) != 0)
                continue;
            snprintf(tp, sizeof(tp), "/sys/class/hwmon/%.63s/temp1_input", de->d_name);
            if (read_small_file(tp, tv, sizeof(tv))) {
                snprintf(g_temp.path, sizeof(g_temp.path), "%s", tp);
                g_temp.present = true;
                closedir(d);
                return;
            }
        }
        closedir(d);
    }
    char tv[32];
    if (read_small_file("/sys/class/thermal/thermal_zone0/temp", tv, sizeof(tv))) {
        snprintf(g_temp.path, sizeof(g_temp.path), "/sys/class/thermal/thermal_zone0/temp");
        g_temp.present = true;
    }
}

static void update_temp(void) {
    if (!g_temp.present) return;
    char v[32];
    if (read_small_file(g_temp.path, v, sizeof(v))) {
        long raw = strtol(v, NULL, 10);
        g_temp.temp_c = (int)(raw > 1000 ? raw / 1000 : raw);
    }
}

static void update_profile(void) {
    if (read_small_file("/sys/firmware/acpi/platform_profile", g_prof.name, sizeof(g_prof.name))) {
        snprintf(g_prof.path, sizeof(g_prof.path), "/sys/firmware/acpi/platform_profile");
        g_prof.present = true;
        return;
    }
    if (read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference",
                        g_prof.name, sizeof(g_prof.name))) {
        snprintf(g_prof.path, sizeof(g_prof.path),
                 "/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference");
        g_prof.present = true;
        return;
    }
    g_prof.present = false;
}

static bool prof_word_in_list(const char *hay, const char *word) {
    size_t wlen = strlen(word);
    const char *p = hay;
    while ((p = strstr(p, word)) != NULL) {
        bool l_ok = (p == hay || isspace((unsigned char)p[-1]));
        bool r_ok = (p[wlen] == '\0' || isspace((unsigned char)p[wlen]));
        if (l_ok && r_ok) return true;
        p += wlen;
    }
    return false;
}

static void apply_profile_values(const char *acpi, const char *epp, bool save) {
    bool wrote = false;
    const char *pp = "/sys/firmware/acpi/platform_profile";
    const char *acpi_write = acpi;
    if (!strcmp(acpi, "quiet") || !strcmp(acpi, "low-power")) {
        char choices[128];
        if (read_small_file("/sys/firmware/acpi/platform_profile_choices", choices, sizeof(choices))) {
            if (prof_word_in_list(choices, acpi)) acpi_write = acpi;
            else if (prof_word_in_list(choices, "quiet")) acpi_write = "quiet";
            else if (prof_word_in_list(choices, "low-power")) acpi_write = "low-power";
        }
    }
    FILE *f = fopen(pp, "w");
    if (f) {
        if (fprintf(f, "%s\n", acpi_write) > 0) wrote = true;
        fclose(f);
    } else if (errno != ENOENT) {
        fprintf(stderr, "fioren-bar: cannot write %s: %s\n", pp, strerror(errno));
    }
    DIR *d = opendir("/sys/devices/system/cpu");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (strncmp(de->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)de->d_name[3]))
                continue;
            char ep[320];
            snprintf(ep, sizeof(ep), "/sys/devices/system/cpu/%.16s/cpufreq/energy_performance_preference", de->d_name);
            FILE *ef = fopen(ep, "w");
            if (ef) {
                if (fprintf(ef, "%s\n", epp) > 0) wrote = true;
                fclose(ef);
            }
        }
        closedir(d);
    }
    /* Default CPU boost policy (both battery and AC): off in quiet/low-power, on in balanced/performance. */
    {
        bool boost_on = (strcmp(acpi, "quiet") != 0 &&
                         strcmp(acpi, "low-power") != 0 &&
                         strcmp(acpi, "power") != 0);
        FILE *bf = fopen("/sys/devices/system/cpu/cpufreq/boost", "w");
        if (bf) {
            if (fprintf(bf, "%d\n", boost_on ? 1 : 0) > 0) wrote = true;
            fclose(bf);
        } else {
            FILE *itf = fopen("/sys/devices/system/cpu/intel_pstate/no_turbo", "w");
            if (itf) {
                if (fprintf(itf, "%d\n", boost_on ? 0 : 1) > 0) wrote = true;
                fclose(itf);
            }
        }
    }
    if (save && wrote)
        state_save_str(PROFILE_STATE_FILE, acpi);
    if (wrote) {
        update_profile();
        osd_show_profile(g_prof.name);
        g_dirty = true;
    }
}

static void cycle_profile(void) {
    const char *acpi, *epp;
    if (!strcmp(g_prof.name, "quiet") || !strcmp(g_prof.name, "low-power") || !strcmp(g_prof.name, "power")) {
        acpi = "balanced";
        epp = "balance_performance";
    } else if (strstr(g_prof.name, "balance")) {
        acpi = "performance";
        epp = "performance";
    } else {
        acpi = "quiet";
        epp = "power";
    }
    apply_profile_values(acpi, epp, true);
}

static void set_profile_mode(int idx) {
    if (idx <= 0) apply_profile_values("quiet", "power", true);
    else if (idx == 1) apply_profile_values("balanced", "balance_performance", true);
    else apply_profile_values("performance", "performance", true);
}

static void read_weather_cache(void) {
    char wp[256], buf[32];
    weather_cache_path(wp, sizeof(wp));
    if (read_small_file(wp, buf, sizeof(buf)) && buf[0])
        snprintf(g_weather, sizeof(g_weather), "%s", buf);
}

static const char *weather_wmo_icon(int c, bool day) {
    if (c == 0 || c == 1) return day ? "\U000f0599" : "\U000f0594";
    if (c == 2 || c == 3 || c == 45 || c == 48) return day ? "\ue303" : "\ue346";
    if ((c >= 51 && c <= 57) || (c >= 61 && c <= 67) || (c >= 80 && c <= 82))
        return day ? "\ue306" : "\ue331";
    if (c == 71 || c == 73 || c == 75 || c == 77 || c == 85 || c == 86)
        return day ? "\ue30a" : "\ue327";
    if (c == 95 || c == 96 || c == 99) return "\U000f0593";
    return "\ue302";
}

static void maybe_refresh_weather(void) {
    if (!g_cfg.weather_enabled || g_net.type == 0) return;
    double now = anim_now_sec();
    if (now < g_weather_next) return;
    g_weather_next = now + (double)g_cfg.weather_interval_sec;
    char wp[256];
    weather_cache_path(wp, sizeof(wp));
    double fb_lat = g_cfg.weather_lat;
    double fb_lon = g_cfg.weather_lon;

    /* Pure-C11 OpenSSL fetch in detached double-forked child (zero python3 spawn,
     * zero parent blocking, zero resident OpenSSL heap in fioren-bar). */
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid == 0) {
        pid_t gp = fork();
        if (gp == 0) {
            (void)setsid();
            signal(SIGPIPE, SIG_IGN);
            signal(SIGCHLD, SIG_DFL);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            fioren_http_close_extra_fds();

            double lat = fb_lat, lon = fb_lon;
            bool have_coords = (fabs(fb_lat) > 0.0001 || fabs(fb_lon) > 0.0001);
            FiorenHttpBuf loc;
            if (fioren_http_get("https://ipwho.is/", "fioren-bar", 65536, 4000, &loc)) {
                double glat = 0.0, glon = 0.0;
                if (fioren_json_obj_number((const char *)loc.data, loc.len, "latitude", &glat) &&
                    fioren_json_obj_number((const char *)loc.data, loc.len, "longitude", &glon) &&
                    glat >= -90.0 && glat <= 90.0 && glon >= -180.0 && glon <= 180.0 &&
                    (fabs(glat) > 0.0001 || fabs(glon) > 0.0001)) {
                    lat = glat;
                    lon = glon;
                    have_coords = true;
                }
                fioren_http_buf_free(&loc);
            }
            if (!have_coords)
                _exit(0);

            char url[320];
            snprintf(url, sizeof(url),
                     "https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
                     "&current=temperature_2m,weather_code,is_day",
                     lat, lon);
            FiorenHttpBuf wbuf;
            if (fioren_http_get(url, "fioren-bar", 65536, 4000, &wbuf)) {
                const char *cur_obj = NULL;
                size_t cur_len = 0;
                double temp = 0.0, wcode = 0.0, is_day = 1.0;
                if (fioren_json_obj_member((const char *)wbuf.data, wbuf.len, "current", &cur_obj, &cur_len) &&
                    fioren_json_obj_number(cur_obj, cur_len, "temperature_2m", &temp) &&
                    fioren_json_obj_number(cur_obj, cur_len, "weather_code", &wcode)) {
                    (void)fioren_json_obj_number(cur_obj, cur_len, "is_day", &is_day);
                    const char *ico = weather_wmo_icon((int)lround(wcode), ((int)lround(is_day)) == 1);
                    char out[64];
                    int n = snprintf(out, sizeof(out), "%s %ld\xc2\xb0\n", ico, lround(temp));
                    if (n > 0 && (size_t)n < sizeof(out))
                        (void)fioren_http_write_atomic_file(wp, out, (size_t)n);
                }
                fioren_http_buf_free(&wbuf);
            }
            _exit(0);
        }
        _exit(0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
}

static const char *backlight_icon(int pct) {
    /* Exact Arch Modules backlight icons */
    static const char *icons[7] = {
        "\ue3d5", "\ue3d7", "\ue3da",
        "\U000f00dd", "\U000f00de", "\U000f00df", "\U000f00e0"
    };
    int i = pct * 6 / 100;
    if (i < 0) i = 0;
    if (i > 6) i = 6;
    return icons[i];
}

static const char *profile_icon(void) {
    /* Exact Arch Modules power-profiles-daemon icons */
    if (!strcmp(g_prof.name, "performance")) return "\uf0e7"; /*  */
    if (strstr(g_prof.name, "balance")) return "\uf24e";      /*  */
    return "\uf06c";                                          /*  */
}

static bool iface_is_up(const char *name) {
    char p[192], st[32];
    snprintf(p, sizeof(p), "/sys/class/net/%s/operstate", name);
    return read_small_file(p, st, sizeof(st)) && !strcmp(st, "up");
}

static void fmt_bytes_short(double bps, char *out, size_t cap) {
    if (bps >= 1024.0 * 1024.0)
        snprintf(out, cap, "%.1fM", bps / (1024.0 * 1024.0));
    else if (bps >= 1024.0)
        snprintf(out, cap, "%.0fK", bps / 1024.0);
    else
        snprintf(out, cap, "%.0fB", bps < 0 ? 0 : bps);
}

static void read_dev_bytes(const char *ifname, uint64_t *rx, uint64_t *tx) {
    *rx = *tx = 0;
    FILE *f = fopen("/proc/net/dev", "r");
    if (!f) return;
    char line[256];
    int ln = 0;
    while (fgets(line, sizeof(line), f)) {
        if (++ln <= 2) continue;
        char name[64];
        unsigned long long rxb = 0, txb = 0, d;
        if (sscanf(line, " %63[^:]: %llu %llu %llu %llu %llu %llu %llu %llu %llu",
                   name, &rxb, &d, &d, &d, &d, &d, &d, &d, &txb) >= 10) {
            if (!strcmp(name, ifname)) {
                *rx = rxb;
                *tx = txb;
                break;
            }
        }
    }
    fclose(f);
}

static void update_net(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    double now = ts.tv_sec + ts.tv_nsec * 1e-9;

    int type = 0, pct = 0;
    char ifname[64] = "";

    FILE *f = fopen("/proc/net/wireless", "r");
    if (f) {
        char line[256];
        int ln = 0;
        while (fgets(line, sizeof(line), f)) {
            if (++ln <= 2) continue;
            char name[64];
            int status = 0;
            double link = 0.0, level = 0.0;
            if (sscanf(line, " %63[^:]: %d %lf %lf", name, &status, &link, &level) >= 3 && iface_is_up(name)) {
                if (link > 0.0 && link <= 70.0) pct = (int)lround(link * 100.0 / 70.0);
                else if (level < 0.0) pct = (int)lround(2.0 * (level + 100.0));
                else pct = (int)lround(link);
                if (pct < 0) pct = 0;
                if (pct > 100) pct = 100;
                type = 1;
                snprintf(ifname, sizeof(ifname), "%s", name);
                break;
            }
        }
        fclose(f);
    }

    if (type == 0) {
        DIR *d = opendir("/sys/class/net");
        if (d) {
            struct dirent *de;
            while ((de = readdir(d))) {
                if (de->d_name[0] == '.' || !strcmp(de->d_name, "lo")) continue;
                char wp[320];
                snprintf(wp, sizeof(wp), "/sys/class/net/%s/wireless", de->d_name);
                if (access(wp, F_OK) == 0) continue;
                if (iface_is_up(de->d_name)) {
                    type = 2;
                    pct = 100;
                    snprintf(ifname, sizeof(ifname), "%.63s", de->d_name);
                    break;
                }
            }
            closedir(d);
        }
    }

    if (type > 0) {
        uint64_t rx = 0, tx = 0;
        read_dev_bytes(ifname, &rx, &tx);
        if (!strcmp(g_net.ifname, ifname) && g_net.speed_ts > 0.0 && now > g_net.speed_ts) {
            double dt = now - g_net.speed_ts;
            char up[16], dn[16];
            fmt_bytes_short((double)(tx >= g_net.tx_prev ? tx - g_net.tx_prev : 0) / dt, up, sizeof(up));
            fmt_bytes_short((double)(rx >= g_net.rx_prev ? rx - g_net.rx_prev : 0) / dt, dn, sizeof(dn));
            snprintf(g_net.speed, sizeof(g_net.speed), "\uf139 %s  \uf13a %s", up, dn);
        } else {
            snprintf(g_net.speed, sizeof(g_net.speed), "\uf139 --  \uf13a --");
        }
        g_net.rx_prev = rx;
        g_net.tx_prev = tx;
        g_net.speed_ts = now;
    } else {
        g_net.rx_prev = g_net.tx_prev = 0;
        g_net.speed_ts = 0.0;
        snprintf(g_net.speed, sizeof(g_net.speed), "off");
    }
    g_net.type = type;
    g_net.pct = pct;
    snprintf(g_net.ifname, sizeof(g_net.ifname), "%s", ifname);
}

/* ---- Persistent event-driven ALSA mixer (zero daemon, <1ms latency) ---- */

static snd_mixer_t *g_alsa_mx = NULL;
static snd_mixer_elem_t *g_alsa_elem = NULL;
static snd_mixer_elem_t *g_alsa_pcm_elem = NULL;
static snd_mixer_elem_t *g_alsa_cap_elem = NULL;
static double g_alsa_retry_at = 0.0;

static void alsa_close(void) {
    if (g_alsa_mx) {
        snd_mixer_close(g_alsa_mx);
        g_alsa_mx = NULL;
        g_alsa_elem = NULL;
        g_alsa_pcm_elem = NULL;
        g_alsa_cap_elem = NULL;
    }
}

static void alsa_unmute_sub(snd_mixer_t *mx, const char *name) {
    snd_mixer_selem_id_t *sid = NULL;
    snd_mixer_selem_id_alloca(&sid);
    snd_mixer_selem_id_set_index(sid, 0);
    snd_mixer_selem_id_set_name(sid, name);
    snd_mixer_elem_t *el = snd_mixer_find_selem(mx, sid);
    if (el && snd_mixer_selem_has_playback_switch(el))
        snd_mixer_selem_set_playback_switch_all(el, 1);
}

static bool pw_sock_ready(void) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char p[256];
    if (rt && rt[0])
        snprintf(p, sizeof(p), "%s/pipewire-0", rt);
    else
        snprintf(p, sizeof(p), "/tmp/runtime-%u/pipewire-0", (unsigned)getuid());
    struct stat st;
    return stat(p, &st) == 0 && S_ISSOCK(st.st_mode);
}

static bool pw_get_vol(const char *target, int *out_pct, bool *out_muted) {
    if (!pw_sock_ready()) return false;
    char out[128] = "";
    char *const argv[] = { "wpctl", "get-volume", (char *)target, NULL };
    if (!run_cmd_capture_timeout(argv, out, sizeof(out), 150))
        return false;
    double v = 0.0;
    if (sscanf(out, "Volume: %lf", &v) != 1)
        return false;
    int pct = (int)lround(v * 100.0);
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (out_pct) *out_pct = pct;
    if (out_muted) *out_muted = (strstr(out, "MUTED") != NULL);
    return true;
}

static bool pw_read_sink(void) {
    int pct = 0;
    bool muted = false;
    if (!pw_get_vol("@DEFAULT_AUDIO_SINK@", &pct, &muted))
        return false;
    g_sound.vol = pct;
    g_sound.muted = muted;
    return true;
}

static bool pw_read_source(void) {
    int pct = 0;
    bool muted = false;
    if (!pw_get_vol("@DEFAULT_AUDIO_SOURCE@", &pct, &muted))
        return false;
    g_sound.mic_vol = pct;
    g_sound.mic_muted = muted;
    g_sound.mic_present = true;
    return true;
}

static bool pw_read_state(void) {
    bool ok_s = pw_read_sink();
    bool ok_m = pw_read_source();
    return ok_s || ok_m;
}

static void alsa_set_playback_pct(int pct) {
    if (!g_alsa_elem) return;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    long vmin = 0, vmax = 100;
    snd_mixer_selem_get_playback_volume_range(g_alsa_elem, &vmin, &vmax);
    long db_min = 0, db_max = 0;
    if (snd_mixer_selem_get_playback_dB_range(g_alsa_elem, &db_min, &db_max) == 0 && db_max > db_min) {
        if (pct <= 0) {
            snd_mixer_selem_set_playback_volume_all(g_alsa_elem, vmin);
            if (g_alsa_pcm_elem) {
                long pmin = 0, pmax = 100;
                snd_mixer_selem_get_playback_volume_range(g_alsa_pcm_elem, &pmin, &pmax);
                snd_mixer_selem_set_playback_volume_all(g_alsa_pcm_elem, pmin);
            }
        } else {
            double want_db = (double)db_max + 6000.0 * log10((double)pct / 100.0);
            double m_db = want_db;
            if (m_db < (double)db_min) m_db = (double)db_min;
            if (m_db > (double)db_max) m_db = (double)db_max;
            /* Round Master UP when PCM trim is available so rem <= 0 and every 1% step is exact.
             * Without PCM trim, pick nearest step (round up if raising) so coarse dB steps never stall. */
            long want_l = (long)llround(m_db);
            long old_db = 0;
            snd_mixer_selem_get_playback_dB(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &old_db);
            int dir = g_alsa_pcm_elem ? 1 : (want_l > old_db ? 1 : -1);
            snd_mixer_selem_set_playback_dB_all(g_alsa_elem, want_l, dir);
            if (g_alsa_pcm_elem) {
                long pmin = 0, pmax = 0, actual_db = (long)llround(m_db);
                if (snd_mixer_selem_get_playback_dB_range(g_alsa_pcm_elem, &pmin, &pmax) == 0 &&
                    snd_mixer_selem_get_playback_dB(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &actual_db) == 0) {
                    long rem = (long)llround(want_db) - actual_db;
                    long target_pcm = pmax + rem;
                    if (target_pcm < pmin) target_pcm = pmin;
                    if (target_pcm > pmax) target_pcm = pmax;
                    snd_mixer_selem_set_playback_dB_all(g_alsa_pcm_elem, target_pcm, 0);
                    /* Keep 1% distinguishable from 0% floor (at_floor checks both at min). */
                    if (pct > 0 && actual_db <= db_min && target_pcm <= pmin) {
                        long pcmin = 0, pcmax = 0;
                        snd_mixer_selem_get_playback_volume_range(g_alsa_pcm_elem, &pcmin, &pcmax);
                        if (pcmax > pcmin)
                            snd_mixer_selem_set_playback_volume_all(g_alsa_pcm_elem, pcmin + 1);
                    }
                }
            }
        }
    } else if (vmax > vmin) {
        long nv = vmin + (long)llround((double)(vmax - vmin) * (double)pct / 100.0);
        snd_mixer_selem_set_playback_volume_all(g_alsa_elem, nv);
    }
}

static bool alsa_read_state(void) {
    if (!g_alsa_elem) return false;
    long vmin = 0, vmax = 100, vcur = 0;
    snd_mixer_selem_get_playback_volume_range(g_alsa_elem, &vmin, &vmax);
    if (snd_mixer_selem_get_playback_volume(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &vcur) < 0)
        return false;
    int sw = 1;
    bool has_sw = snd_mixer_selem_has_playback_switch(g_alsa_elem);
    if (has_sw)
        snd_mixer_selem_get_playback_switch(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &sw);
    long db_min = 0, db_max = 0, db_cur = 0;
    if (snd_mixer_selem_get_playback_dB_range(g_alsa_elem, &db_min, &db_max) == 0 &&
        db_max > db_min &&
        snd_mixer_selem_get_playback_dB(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &db_cur) == 0) {
        bool at_floor = (vcur <= vmin);
        long db_rel = db_cur - db_max;
        if (g_alsa_pcm_elem) {
            long pmin = 0, pmax = 100, pcur = 0;
            long pdb_min = 0, pdb_max = 0, pdb_cur = 0;
            snd_mixer_selem_get_playback_volume_range(g_alsa_pcm_elem, &pmin, &pmax);
            if (snd_mixer_selem_get_playback_volume(g_alsa_pcm_elem, SND_MIXER_SCHN_FRONT_LEFT, &pcur) == 0)
                at_floor = at_floor && (pcur <= pmin);
            if (snd_mixer_selem_get_playback_dB_range(g_alsa_pcm_elem, &pdb_min, &pdb_max) == 0 &&
                snd_mixer_selem_get_playback_dB(g_alsa_pcm_elem, SND_MIXER_SCHN_FRONT_LEFT, &pdb_cur) == 0) {
                long prel = pdb_cur - pdb_max;
                if (prel < 0) db_rel += prel;
            }
        }
        if (at_floor) {
            g_sound.vol = 0;
        } else {
            if (db_rel > 0) db_rel = 0;
            g_sound.vol = (int)lround(pow(10.0, (double)db_rel / 6000.0) * 100.0);
        }
    } else {
        g_sound.vol = (vmax > vmin) ? (int)lround((double)(vcur - vmin) * 100.0 / (double)(vmax - vmin)) : 0;
    }
    if (g_sound.vol < 0) g_sound.vol = 0;
    if (g_sound.vol > 100) g_sound.vol = 100;
    g_sound.muted = has_sw ? (sw == 0) : (g_sound.vol == 0);

    if (g_alsa_cap_elem) {
        long cmin = 0, cmax = 100, ccur = 0;
        bool has_cv = snd_mixer_selem_has_capture_volume(g_alsa_cap_elem);
        bool has_cs = snd_mixer_selem_has_capture_switch(g_alsa_cap_elem);
        int csw = 1;
        if (has_cv) {
            snd_mixer_selem_get_capture_volume_range(g_alsa_cap_elem, &cmin, &cmax);
            if (snd_mixer_selem_get_capture_volume(g_alsa_cap_elem, SND_MIXER_SCHN_FRONT_LEFT, &ccur) == 0 && cmax > cmin) {
                g_sound.mic_vol = (int)lround((double)(ccur - cmin) * 100.0 / (double)(cmax - cmin));
                if (g_sound.mic_vol < 0) g_sound.mic_vol = 0;
                if (g_sound.mic_vol > 100) g_sound.mic_vol = 100;
            }
        }
        if (has_cs)
            snd_mixer_selem_get_capture_switch(g_alsa_cap_elem, SND_MIXER_SCHN_FRONT_LEFT, &csw);
        g_sound.mic_muted = has_cs ? (csw == 0) : (g_sound.mic_vol == 0);
        g_sound.mic_present = (has_cv || has_cs);
    } else {
        g_sound.mic_present = false;
    }
    return true;
}

static bool alsa_open(void) {
    if (g_alsa_mx) return true;
    double now = anim_now_sec();
    if (now < g_alsa_retry_at) return false;

    const char *names[] = { "Master", "Speaker", "PCM", NULL };
    const char *cap_names[] = { "Capture", "Mic", "Internal Mic", NULL };
    for (int card = 0; card < 6; card++) {
        char idp[64], cid[64] = "";
        snprintf(idp, sizeof(idp), "/proc/asound/card%d/id", card);
        if (!read_small_file(idp, cid, sizeof(cid)))
            continue;
        if (!strcmp(cid, "acp") || !strcmp(cid, "HDMI"))
            continue;
        char cname[16];
        snprintf(cname, sizeof(cname), "hw:%d", card);
        snd_mixer_t *mx = NULL;
        if (snd_mixer_open(&mx, 0) < 0) continue;
        if (snd_mixer_attach(mx, cname) < 0 ||
            snd_mixer_selem_register(mx, NULL, NULL) < 0 ||
            snd_mixer_load(mx) < 0) {
            snd_mixer_close(mx);
            continue;
        }
        snd_mixer_selem_id_t *sid = NULL;
        snd_mixer_selem_id_alloca(&sid);
        snd_mixer_elem_t *elem = NULL;
        for (int i = 0; names[i]; i++) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, names[i]);
            elem = snd_mixer_find_selem(mx, sid);
            if (elem && snd_mixer_selem_has_playback_volume(elem))
                break;
            elem = NULL;
        }
        if (!elem) {
            snd_mixer_close(mx);
            continue;
        }
        snd_mixer_elem_t *celem = NULL;
        for (int i = 0; cap_names[i]; i++) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, cap_names[i]);
            celem = snd_mixer_find_selem(mx, sid);
            if (celem && (snd_mixer_selem_has_capture_volume(celem) || snd_mixer_selem_has_capture_switch(celem)))
                break;
            celem = NULL;
        }
        snd_mixer_elem_t *pelem = NULL;
        if (strcmp(snd_mixer_selem_get_name(elem), "PCM") != 0) {
            snd_mixer_selem_id_set_index(sid, 0);
            snd_mixer_selem_id_set_name(sid, "PCM");
            pelem = snd_mixer_find_selem(mx, sid);
            if (pelem && !snd_mixer_selem_has_playback_volume(pelem))
                pelem = NULL;
        }
        g_alsa_mx = mx;
        g_alsa_elem = elem;
        g_alsa_pcm_elem = pelem;
        g_alsa_cap_elem = celem;
        alsa_read_state();
        return true;
    }
    g_alsa_retry_at = now + 2;
    return false;
}

static int alsa_fill_pollfds(struct pollfd *dst, int cap) {
    if (!g_alsa_mx || cap <= 0) return 0;
    int cnt = snd_mixer_poll_descriptors_count(g_alsa_mx);
    if (cnt <= 0) return 0;
    if (cnt > cap) cnt = cap;
    int got = snd_mixer_poll_descriptors(g_alsa_mx, dst, (unsigned int)cnt);
    return got > 0 ? got : 0;
}

static bool g_audio_restored = false;
static double g_start_mono = 0.0;

/* /etc/fioren-* state files are pre-created 0664 root:video inside root-owned /etc,
 * so open in-place with O_NOFOLLOW|O_TRUNC instead of creating a temp file in /etc. */
static void state_save_str(const char *path, const char *val) {
    char buf[160];
    int len = snprintf(buf, sizeof(buf), "%s\n", val);
    if (len <= 0 || len >= (int)sizeof(buf)) return;
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0664);
    if (fd < 0) return;
    size_t off = 0;
    while (off < (size_t)len) {
        ssize_t w = write(fd, buf + off, (size_t)len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)w;
    }
    close(fd);
}

static void save_audio_state(void) {
    if (g_sound.vol < 0) return;
    char buf[64];
    snprintf(buf, sizeof(buf), "%d %d %d %d",
             g_sound.vol, g_sound.muted ? 1 : 0,
             g_sound.mic_vol >= 0 ? g_sound.mic_vol : -1,
             g_sound.mic_muted ? 1 : 0);
    state_save_str("/etc/fioren-audio", buf);
}

static void save_backlight_state(int pct) {
    /* Ignore transient 0% reads during DPMS-off / s2idle resume. */
    if (pct <= 0) return;
    if (pct > 100) pct = 100;
    char buf[16];
    snprintf(buf, sizeof(buf), "%d", pct);
    state_save_str("/etc/fioren-brightness", buf);
}

static void restore_backlight_state(void) {
    if (!g_bl.present || g_bl.max_raw <= 0) return;
    char v[16] = "";
    if (!read_small_file("/etc/fioren-brightness", v, sizeof(v)) || !v[0]) return;
    int pct = atoi(v);
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    long nv = (long)llround((double)g_bl.max_raw * (double)pct / 100.0);
    if (nv < 1) nv = 1;
    if (nv > g_bl.max_raw) nv = g_bl.max_raw;
    char bp[384];
    snprintf(bp, sizeof(bp), "%s/brightness", g_bl.dir);
    FILE *f = fopen(bp, "w");
    if (f) {
        fprintf(f, "%ld\n", nv);
        fclose(f);
    }
}

static void restore_audio_state(void) {
    if (g_audio_restored) return;
    if (pw_sock_ready()) {
        /* When PipeWire/WirePlumber is active, restore only via wpctl (never write raw ALSA
         * Master behind UCM2's back, which causes Master+Speaker double attenuation). */
        if (!pw_read_state())
            return;
        g_audio_restored = true;
        char v[64] = "";
        if (!read_small_file("/etc/fioren-audio", v, sizeof(v)) || !v[0]) return;
        int vol = -1, muted = 0, mvol = -1, mmuted = 0;
        int n = sscanf(v, "%d %d %d %d", &vol, &muted, &mvol, &mmuted);
        if (n < 2) return;
        char cmd[192];
        if (vol >= 0 && vol <= 100) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %d%% && wpctl set-mute @DEFAULT_AUDIO_SINK@ %d",
                     vol, muted ? 1 : 0);
            spawn_cmd(cmd);
            g_sound.vol = vol;
            g_sound.muted = (muted != 0);
        }
        if (n >= 4 && mvol >= 0 && mvol <= 100) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SOURCE@ %d%% && wpctl set-mute @DEFAULT_AUDIO_SOURCE@ %d",
                     mvol, mmuted ? 1 : 0);
            spawn_cmd(cmd);
            g_sound.mic_vol = mvol;
            g_sound.mic_muted = (mmuted != 0);
            g_sound.mic_present = true;
        }
        return;
    }
    if (!g_alsa_mx || !g_alsa_elem) return;
    g_audio_restored = true;
    char v[64] = "";
    if (!read_small_file("/etc/fioren-audio", v, sizeof(v)) || !v[0]) return;
    int vol = -1, muted = 0, mvol = -1, mmuted = 0;
    int n = sscanf(v, "%d %d %d %d", &vol, &muted, &mvol, &mmuted);
    if (n < 2) return;
    if (vol >= 0 && vol <= 100) {
        alsa_set_playback_pct(vol);
        if (snd_mixer_selem_has_playback_switch(g_alsa_elem))
            snd_mixer_selem_set_playback_switch_all(g_alsa_elem, muted ? 0 : 1);
    }
    if (n >= 4 && mvol >= 0 && mvol <= 100 && g_alsa_cap_elem &&
        snd_mixer_selem_has_capture_volume(g_alsa_cap_elem)) {
        long vmin = 0, vmax = 100;
        snd_mixer_selem_get_capture_volume_range(g_alsa_cap_elem, &vmin, &vmax);
        if (vmax > vmin) {
            long nv = vmin + (long)llround((double)(vmax - vmin) * (double)mvol / 100.0);
            snd_mixer_selem_set_capture_volume_all(g_alsa_cap_elem, nv);
        }
        if (snd_mixer_selem_has_capture_switch(g_alsa_cap_elem))
            snd_mixer_selem_set_capture_switch_all(g_alsa_cap_elem, mmuted ? 0 : 1);
    }
    alsa_read_state();
}

static void cc_restore_bt(void);
static void cc_restore_charge_limit(void);
static void cc_tick_charge_soak(void);

static void alsa_handle_events(void) {
    if (!g_alsa_mx) return;
    int old_vol = g_sound.vol, old_mv = g_sound.mic_vol;
    bool old_muted = g_sound.muted, old_mm = g_sound.mic_muted;
    if (snd_mixer_handle_events(g_alsa_mx) < 0) {
        alsa_close();
        g_alsa_retry_at = anim_now_sec() + 2.0;
        return;
    }
    if (pw_sock_ready()) {
        if (!pw_read_sink())
            return;
        if (g_sound.vol != old_vol || g_sound.muted != old_muted) {
            if (g_audio_restored && (anim_now_sec() - g_start_mono) > 3.0) save_audio_state();
            g_dirty = true;
            osd_show_volume(g_sound.vol, g_sound.muted);
        }
        return;
    }
    if (!alsa_read_state()) {
        alsa_close();
        g_alsa_retry_at = anim_now_sec() + 2.0;
        return;
    }
    if (g_sound.vol != old_vol || g_sound.muted != old_muted) {
        if (g_audio_restored && (anim_now_sec() - g_start_mono) > 3.0) save_audio_state();
        g_dirty = true;
        osd_show_volume(g_sound.vol, g_sound.muted);
    } else if (g_sound.mic_present && (g_sound.mic_vol != old_mv || g_sound.mic_muted != old_mm)) {
        if (g_audio_restored && (anim_now_sec() - g_start_mono) > 3.0) save_audio_state();
        if (g_sound_hover) g_dirty = true;
        osd_show_mic(g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0, g_sound.mic_muted);
    }
}

static void update_sound(void) {
    alsa_open(); /* keep ALSA mixer fd open for instant hardware wakeups */
    if (pw_sock_ready()) {
        restore_audio_state();
        pw_read_state();
        return;
    }
    if (g_alsa_mx) {
        restore_audio_state();
        alsa_read_state();
    }
}

static void toggle_sound_mute(void) {
    if (pw_sock_ready()) {
        spawn_cmd("wpctl set-mute @DEFAULT_AUDIO_SINK@ toggle");
        g_sound.muted = !g_sound.muted;
        save_audio_state();
        g_dirty = true;
        osd_show_volume(g_sound.vol >= 0 ? g_sound.vol : 0, g_sound.muted);
    } else if (alsa_open() && snd_mixer_selem_has_playback_switch(g_alsa_elem)) {
        int sw = 1;
        snd_mixer_selem_get_playback_switch(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &sw);
        sw = !sw;
        snd_mixer_selem_set_playback_switch_all(g_alsa_elem, sw);
        if (sw) {
            alsa_unmute_sub(g_alsa_mx, "Speaker");
            alsa_unmute_sub(g_alsa_mx, "Headphone");
        }
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
        osd_show_volume(g_sound.vol, g_sound.muted);
    }
}

static void adjust_sound_vol(int delta_pct) {
    if (pw_sock_ready()) {
        int cur = g_sound.vol >= 0 ? g_sound.vol : 0;
        int np = cur + delta_pct;
        if (np < 0) np = 0;
        if (np > 100) np = 100;
        char cmd[128];
        if (delta_pct > 0 && g_sound.muted) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0 && wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %d%%",
                     np);
            g_sound.muted = false;
        } else {
            snprintf(cmd, sizeof(cmd), "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %d%%", np);
        }
        spawn_cmd(cmd);
        g_sound.vol = np;
        save_audio_state();
        g_dirty = true;
        osd_show_volume(g_sound.vol, g_sound.muted);
    } else if (alsa_open()) {
        alsa_read_state();
        int sw = 1;
        bool has_sw = snd_mixer_selem_has_playback_switch(g_alsa_elem);
        if (has_sw)
            snd_mixer_selem_get_playback_switch(g_alsa_elem, SND_MIXER_SCHN_FRONT_LEFT, &sw);
        int np = g_sound.vol + delta_pct;
        if (np < 0) np = 0;
        if (np > 100) np = 100;
        alsa_set_playback_pct(np);
        if (delta_pct > 0 && has_sw && !sw) {
            snd_mixer_selem_set_playback_switch_all(g_alsa_elem, 1);
            alsa_unmute_sub(g_alsa_mx, "Speaker");
            alsa_unmute_sub(g_alsa_mx, "Headphone");
        }
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
        osd_show_volume(g_sound.vol, g_sound.muted);
    }
}

static void toggle_mic_mute(void) {
    if (pw_sock_ready()) {
        spawn_cmd("wpctl set-mute @DEFAULT_AUDIO_SOURCE@ toggle");
        g_sound.mic_muted = !g_sound.mic_muted;
        g_sound.mic_present = true;
        save_audio_state();
        g_dirty = true;
        osd_show_mic(g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0, g_sound.mic_muted);
    } else if (alsa_open() && g_alsa_cap_elem && snd_mixer_selem_has_capture_switch(g_alsa_cap_elem)) {
        int sw = 1;
        snd_mixer_selem_get_capture_switch(g_alsa_cap_elem, SND_MIXER_SCHN_FRONT_LEFT, &sw);
        sw = !sw;
        snd_mixer_selem_set_capture_switch_all(g_alsa_cap_elem, sw);
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
        osd_show_mic(g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0, g_sound.mic_muted);
    }
}

static void adjust_mic_vol(int delta_pct) {
    if (pw_sock_ready()) {
        int cur = g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0;
        int np = cur + delta_pct;
        if (np < 0) np = 0;
        if (np > 100) np = 100;
        char cmd[128];
        if (delta_pct > 0 && g_sound.mic_muted) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 0 && wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SOURCE@ %d%%",
                     np);
            g_sound.mic_muted = false;
        } else {
            snprintf(cmd, sizeof(cmd), "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SOURCE@ %d%%", np);
        }
        spawn_cmd(cmd);
        g_sound.mic_vol = np;
        g_sound.mic_present = true;
        save_audio_state();
        g_dirty = true;
        osd_show_mic(g_sound.mic_vol, g_sound.mic_muted);
    } else if (alsa_open() && g_alsa_cap_elem && snd_mixer_selem_has_capture_volume(g_alsa_cap_elem)) {
        long vmin = 0, vmax = 100, vcur = 0;
        snd_mixer_selem_get_capture_volume_range(g_alsa_cap_elem, &vmin, &vmax);
        snd_mixer_selem_get_capture_volume(g_alsa_cap_elem, SND_MIXER_SCHN_FRONT_LEFT, &vcur);
        int sw = 1;
        bool has_sw = snd_mixer_selem_has_capture_switch(g_alsa_cap_elem);
        if (has_sw)
            snd_mixer_selem_get_capture_switch(g_alsa_cap_elem, SND_MIXER_SCHN_FRONT_LEFT, &sw);
        if (vmax > vmin) {
            long step = (long)llround((double)(vmax - vmin) * (double)delta_pct / 100.0);
            if (step == 0) step = delta_pct > 0 ? 1 : -1;
            long nv = vcur + step;
            if (nv < vmin) nv = vmin;
            if (nv > vmax) nv = vmax;
            snd_mixer_selem_set_capture_volume_all(g_alsa_cap_elem, nv);
            if (delta_pct > 0 && has_sw && !sw)
                snd_mixer_selem_set_capture_switch_all(g_alsa_cap_elem, 1);
        }
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
        osd_show_mic(g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0, g_sound.mic_muted);
    }
}

static void adjust_backlight(int delta_pct) {
    if (!g_bl.present) return;
    char bp[384], mp[384], v1[32], v2[32];
    snprintf(bp, sizeof(bp), "%s/brightness", g_bl.dir);
    snprintf(mp, sizeof(mp), "%s/max_brightness", g_bl.dir);
    if (!read_small_file(bp, v1, sizeof(v1))) return;
    long mx = g_bl.max_raw;
    if (mx <= 0) {
        if (!read_small_file(mp, v2, sizeof(v2))) return;
        mx = strtol(v2, NULL, 10);
        g_bl.max_raw = mx;
    }
    long cur = strtol(v1, NULL, 10);
    if (mx <= 0) return;
    long step = (long)llround((double)mx * (double)delta_pct / 100.0);
    if (step == 0) step = delta_pct > 0 ? 1 : -1;
    long nv = cur + step;
    long lo = mx / 100;
    if (lo < 1) lo = 1;
    if (nv < lo) nv = lo;
    if (nv > mx) nv = mx;
    FILE *f = fopen(bp, "w");
    if (f) {
        fprintf(f, "%ld\n", nv);
        fclose(f);
        g_bl.pct = (int)lround((double)nv * 100.0 / (double)mx);
        save_backlight_state(g_bl.pct);
        g_dirty = true;
        osd_show_brightness(g_bl.pct);
    } else {
        fprintf(stderr, "fioren-bar: cannot write %s: %s\n", bp, strerror(errno));
    }
}

static void set_sound_vol_pct(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pw_sock_ready()) {
        if (pct == g_sound.vol && (pct == 0 || !g_sound.muted))
            return;
        char cmd[128];
        if (pct > 0 && g_sound.muted) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-mute @DEFAULT_AUDIO_SINK@ 0 && wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %d%%",
                     pct);
            g_sound.muted = false;
        } else {
            snprintf(cmd, sizeof(cmd), "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SINK@ %d%%", pct);
        }
        spawn_cmd(cmd);
        g_sound.vol = pct;
        save_audio_state();
        g_dirty = true;
    } else if (alsa_open()) {
        alsa_set_playback_pct(pct);
        if (pct > 0 && snd_mixer_selem_has_playback_switch(g_alsa_elem)) {
            snd_mixer_selem_set_playback_switch_all(g_alsa_elem, 1);
            alsa_unmute_sub(g_alsa_mx, "Speaker");
            alsa_unmute_sub(g_alsa_mx, "Headphone");
        }
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
    }
}

static void set_mic_vol_pct(int pct) {
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pw_sock_ready()) {
        if (pct == g_sound.mic_vol && (pct == 0 || !g_sound.mic_muted))
            return;
        char cmd[128];
        if (pct > 0 && g_sound.mic_muted) {
            snprintf(cmd, sizeof(cmd),
                     "wpctl set-mute @DEFAULT_AUDIO_SOURCE@ 0 && wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SOURCE@ %d%%",
                     pct);
            g_sound.mic_muted = false;
        } else {
            snprintf(cmd, sizeof(cmd), "wpctl set-volume -l 1.0 @DEFAULT_AUDIO_SOURCE@ %d%%", pct);
        }
        spawn_cmd(cmd);
        g_sound.mic_vol = pct;
        g_sound.mic_present = true;
        save_audio_state();
        g_dirty = true;
    } else if (alsa_open() && g_alsa_cap_elem && snd_mixer_selem_has_capture_volume(g_alsa_cap_elem)) {
        long vmin = 0, vmax = 100;
        snd_mixer_selem_get_capture_volume_range(g_alsa_cap_elem, &vmin, &vmax);
        if (vmax > vmin) {
            long nv = vmin + (long)llround((double)(vmax - vmin) * (double)pct / 100.0);
            snd_mixer_selem_set_capture_volume_all(g_alsa_cap_elem, nv);
            if (pct > 0 && snd_mixer_selem_has_capture_switch(g_alsa_cap_elem))
                snd_mixer_selem_set_capture_switch_all(g_alsa_cap_elem, 1);
        }
        alsa_read_state();
        save_audio_state();
        g_dirty = true;
    }
}

static void set_backlight_pct(int pct) {
    if (!g_bl.present) return;
    if (pct < 1) pct = 1;
    if (pct > 100) pct = 100;
    if (pct == g_bl.pct) return;
    long mx = g_bl.max_raw;
    if (mx <= 0) return;
    long nv = (long)llround((double)mx * (double)pct / 100.0);
    if (nv < 1) nv = 1;
    if (nv > mx) nv = mx;
    char bp[384];
    snprintf(bp, sizeof(bp), "%s/brightness", g_bl.dir);
    FILE *f = fopen(bp, "w");
    if (f) {
        fprintf(f, "%ld\n", nv);
        fclose(f);
        g_bl.pct = (int)lround((double)nv * 100.0 / (double)mx);
        save_backlight_state(g_bl.pct);
        g_dirty = true;
    }
}

/* ---- MPRIS media (playerctl -F) & on-demand cava visualizer ---- */

static void truncate_utf8_cp(const char *src, char *dst, size_t dst_cap, int max_cp, int keep_cp) {
    if (dst_cap < 5) {
        if (dst_cap > 0) dst[0] = 0;
        return;
    }
    int count = 0;
    const unsigned char *p = (const unsigned char *)src;
    while (*p) {
        if ((*p & 0xC0) != 0x80) count++;
        p++;
    }
    if (count <= max_cp) {
        snprintf(dst, dst_cap, "%s", src);
        return;
    }
    int cp = 0;
    size_t i = 0;
    p = (const unsigned char *)src;
    while (*p && i + 4 < dst_cap) {
        if ((*p & 0xC0) != 0x80) {
            if (cp == keep_cp) break;
            cp++;
        }
        dst[i++] = (char)*p++;
    }
    dst[i++] = '.';
    dst[i++] = '.';
    dst[i++] = '.';
    dst[i] = 0;
}

static bool has_audio_daemon_sock(const char **out_method) {
    static double cached_ts = -10.0;
    static bool cached_ok = false;
    static const char *cached_method = NULL;
    double now = anim_now_sec();
    if (now - cached_ts < 3.0) {
        if (cached_ok && out_method) *out_method = cached_method;
        return cached_ok;
    }
    cached_ts = now;
    cached_ok = false;
    cached_method = NULL;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !rt[0]) return false;
    char p[256];
    snprintf(p, sizeof(p), "%s/pipewire-0", rt);
    if (access(p, F_OK) == 0) {
        cached_ok = true;
        cached_method = "pipewire";
        if (out_method) *out_method = cached_method;
        return true;
    }
    snprintf(p, sizeof(p), "%s/pulse/native", rt);
    if (access(p, F_OK) == 0) {
        cached_ok = true;
        cached_method = "pulse";
        if (out_method) *out_method = cached_method;
        return true;
    }
    return false;
}

static void cava_stop(void) {
    if (g_cava_fd >= 0) {
        close(g_cava_fd);
        g_cava_fd = -1;
    }
    if (g_cava_pid > 0) {
        reap_child_bounded(g_cava_pid);
        g_cava_pid = -1;
    }
    if (g_cava_conf[0]) {
        unlink(g_cava_conf);
        g_cava_conf[0] = 0;
    }
    g_cava_len = 0;
    g_cava_live = false;
    memset(g_cava_bars, 0, sizeof(g_cava_bars));
}

static bool cmd_in_path(const char *cmd, char *out, size_t cap) {
    const char *path = getenv("PATH");
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin";
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char p[512];
        snprintf(p, sizeof(p), "%s/%s", dir, cmd);
        if (access(p, X_OK) == 0) {
            if (out && cap > 0) snprintf(out, cap, "%.*s", (int)(cap - 1), p);
            return true;
        }
    }
    return false;
}

static bool bar_panel_open(void);

static void cava_sync(void) {
    /* Fast path: zero syscalls on every main-loop iteration when no media is active. */
    if (!g_media.active && g_cava_fd < 0 && !g_cava_live && !g_cava_show)
        return;

    if (g_has_cava < 0)
        g_has_cava = cmd_in_path("cava", NULL, 0) ? 1 : 0;
    const char *method = NULL;
    bool has_sock = (g_has_cava == 1) && has_audio_daemon_sock(&method);
    bool want_live = (g_media.active && g_media.playing && has_sock &&
                      !g_sound.muted && !bar_panel_open());

    if (want_live) {
        g_cava_show = true;
        if (g_cava_fd >= 0 || anim_now_sec() < g_cava_retry_at)
            return;
        char cname[64];
        snprintf(cname, sizeof(cname), "fioren-bar-cava-%ld.conf", (long)getpid());
        bar_runtime_path(cname, g_cava_conf, sizeof(g_cava_conf));
        int cfd = open(g_cava_conf, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        FILE *cf = (cfd >= 0) ? fdopen(cfd, "w") : NULL;
        if (!cf) {
            if (cfd >= 0) close(cfd);
            g_cava_conf[0] = 0;
            g_cava_retry_at = anim_now_sec() + 10.0;
            return;
        }
        /* Exact Arch WaybarCava2.sh config (10 stereo bars folded to 9) */
        fprintf(cf,
            "[general]\n"
            "framerate = %d\n"
            "bars = 10\n"
            "sleep_timer = 2\n"
            "higher_cutoff_freq = 6000\n\n"
            "[input]\n"
            "method = %s\n"
            "source = auto\n\n"
            "[output]\n"
            "method = raw\n"
            "raw_target = /dev/stdout\n"
            "data_format = ascii\n"
            "ascii_max_range = 7\n"
            "channels = stereo\n", g_cfg.cava_fps, method);
        g_cava_fps_cur = g_cfg.cava_fps;
        fclose(cf);

        int pfd[2];
        if (pipe2(pfd, O_CLOEXEC) < 0) {
            unlink(g_cava_conf);
            g_cava_conf[0] = 0;
            g_cava_retry_at = anim_now_sec() + 10.0;
            return;
        }
        pid_t pid = fork();
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            signal(SIGPIPE, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            dup2(pfd[1], STDOUT_FILENO);
            int devnull = open("/dev/null", O_WRONLY);
            if (devnull >= 0) {
                dup2(devnull, STDERR_FILENO);
                close(devnull);
            }
            close(pfd[0]);
            close(pfd[1]);
            execvp("cava", (char *const[]){ "cava", "-p", g_cava_conf, NULL });
            _exit(127);
        }
        close(pfd[1]);
        if (pid < 0) {
            close(pfd[0]);
            unlink(g_cava_conf);
            g_cava_conf[0] = 0;
            g_cava_retry_at = anim_now_sec() + 10.0;
            return;
        }
        fcntl(pfd[0], F_SETFL, fcntl(pfd[0], F_GETFL, 0) | O_NONBLOCK);
        g_cava_fd = pfd[0];
        g_cava_pid = pid;
        g_cava_len = 0;
        g_cava_live = true;
        g_dirty = true;
    } else {
        if (g_cava_fd >= 0 || g_cava_live)
            cava_stop();
        bool want_flat = (g_media.active && (g_media.paused || g_sound.muted || bar_panel_open()) && has_sock);
        if (g_cava_show != want_flat) {
            g_cava_show = want_flat;
            memset(g_cava_bars, 0, sizeof(g_cava_bars));
            g_dirty = true;
        }
    }
}

static void cava_read(void) {
    if (g_cava_fd < 0) return;
    bool changed = false;
    while (1) {
        if (g_cava_len >= sizeof(g_cava_buf) - 1)
            g_cava_len = 0;
        ssize_t n = read(g_cava_fd, g_cava_buf + g_cava_len, sizeof(g_cava_buf) - 1 - g_cava_len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            cava_stop();
            g_cava_show = false;
            g_cava_retry_at = anim_now_sec() + 10.0;
            g_dirty = true;
            return;
        }
        if (n == 0) {
            cava_stop();
            g_cava_show = false;
            g_cava_retry_at = anim_now_sec() + 10.0;
            g_dirty = true;
            return;
        }
        g_cava_len += (size_t)n;
        g_cava_buf[g_cava_len] = 0;
        char *start = g_cava_buf, *nl;
        while ((nl = strchr(start, '\n'))) {
            *nl = 0;
            int raw[10] = {0};
            int cnt = 0;
            char *p = start;
            while (*p && cnt < 10) {
                if (isdigit((unsigned char)*p)) {
                    int v = (int)strtol(p, &p, 10);
                    if (v < 0) v = 0;
                    if (v > 7) v = 7;
                    raw[cnt++] = v;
                } else {
                    p++;
                }
            }
            if (cnt >= CAVA_BARS) {
                int folded[CAVA_BARS];
                if (cnt == 10) {
                    for (int i = 0; i < 4; i++) folded[i] = raw[i];
                    folded[4] = raw[4] > raw[5] ? raw[4] : raw[5];
                    for (int i = 5; i < CAVA_BARS; i++) folded[i] = raw[i + 1];
                } else {
                    for (int i = 0; i < CAVA_BARS; i++) folded[i] = raw[i];
                }
                for (int i = 0; i < CAVA_BARS; i++) {
                    if (g_cava_bars[i] != folded[i]) {
                        g_cava_bars[i] = folded[i];
                        changed = true;
                    }
                }
            }
            start = nl + 1;
        }
        size_t rem = strlen(start);
        if (start != g_cava_buf) {
            memmove(g_cava_buf, start, rem + 1);
            g_cava_len = rem;
        }
    }
    if (changed && !bar_panel_open()) g_dirty = true;
}

static void media_recompute_active(void) {
    bool playing = !strcmp(g_media.status, "Playing");
    bool paused = !strcmp(g_media.status, "Paused");
    char mp[256];
    manual_pause_path(mp, sizeof(mp));
    if (g_media.paused && playing)
        unlink(mp);
    bool manual = paused && (access(mp, F_OK) == 0);
    bool active = playing || manual;
    if (g_media.active != active || g_media.playing != playing || g_media.paused != paused) {
        g_media.active = active;
        g_media.playing = playing;
        g_media.paused = paused;
        g_dirty = true;
    }
    cava_sync();
}

static void pctl_stop(void) {
    if (g_pctl_fd >= 0) {
        close(g_pctl_fd);
        g_pctl_fd = -1;
    }
    if (g_pctl_pid > 0) {
        reap_child_bounded(g_pctl_pid);
        g_pctl_pid = -1;
    }
    g_pctl_len = 0;
}

static void pctl_connect(void) {
    if (g_pctl_fd >= 0 || anim_now_sec() < g_pctl_retry_at)
        return;
    char pctl_bin[256] = "";
    if (!cmd_in_path("playerctl", pctl_bin, sizeof(pctl_bin))) {
        g_pctl_retry_at = anim_now_sec() + 15.0;
        return;
    }
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) < 0) {
        g_pctl_retry_at = anim_now_sec() + 5.0;
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) {
            dup2(devnull, STDERR_FILENO);
            close(devnull);
        }
        close(pfd[0]);
        close(pfd[1]);
        execlp("playerctl", "playerctl", "-a", "metadata",
               "--format", "{{status}}\t{{artist}}\t{{title}}\t{{mpris:artUrl}}\t{{mpris:length}}",
               "-F", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    if (pid < 0) {
        close(pfd[0]);
        g_pctl_retry_at = anim_now_sec() + 5.0;
        return;
    }
    fcntl(pfd[0], F_SETFL, fcntl(pfd[0], F_GETFL, 0) | O_NONBLOCK);
    g_pctl_fd = pfd[0];
    g_pctl_pid = pid;
    g_pctl_len = 0;
}

static void pctl_handle_line(const char *line) {
    char status[24] = "", artist[128] = "", title[192] = "", art_url[512] = "";
    int64_t len_us = 0;
    const char *cols[5] = {0};
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", line);
    cols[0] = copy;
    int ci = 1;
    for (char *p = copy; *p && ci < 5; p++) {
        if (*p == '\t') { *p = 0; cols[ci++] = p + 1; }
    }
    snprintf(status, sizeof(status), "%.23s", cols[0]);
    if (ci >= 2) snprintf(artist, sizeof(artist), "%.127s", cols[1]);
    if (ci >= 3) snprintf(title, sizeof(title), "%.191s", cols[2]);
    if (ci >= 4) snprintf(art_url, sizeof(art_url), "%.511s", cols[3]);
    if (ci >= 5 && cols[4][0]) len_us = strtoll(cols[4], NULL, 10);

    char short_art[96], short_ttl[128];
    truncate_utf8_cp(artist, short_art, sizeof(short_art), 22, 19);
    truncate_utf8_cp(title, short_ttl, sizeof(short_ttl), 14, 11);

    if (strcmp(g_media.status, status) != 0 ||
        strcmp(g_media.artist, short_art) != 0 ||
        strcmp(g_media.title, short_ttl) != 0 ||
        strcmp(g_media.full_artist, artist) != 0 ||
        strcmp(g_media.full_title, title) != 0 ||
        strcmp(g_media.art_url, art_url) != 0 ||
        g_media.length_us != len_us) {
        snprintf(g_media.status, sizeof(g_media.status), "%s", status);
        snprintf(g_media.artist, sizeof(g_media.artist), "%s", short_art);
        snprintf(g_media.title, sizeof(g_media.title), "%s", short_ttl);
        snprintf(g_media.full_artist, sizeof(g_media.full_artist), "%s", artist);
        snprintf(g_media.full_title, sizeof(g_media.full_title), "%s", title);
        if (strcmp(g_media.art_url, art_url) != 0) {
            snprintf(g_media.art_url, sizeof(g_media.art_url), "%s", art_url);
            g_media_art_failed_url[0] = 0;
        }
        g_media.length_us = len_us;
        g_dirty = true;
    }
    media_recompute_active();
}

static void pctl_read(void) {
    if (g_pctl_fd < 0) return;
    while (1) {
        if (g_pctl_len >= sizeof(g_pctl_buf) - 1)
            g_pctl_len = 0;
        ssize_t n = read(g_pctl_fd, g_pctl_buf + g_pctl_len, sizeof(g_pctl_buf) - 1 - g_pctl_len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            pctl_stop();
            g_pctl_retry_at = anim_now_sec() + 5.0;
            memset(&g_media, 0, sizeof(g_media));
            cava_sync();
            g_dirty = true;
            return;
        }
        if (n == 0) {
            pctl_stop();
            g_pctl_retry_at = anim_now_sec() + 5.0;
            memset(&g_media, 0, sizeof(g_media));
            cava_sync();
            g_dirty = true;
            return;
        }
        g_pctl_len += (size_t)n;
        g_pctl_buf[g_pctl_len] = 0;
        char *start = g_pctl_buf, *nl;
        while ((nl = strchr(start, '\n'))) {
            *nl = 0;
            size_t len = strlen(start);
            while (len > 0 && start[len - 1] == '\r') start[--len] = 0;
            pctl_handle_line(start);
            start = nl + 1;
        }
        size_t rem = strlen(start);
        if (start != g_pctl_buf) {
            memmove(g_pctl_buf, start, rem + 1);
            g_pctl_len = rem;
        }
    }
}

static void toggle_media_playpause(void) {
    if (!cmd_in_path("playerctl", NULL, 0)) return;
    char mp[256];
    manual_pause_path(mp, sizeof(mp));
    if (g_media.playing) {
        int fd = open(mp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (fd >= 0) close(fd);
        spawn_cmd("playerctl play-pause");
    } else {
        unlink(mp);
        spawn_cmd("playerctl play-pause");
    }
}

/* ---- Progressive PIPC/1 client ---- */

static void ipc_disconnect(void) {
    if (g_ipc_fd >= 0) {
        close(g_ipc_fd);
        g_ipc_fd = -1;
    }
    g_ipc_len = 0;
    g_ipc_retry_at = anim_now_sec() + 2.0;
}

static void ipc_send_cmd(const char *cmd) {
    if (!cmd || !cmd[0]) return;
    size_t len = strlen(cmd);
    if (g_ipc_fd >= 0) {
        size_t off = 0;
        int tries = 0;
        while (off < len && tries < 10) {
            ssize_t n = send(g_ipc_fd, cmd + off, len - off, MSG_NOSIGNAL);
            if (n > 0) { off += (size_t)n; continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                struct pollfd p = { .fd = g_ipc_fd, .events = POLLOUT };
                if (poll(&p, 1, 15) > 0) { tries++; continue; }
            }
            ipc_disconnect();
            break;
        }
        if (off == len) return;
    }
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (pipc_socket_path(path, sizeof(path), NULL) < 0)
        return;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        ssize_t ignored = write(fd, cmd, len);
        (void)ignored;
        char tmp[512];
        struct pollfd p = { .fd = fd, .events = POLLIN };
        if (poll(&p, 1, 120) > 0) {
            ssize_t rn = read(fd, tmp, sizeof(tmp) - 1);
            if (rn > 0) {
                tmp[rn] = 0;
                if (strstr(tmp, "\"ok\":false"))
                    fprintf(stderr, "fioren-bar: ipc error: %s -> %s\n", cmd, tmp);
            }
        }
    }
    close(fd);
}

static void ipc_connect_watch(void) {
    char path[sizeof(((struct sockaddr_un *)0)->sun_path)];
    if (g_ipc_fd >= 0 || anim_now_sec() < g_ipc_retry_at)
        return;
    if (pipc_socket_path(path, sizeof(path), NULL) < 0)
        return;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        g_ipc_retry_at = anim_now_sec() + 2.0;
        return;
    }
    const char *req = "watch tag rootimage mode\n";
    if (write(fd, req, strlen(req)) < 0) {
        close(fd);
        g_ipc_retry_at = anim_now_sec() + 2.0;
        return;
    }
    g_ipc_fd = fd;
    g_ipc_len = 0;
    if (g_pal_ipc_cmd[0])
        ipc_send_cmd(g_pal_ipc_cmd);
}

static void ipc_handle_line(const char *line) {
    char ev[32];
    if (!pipc_json_get(line, "event", ev, sizeof(ev))) {
        char okb[16];
        if (pipc_json_get(line, "ok", okb, sizeof(okb)) && !strcmp(okb, "false"))
            fprintf(stderr, "fioren-bar: ipc reply error: %s\n", line);
        return;
    }
    if (!strcmp(ev, "mode")) {
        char mv[32];
        if (pipc_json_get(line, "mode", mv, sizeof(mv))) {
            bool is3d = (strstr(mv, "orb") != NULL || strstr(mv, "3d") != NULL);
            if (is3d != g_cc_3d_mode) {
                g_cc_3d_mode = is3d;
                g_dirty = true;
            }
        }
        return;
    }
    if (!strcmp(ev, "rootimage")) {
        char wp[384] = "";
        bool got = pipc_json_get(line, "path", wp, sizeof(wp));
        if (!g_wp_restored_once) {
            g_wp_restored_once = true;
            char saved[384];
            if (read_small_file("/etc/fioren-wallpaper", saved, sizeof(saved)) &&
                saved[0] && strpbrk(saved, "\r\n") == NULL && access(saved, R_OK) == 0) {
                if (!got || strcmp(saved, wp) != 0) {
                    snprintf(g_ipc_wp_path, sizeof(g_ipc_wp_path), "%s", saved);
                    char cmd[420];
                    snprintf(cmd, sizeof(cmd), "rootimage %s\n", saved);
                    ipc_send_cmd(cmd);
                    return;
                }
                snprintf(g_ipc_wp_path, sizeof(g_ipc_wp_path), "%s", wp);
                return;
            }
        }
        if (got && wp[0] && strcmp(wp, g_ipc_wp_path) != 0) {
            snprintf(g_ipc_wp_path, sizeof(g_ipc_wp_path), "%s", wp);
            g_reload = 1;
        }
        return;
    }
    if (!strcmp(ev, "tag")) {
        char buf[32];
        if (!pipc_json_get(line, "tag", buf, sizeof(buf))) return;
        int t = atoi(buf);
        if (t < 1 || t > MAX_TAGS) return;
        TagInfo *ti = &g_tags[t - 1];
        if (pipc_json_get(line, "tags", buf, sizeof(buf))) {
            int n = atoi(buf);
            if (n > 0 && n <= MAX_TAGS) g_num_tags = n;
        }
        bool act = pipc_json_get(line, "active", buf, sizeof(buf)) && !strcmp(buf, "true");
        bool urg = pipc_json_get(line, "urgent", buf, sizeof(buf)) && !strcmp(buf, "true");
        int win = pipc_json_get(line, "windows", buf, sizeof(buf)) ? atoi(buf) : 0;
        if (ti->active != act || ti->urgent != urg || ti->windows != win) {
            ti->active = act;
            ti->urgent = urg;
            ti->windows = win;
            anim_set_target_dur(&g_ws_act[t - 1], act ? 1.0 : 0.0,
                                act ? g_cfg.ws_anim_open : g_cfg.ws_anim_close);
            g_dirty = true;
        }
    }
}

static void ipc_read(void) {
    if (g_ipc_fd < 0) return;
    while (1) {
        if (g_ipc_len >= sizeof(g_ipc_buf) - 1)
            g_ipc_len = 0;
        ssize_t n = read(g_ipc_fd, g_ipc_buf + g_ipc_len, sizeof(g_ipc_buf) - 1 - g_ipc_len);
        if (n < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            ipc_disconnect();
            return;
        }
        if (n == 0) {
            ipc_disconnect();
            return;
        }
        g_ipc_len += (size_t)n;
        g_ipc_buf[g_ipc_len] = 0;
        char *start = g_ipc_buf, *nl;
        while ((nl = strchr(start, '\n'))) {
            *nl = 0;
            ipc_handle_line(start);
            /* ipc_handle_line may call ipc_send_cmd -> ipc_disconnect on write error. */
            if (g_ipc_fd < 0) return;
            start = nl + 1;
        }
        size_t rem = strlen(start);
        if (start != g_ipc_buf) {
            memmove(g_ipc_buf, start, rem + 1);
            g_ipc_len = rem;
        }
    }
}

/* ---- Rendering helpers ---- */

static void rounded_rect(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (r > w * 0.5) r = w * 0.5;
    if (r > h * 0.5) r = h * 0.5;
    cairo_new_sub_path(cr);
    cairo_arc(cr, x + w - r, y + r, r, -M_PI * 0.5, 0);
    cairo_arc(cr, x + w - r, y + h - r, r, 0, M_PI * 0.5);
    cairo_arc(cr, x + r, y + h - r, r, M_PI * 0.5, M_PI);
    cairo_arc(cr, x + r, y + r, r, M_PI, 1.5 * M_PI);
    cairo_close_path(cr);
}

static void set_color(cairo_t *cr, Color c) {
    cairo_set_source_rgba(cr, c.r, c.g, c.b, c.a);
}

static PangoLayout *make_layout_styled(cairo_t *cr, const char *text, const char *family,
                                       PangoWeight weight, PangoStyle style, double px_size,
                                       int *out_w, int *out_h) {
    PangoLayout *l = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_new();
    pango_font_description_set_family(desc, family);
    pango_font_description_set_weight(desc, weight);
    pango_font_description_set_style(desc, style);
    pango_font_description_set_absolute_size(desc, px_size * PANGO_SCALE);
    pango_layout_set_font_description(l, desc);
    pango_font_description_free(desc);
    pango_layout_set_text(l, text, -1);
    PangoRectangle ink;
    pango_layout_get_pixel_extents(l, &ink, NULL);
    if (out_w) *out_w = ink.width;
    if (out_h) *out_h = ink.height;
    return l;
}

static PangoLayout *make_layout(cairo_t *cr, const char *text, const char *family,
                                PangoWeight weight, double px_size, int *out_w, int *out_h) {
    return make_layout_styled(cr, text, family, weight, PANGO_STYLE_NORMAL, px_size, out_w, out_h);
}

static void draw_layout_center(cairo_t *cr, PangoLayout *l, double cx, double cy, Color c) {
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double iw = (double)ink.width / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    set_color(cr, c);
    cairo_move_to(cr, cx - (ix + iw * 0.5), cy - (iy + ih * 0.5));
    pango_cairo_show_layout(cr, l);
}

static void draw_layout_left_vcenter(cairo_t *cr, PangoLayout *l, double x, double cy, Color c) {
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    set_color(cr, c);
    cairo_move_to(cr, x - ix, cy - (iy + ih * 0.5));
    pango_cairo_show_layout(cr, l);
}

static void ln_switch_mode(int mode);
static void ln_close(void);
static void nt_wake_main(void);
static void ipc_send_cmd(const char *cmd);
static void pal_refresh(void);
#define WP_PANEL_W 648.0
#define WP_PANEL_H 184.0
#define CLIP_PANEL_W 680.0
#define CLIP_PANEL_H 344.0
#define CC_PANEL_W 648.0
#define CC_PANEL_H 342.0
static void draw_control_body(cairo_t *cr, double x, double y, double w, double h, double a);
static void cc_apply_slider_x(int which, double ptr_x);
static void cc_expand_group(int gidx);
static void cc_collapse_group(void);
static void cc_reset_notif_anims(void);
static void cc_toggle_body_expand(uint32_t id);
static void cc_scroll_by(double dy);
static bool cc_is_notif_col(double x);
static void nt_hist_remove_id(uint32_t id);
static void nt_hist_clear_app(const char *app);
static void nt_hist_clear_all(void);
#define PWR_PANEL_W 496.0
#define PWR_PANEL_H 116.0
#define WIFI_PANEL_W 648.0
#define WIFI_PANEL_H 342.0
static void draw_power_body(cairo_t *cr, double x, double y, double w, double h, double a);
static void pwr_activate(int idx);
static void pwr_exec(int idx);
static void draw_wifi_body(cairo_t *cr, double x, double y, double w, double h, double a);
static void wf_on_open(void);
static void wf_tick(void);
#include <xkbcommon/xkbcommon.h>
static void wf_handle_keysym(xkb_keysym_t sym, const char *utf8);
static bool wf_handle_click(HitBox *h);
static void wf_scroll_by(int steps);
static void wf_toggle_radio(void);
static bool wf_portal_needed(void);
static bool wf_needs_frame(void);
static void wf_on_hover(HitBox *h);
static int wf_fill_pollfds(struct pollfd *pfds, int maxn, int out_slot[2]);
static void wf_job_read(int slot);
static void wf_job_stop(int slot);
static void media_draw_art(cairo_t *cr, double x, double y, double sz, double r, double a);
static void clip_panel_size(double *out_w, double *out_h);
#define PANEL_SCALE 1.18
static double ln_mode_w(int mode) {
    if (mode == 3) {
        double w = CLIP_PANEL_W, h = CLIP_PANEL_H;
        clip_panel_size(&w, &h);
        return w * PANEL_SCALE;
    }
    return ((mode == 6) ? WIFI_PANEL_W : ((mode == 5) ? PWR_PANEL_W : ((mode == 4) ? CC_PANEL_W : ((mode == 2) ? WP_PANEL_W : g_cfg.ln_width)))) * PANEL_SCALE;
}
static double ln_mode_h(int mode) {
    if (mode == 3) {
        double w = CLIP_PANEL_W, h = CLIP_PANEL_H;
        clip_panel_size(&w, &h);
        return h * PANEL_SCALE;
    }
    return ((mode == 6) ? WIFI_PANEL_H : ((mode == 5) ? PWR_PANEL_H : ((mode == 4) ? CC_PANEL_H : ((mode == 2) ? WP_PANEL_H : g_cfg.ln_body_h)))) * PANEL_SCALE;
}
#include "launcher.h"
#include "palette.h"
#include "wallpaper.h"
#include "clipboard.h"

static void media_art_free(void) {
    if (g_media_art_surf) {
        cairo_surface_destroy(g_media_art_surf);
        g_media_art_surf = NULL;
    }
    g_media_art_loaded_url[0] = 0;
    g_media_art_mtime = 0;
    if (g_media_art_pid > 0) {
        reap_child_bounded(g_media_art_pid);
        g_media_art_pid = -1;
    }
    g_media_art_start_ts = 0.0;
    g_media_art_fetch_url[0] = 0;
    char tmp[256];
    media_art_tmp_path(tmp, sizeof(tmp));
    unlink(tmp);
}

static int media_hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void media_url_decode(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        if (in[i] == '%' && media_hex_val(in[i + 1]) >= 0 && media_hex_val(in[i + 2]) >= 0) {
            out[o++] = (char)((media_hex_val(in[i + 1]) << 4) | media_hex_val(in[i + 2]));
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = 0;
}

static cairo_surface_t *media_decode_square_art(const char *path) {
    int iw = 0, ih = 0, comp = 0;
    unsigned char *src = stbi_load(path, &iw, &ih, &comp, 4);
    if (!src || iw <= 0 || ih <= 0 || iw > 32767 || ih > 32767) {
        if (src) stbi_image_free(src);
        return NULL;
    }
    const int dst_sz = 160;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dst_sz, dst_sz);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        stbi_image_free(src);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    if (!dst || stride <= 0) {
        cairo_surface_destroy(surf);
        stbi_image_free(src);
        return NULL;
    }

    /* Center-crop cover scale so 16:9 YouTube thumbnails fill square frames cleanly. */
    int side = iw < ih ? iw : ih;
    int sx0 = (iw - side) / 2;
    int sy0 = (ih - side) / 2;
    for (int y = 0; y < dst_sz; y++) {
        int sy = sy0 + (y * side) / dst_sz;
        uint32_t *row = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < dst_sz; x++) {
            int sx = sx0 + (x * side) / dst_sz;
            unsigned char *p = src + ((size_t)sy * (size_t)iw + (size_t)sx) * 4;
            uint32_t a = p[3];
            uint32_t r = (p[0] * a + 127) / 255;
            uint32_t g = (p[1] * a + 127) / 255;
            uint32_t b = (p[2] * a + 127) / 255;
            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
        }
    }
    cairo_surface_mark_dirty(surf);
    stbi_image_free(src);
    return surf;
}

static void media_art_ensure(void) {
    char art_tmp[256];
    media_art_tmp_path(art_tmp, sizeof(art_tmp));

    if (g_media_art_pid > 0) {
        int st = 0;
        pid_t wr = waitpid(g_media_art_pid, &st, WNOHANG);
        if (wr == g_media_art_pid) {
            g_media_art_pid = -1;
            g_media_art_start_ts = 0.0;
            if (WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
                !strcmp(g_media_art_fetch_url, g_media.art_url)) {
                cairo_surface_t *ns = media_decode_square_art(art_tmp);
                if (ns) {
                    if (g_media_art_surf) cairo_surface_destroy(g_media_art_surf);
                    g_media_art_surf = ns;
                    snprintf(g_media_art_loaded_url, sizeof(g_media_art_loaded_url), "%s", g_media_art_fetch_url);
                    g_dirty = true;
                } else {
                    snprintf(g_media_art_failed_url, sizeof(g_media_art_failed_url), "%s", g_media_art_fetch_url);
                }
            } else {
                snprintf(g_media_art_failed_url, sizeof(g_media_art_failed_url), "%s", g_media_art_fetch_url);
            }
            g_media_art_fetch_url[0] = 0;
        } else if (wr < 0 && errno == ECHILD) {
            /* Defensively reset PID slot if child disappeared unexpectedly. */
            g_media_art_pid = -1;
            g_media_art_start_ts = 0.0;
            g_media_art_fetch_url[0] = 0;
        } else if (wr == 0 && g_media_art_start_ts > 0.0 &&
                   (anim_now_sec() - g_media_art_start_ts) > 15.0) {
            reap_child_bounded(g_media_art_pid);
            g_media_art_pid = -1;
            g_media_art_start_ts = 0.0;
            snprintf(g_media_art_failed_url, sizeof(g_media_art_failed_url), "%s", g_media_art_fetch_url);
            g_media_art_fetch_url[0] = 0;
        }
    }

    if (!g_media.active || !g_media.art_url[0]) {
        if (g_media_art_surf) {
            cairo_surface_destroy(g_media_art_surf);
            g_media_art_surf = NULL;
            g_media_art_loaded_url[0] = 0;
            g_media_art_mtime = 0;
        }
        return;
    }

    if (!strncmp(g_media.art_url, "file://", 7)) {
        char path[512];
        media_url_decode(g_media.art_url + 7, path, sizeof(path));
        struct stat st;
        if (stat(path, &st) != 0) {
            if (g_media_art_surf) {
                cairo_surface_destroy(g_media_art_surf);
                g_media_art_surf = NULL;
                g_media_art_loaded_url[0] = 0;
            }
            return;
        }
        if (!strcmp(g_media_art_loaded_url, g_media.art_url) && g_media_art_mtime == st.st_mtime)
            return;
        cairo_surface_t *ns = media_decode_square_art(path);
        if (g_media_art_surf) cairo_surface_destroy(g_media_art_surf);
        g_media_art_surf = ns;
        snprintf(g_media_art_loaded_url, sizeof(g_media_art_loaded_url), "%s", g_media.art_url);
        g_media_art_mtime = st.st_mtime;
        return;
    }

    if (!strncmp(g_media.art_url, "http://", 7) || !strncmp(g_media.art_url, "https://", 8)) {
        if (!strcmp(g_media_art_loaded_url, g_media.art_url)) return;
        if (!strcmp(g_media_art_failed_url, g_media.art_url)) return;
        if (g_media_art_pid > 0) return;
        snprintf(g_media_art_fetch_url, sizeof(g_media_art_fetch_url), "%s", g_media.art_url);
        pid_t pid = fork();
        if (pid == 0) {
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            signal(SIGPIPE, SIG_IGN);
            signal(SIGCHLD, SIG_DFL);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0); dup2(dn, 1); dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            fioren_http_close_extra_fds();
            bool ok = fioren_http_download_atomic(
                g_media_art_fetch_url, art_tmp, "fioren-bar", 8 * 1024 * 1024, 5000);
            _exit(ok ? 0 : 1);
        }
        if (pid > 0) {
            g_media_art_pid = pid;
            g_media_art_start_ts = anim_now_sec();
        } else {
            g_media_art_fetch_url[0] = 0;
        }
        return;
    }

    if (g_media_art_surf) {
        cairo_surface_destroy(g_media_art_surf);
        g_media_art_surf = NULL;
        g_media_art_loaded_url[0] = 0;
    }
}

static void media_draw_art(cairo_t *cr, double x, double y, double sz, double r, double a) {
    /* Avoid spawning/statting album art while the card is already closing. */
    if (g_media_card_want)
        media_art_ensure();
    if (g_media_art_surf) {
        int sw = cairo_image_surface_get_width(g_media_art_surf);
        int sh = cairo_image_surface_get_height(g_media_art_surf);
        cairo_save(cr);
        rounded_rect(cr, x, y, sz, sz, r);
        cairo_clip(cr);
        cairo_translate(cr, x, y);
        cairo_scale(cr, sz / (double)sw, sz / (double)sh);
        cairo_set_source_surface(cr, g_media_art_surf, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint_with_alpha(cr, a);
        cairo_restore(cr);

        rounded_rect(cr, x, y, sz, sz, r);
        set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
        cairo_set_line_width(cr, 0.75);
        cairo_stroke(cr);
    } else {
        rounded_rect(cr, x, y, sz, sz, r);
        set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
        cairo_set_line_width(cr, 0.75);
        cairo_stroke(cr);
        draw_ln_text_c(cr, "\U000f0387", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       sz * 0.30, x + sz * 0.5, y + sz * 0.5,
                       with_alpha(g_media.active ? g_pal.color12 : g_pal.fg, (g_media.active ? 1.0 : 0.52) * a));
    }
}

static void media_fmt_time(double sec, char *out, size_t cap) {
    if (sec < 0.0) sec = 0.0;
    int s = (int)(sec + 0.5);
    int m = s / 60;
    s %= 60;
    snprintf(out, cap, "%d:%02d", m, s);
}

static void media_seek_apply(double ptr_x, bool commit) {
    if (g_media.length_us <= 0 || g_media_seek_w <= 1.0) return;
    double frac = (ptr_x - g_media_seek_x) / g_media_seek_w;
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    double total_s = (double)g_media.length_us / 1000000.0;
    g_media_pos_sec = frac * total_s;
    g_media_pos_ts = anim_now_sec();
    g_dirty = true;
    if (commit) {
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "playerctl position %.2f", g_media_pos_sec);
        spawn_cmd(cmd);
    }
}

static int media_card_poll_ms(void) {
    if (g_media_hover || g_media_seek_dragging || !g_media_card_want || g_media_hover_leave_ts <= 0.0)
        return 10000;
    double rem = 0.18 - (anim_now_sec() - g_media_hover_leave_ts);
    if (rem <= 0.0) return 16;
    int ms = (int)ceil(rem * 1000.0);
    return ms < 16 ? 16 : (ms > 1000 ? 1000 : ms);
}

static void media_card_tick(void) {
    double now = anim_now_sec();
    if (g_media_hover_leave_ts > 0.0 && (now - g_media_hover_leave_ts) >= 0.18)
        g_media_hover_leave_ts = 0.0;
    bool dock_busy = g_cfg.dock_mode && (nt_dock_has_active_content() || nt_dock_has_ghost());
    bool want = g_media.active && !bar_panel_open() && !dock_busy &&
                (g_media_hover || g_media_seek_dragging ||
                 (g_media_hover_leave_ts > 0.0 && (now - g_media_hover_leave_ts) < 0.18));
    if (want != g_media_card_want) {
        g_media_card_want = want;
        anim_set_target_dur(&g_media_card_anim, want ? 1.0 : 0.0, want ? 0.22 : 0.24);
        g_dirty = true;
    }
    /* Never block the UI thread on synchronous playerctl while opening/closing. */
    if (want && !g_media_card_anim.anim && !g_media_seek_dragging &&
        g_media_card_anim.cur > 0.95 && g_media.active &&
        g_media.length_us > 0 && (now - g_media_pos_ts) >= 1.0) {
        g_media_pos_ts = now;
        char buf[64];
        char *const argv[] = { "playerctl", "position", NULL };
        if (run_cmd_capture_timeout(argv, buf, sizeof(buf), 80)) {
            double pos = atof(buf);
            if (isfinite(pos) && pos >= 0.0) {
                g_media_pos_sec = pos;
                g_dirty = true;
            }
        }
    }
    if (g_media_art_pid > 0) media_art_ensure();
}

static void draw_media_hover_card(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y + 0.5, w - 28.0, 0.85);
    cairo_fill(cr);

    double pad = 14.0;
    double art_sz = 76.0;
    double ax = x + pad, ay = y + (h - art_sz) * 0.5;
    media_draw_art(cr, ax, ay, art_sz, 2.0, a);

    double cx_next = x + w - pad - 14.0;
    double cx_play = cx_next - 35.0;
    double cx_prev = cx_play - 35.0;
    double tx = ax + art_sz + 14.0;
    double max_tw = (cx_prev - 20.0) - tx;
    double ctrl_cy = y + 36.0;

    if (max_tw > 20.0) {
        const char *m_art = g_media.full_artist[0] ? g_media.full_artist
                          : (g_media.artist[0] ? g_media.artist : "Unknown");
        const char *m_ttl = g_media.full_title[0] ? g_media.full_title
                          : (g_media.title[0] ? g_media.title : "");

        PangoLayout *la = make_layout_styled(cr, m_art, g_cfg.font_serif,
                                             PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 15.8, NULL, NULL);
        pango_layout_set_single_paragraph_mode(la, TRUE);
        pango_layout_set_width(la, (int)(max_tw * PANGO_SCALE));
        pango_layout_set_ellipsize(la, PANGO_ELLIPSIZE_END);
        draw_layout_left_vcenter(cr, la, tx, y + 27.0, with_alpha(g_pal.fg, a));
        g_object_unref(la);

        PangoLayout *lt = make_layout_styled(cr, m_ttl, g_cfg.font_main,
                                             PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 10.6, NULL, NULL);
        pango_layout_set_single_paragraph_mode(lt, TRUE);
        pango_layout_set_width(lt, (int)(max_tw * PANGO_SCALE));
        pango_layout_set_ellipsize(lt, PANGO_ELLIPSIZE_END);
        draw_layout_left_vcenter(cr, lt, tx, y + 47.0, with_alpha(g_pal.fg, 0.72 * a));
        g_object_unref(lt);
    }

    /* Full-width seekable rail with hover thicken and ketupat diamond handle. */
    double rx = tx;
    double rw = (x + w - pad) - rx;
    double rail_y = y + 71.0;
    g_media_seek_x = rx;
    g_media_seek_w = rw > 10.0 ? rw : 10.0;

    if (g_media.length_us > 0 && rw > 24.0) {
        double total_s = (double)g_media.length_us / 1000000.0;
        double frac = total_s > 0.0 ? g_media_pos_sec / total_s : 0.0;
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;

        double sp = g_media_seek_anim.cur;
        double track_h = 1.8 + 1.2 * sp;
        rounded_rect(cr, rx, rail_y - track_h * 0.5, rw, track_h, track_h * 0.5);
        set_color(cr, with_alpha(g_pal.fg, (0.16 + 0.08 * sp) * a));
        cairo_fill(cr);

        if (frac > 0.002) {
            rounded_rect(cr, rx, rail_y - track_h * 0.5, rw * frac, track_h, track_h * 0.5);
            set_color(cr, with_alpha(g_pal.color12, a));
            cairo_fill(cr);
        }

        double kx = rx + rw * frac;
        double d_half = 2.6 + 1.6 * sp;
        cairo_save(cr);
        cairo_translate(cr, kx, rail_y);
        cairo_rotate(cr, M_PI * 0.25);
        rounded_rect(cr, -d_half, -d_half, d_half * 2.0, d_half * 2.0, 0.8);
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill_preserve(cr);
        set_color(cr, with_alpha(g_pal.color0, (0.72 + 0.22 * sp) * a));
        cairo_set_line_width(cr, 0.85);
        cairo_stroke(cr);
        cairo_restore(cr);

        if (sp > 0.08 && !g_media_seek_dragging) {
            double hfrac = (g_media_seek_hov_x - rx) / rw;
            if (hfrac < 0.0) hfrac = 0.0;
            if (hfrac > 1.0) hfrac = 1.0;
            char hbuf[16];
            media_fmt_time(hfrac * total_s, hbuf, sizeof(hbuf));
            double hx = rx + rw * hfrac;
            if (hx < rx + 14.0) hx = rx + 14.0;
            if (hx > rx + rw - 14.0) hx = rx + rw - 14.0;
            draw_ln_text_c(cr, hbuf, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           8.0, hx, rail_y - 11.0, with_alpha(g_pal.fg, 0.85 * sp * a));
        }

        char pbuf[16], tbuf[16];
        media_fmt_time(g_media_pos_sec, pbuf, sizeof(pbuf));
        media_fmt_time(total_s, tbuf, sizeof(tbuf));
        draw_ln_text_l(cr, pbuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.4, rx, y + 86.0, with_alpha(g_pal.fg, 0.56 * a));
        draw_ln_text_r(cr, tbuf, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.4, x + w - pad, y + 86.0, with_alpha(g_pal.fg, 0.56 * a));

        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ rx - 4.0, rail_y - 11.0, rw + 8.0, 22.0, HIT_MEDIA_SEEK, 0 };
    } else {
        draw_ln_text_l(cr, g_media.playing ? "Playing" : "Paused",
                       g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                       8.8, rx, y + 80.0, with_alpha(g_pal.fg, 0.54 * a));
    }

    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_prev - 16.0, ctrl_cy - 18.0, 32.0, 36.0, HIT_CC_MEDIA_PREV, 0 };
    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_play - 18.0, ctrl_cy - 18.0, 36.0, 36.0, HIT_CC_MEDIA_TOGGLE, 0 };
    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ cx_next - 16.0, ctrl_cy - 18.0, 32.0, 36.0, HIT_CC_MEDIA_NEXT, 0 };
    if (g_nhits < MAX_HITS) g_hits[g_nhits++] = (HitBox){ x, y, w, h, HIT_MEDIA_CARD, 0 };

    draw_ln_text_c(cr, "\uf048", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   11.2, cx_prev, ctrl_cy, with_alpha(g_pal.fg, 0.86 * a));
    cairo_new_path(cr);
    cairo_arc(cr, cx_play, ctrl_cy, 15.0, 0, 2.0 * M_PI);
    set_color(cr, with_alpha(g_pal.color12, a));
    cairo_fill(cr);
    draw_ln_text_c(cr, g_media.playing ? "\uf04c" : "\uf04b", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   10.2, g_media.playing ? cx_play : cx_play + 1.0, ctrl_cy, with_alpha(g_pal.color0, a));
    draw_ln_text_c(cr, "\uf051", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   11.2, cx_next, ctrl_cy, with_alpha(g_pal.fg, 0.86 * a));
}

static const char *net_icon(void) {
    static const char *wifi_icons[5] = {
        "\U000f092f", /* 󰤯 */
        "\U000f091f", /* 󰤟 */
        "\U000f0922", /* 󰤢 */
        "\U000f0925", /* 󰤥 */
        "\U000f0928", /* 󰤨 */
    };
    if (g_net.type == 2) return "\U000f0318"; /* 󰌘 */
    if (g_net.type == 1) {
        int i = g_net.pct / 20;
        if (i > 4) i = 4;
        return wifi_icons[i];
    }
    return "\U000f0319"; /* 󰌙 */
}

static const char *bat_icon(void) {
    static const char *icons[11] = {
        "\uf244", "\uf244", "\uf243", "\uf243", "\uf242",
        "\uf242", "\uf242", "\uf241", "\uf241", "\uf240", "\uf240"
    };
    int i = g_bat.cap / 10;
    if (i < 0) i = 0;
    if (i > 10) i = 10;
    return icons[i];
}

static void buffer_release(void *data, struct wl_buffer *buf) {
    ShmBuf *sb = data;
    wl_buffer_destroy(buf);
    if (sb->data && sb->data != MAP_FAILED)
        munmap(sb->data, sb->size);
    free(sb);
}

static const struct wl_buffer_listener g_buf_listener = {
    .release = buffer_release,
};

static ShmBuf *create_shm_buf(int w, int h) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || !g_shm) return NULL;
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
    if (stride <= 0) return NULL;
    size_t size = (size_t)stride * (size_t)h;
    int fd = memfd_create("fioren-bar", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)size) < 0) {
        close(fd);
        return NULL;
    }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) {
        close(fd);
        return NULL;
    }
    ShmBuf *sb = calloc(1, sizeof(*sb));
    if (!sb) {
        munmap(data, size);
        close(fd);
        return NULL;
    }
    sb->data = data;
    sb->size = size;
    sb->w = w;
    sb->h = h;
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    close(fd);
    if (!pool) {
        munmap(data, size);
        free(sb);
        return NULL;
    }
    sb->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!sb->buf) {
        munmap(data, size);
        free(sb);
        return NULL;
    }
    wl_buffer_add_listener(sb->buf, &g_buf_listener, sb);
    return sb;
}

typedef struct {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h, stride;
    bool busy;
    bool retired;
} BarShmSlot;

static BarShmSlot *g_bar_slots[2] = {NULL, NULL};
static int g_panel_canvas_w = 0, g_panel_canvas_h = 0;
static double g_canvas_x_off = 0.0;

static void bar_slot_destroy(BarShmSlot *s) {
    if (!s) return;
    if (s->buf) wl_buffer_destroy(s->buf);
    if (s->data && s->data != MAP_FAILED) munmap(s->data, s->size);
    free(s);
}

static void bar_slot_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    BarShmSlot *s = data;
    s->busy = false;
    if (s->retired) bar_slot_destroy(s);
}

static const struct wl_buffer_listener g_bar_slot_listener = {
    .release = bar_slot_release,
};

static BarShmSlot *bar_slot_alloc(int w, int h) {
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384 || !g_shm) return NULL;
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, w);
    if (stride <= 0) return NULL;
    size_t size = (size_t)stride * (size_t)h;
    int fd = memfd_create("fioren-bar", MFD_CLOEXEC);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)size) < 0) { close(fd); return NULL; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return NULL; }
    BarShmSlot *s = calloc(1, sizeof(*s));
    if (!s) { munmap(data, size); close(fd); return NULL; }
    s->data = data;
    s->size = size;
    s->w = w;
    s->h = h;
    s->stride = stride;
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    close(fd);
    if (!pool) { munmap(data, size); free(s); return NULL; }
    s->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!s->buf) { munmap(data, size); free(s); return NULL; }
    wl_buffer_add_listener(s->buf, &g_bar_slot_listener, s);
    return s;
}

static BarShmSlot *acquire_bar_shm_buf(int w, int h) {
    /* Drop or retire any slot whose dimensions no longer match so RAM shrinks when panels close. */
    for (int i = 0; i < 2; i++) {
        BarShmSlot *s = g_bar_slots[i];
        if (s && (s->w != w || s->h != h)) {
            if (!s->busy) {
                bar_slot_destroy(s);
            } else {
                s->retired = true;
            }
            g_bar_slots[i] = NULL;
        }
    }
    for (int i = 0; i < 2; i++) {
        BarShmSlot *s = g_bar_slots[i];
        if (s && !s->busy) {
            s->busy = true;
            return s;
        }
    }
    for (int i = 0; i < 2; i++) {
        if (!g_bar_slots[i]) {
            BarShmSlot *s = bar_slot_alloc(w, h);
            if (!s) return NULL;
            s->busy = true;
            g_bar_slots[i] = s;
            return s;
        }
    }
    /* Both slots busy simultaneously: ephemeral fallback auto-freed on release. */
    BarShmSlot *s = bar_slot_alloc(w, h);
    if (s) { s->busy = true; s->retired = true; }
    return s;
}

static void bar_shm_release_all(void) {
    for (int i = 0; i < 2; i++) {
        if (g_bar_slots[i]) {
            bar_slot_destroy(g_bar_slots[i]);
            g_bar_slots[i] = NULL;
        }
    }
}

static void update_rec_state(void) {
    char sp[384];
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0])
        snprintf(sp, sizeof(sp), "%s/fioren-rec.state", rt);
    else
        snprintf(sp, sizeof(sp), "/tmp/fioren-rec-%u.state", (unsigned)getuid());

    bool active = false;
    pid_t pid = 0;
    int64_t start_ms = 0;
    int sec = 0;
    FILE *f = fopen(sp, "r");
    if (f) {
        char line[256];
        if (fgets(line, sizeof(line), f)) {
            long p = 0;
            long long sm = 0;
            if (sscanf(line, "%ld\t%lld", &p, &sm) == 2 && p > 1 && kill((pid_t)p, 0) == 0) {
                active = true;
                pid = (pid_t)p;
                start_ms = (int64_t)sm;
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                int64_t now_ms = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
                sec = (int)((now_ms - start_ms) / 1000LL);
                if (sec < 0) sec = 0;
            }
        }
        fclose(f);
    }
    if (active != g_rec.active || (active && sec != g_rec.elapsed_sec)) {
        if (active != g_rec.active) {
            anim_set_target_dur(&g_rec_anim, active ? 1.0 : 0.0,
                                active ? g_cfg.drawer_anim_open : g_cfg.drawer_anim_close);
        }
        g_rec.active = active;
        g_rec.pid = pid;
        g_rec.start_wall_ms = start_ms;
        if (active) g_rec.elapsed_sec = sec;
        g_dirty = true;
    }
}

static int visible_tag_count(void) {
    int n = g_cfg.persistent_tags;
    for (int i = g_cfg.persistent_tags; i < g_num_tags && i < MAX_TAGS; i++) {
        if (g_tags[i].active || g_tags[i].windows > 0 || g_tags[i].urgent)
            n = i + 1;
    }
    return n;
}

/* Offscreen panel cache used ONLY during open/close morph animations (0 RAM when settled/closed) */
static cairo_surface_t *g_panel_cache = NULL;
static int g_panel_cache_mode = -1;
static double g_panel_cache_w = 0.0, g_panel_cache_h = 0.0, g_panel_cache_sc = 0.0;
static uint64_t g_panel_cache_wp_gen = 0;
static uint64_t g_panel_cache_pal_gen = 0;
static double g_render_sc = 1.0;

static void panel_cache_free(void) {
    if (g_panel_cache) {
        cairo_surface_destroy(g_panel_cache);
        g_panel_cache = NULL;
    }
    g_panel_cache_mode = -1;
    g_panel_cache_w = g_panel_cache_h = g_panel_cache_sc = 0.0;
    g_panel_cache_wp_gen = 0;
    g_panel_cache_pal_gen = 0;
}

static void draw_panel_body_dispatch(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (g_ln_mode == 6)
        draw_wifi_body(cr, x, y, w, h, a);
    else if (g_ln_mode == 5)
        draw_power_body(cr, x, y, w, h, a);
    else if (g_ln_mode == 4)
        draw_control_body(cr, x, y, w, h, a);
    else if (g_ln_mode == 3)
        draw_clip_body(cr, x, y, w, h, a);
    else if (g_ln_mode == 2)
        draw_walls_body(cr, x, y, w, h, a);
    else
        draw_launcher_body(cr, x, y, w, h, a);
}

static void draw_capsule(cairo_t *cr, double *out_w, double *out_h, bool do_paint) {
    time_t now = time(NULL);
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    char clk_txt[64] = "";
    if (tm) {
        if (g_clock_alt)
            strftime(clk_txt, sizeof(clk_txt), g_cfg.clock_format_alt, tm);
        else
            strftime(clk_txt, sizeof(clk_txt), g_cfg.clock_format, tm);
    }

    const char *snd_ico = g_media.active
        ? (g_sound.muted ? "\U000f038a" : "\U000f0387")   /* 󰎊 / 󰎇 (speaker hidden when playing!) */
        : (g_sound.muted ? "\U000f0581" : "\uf026");      /* 󰖁 /  (idle speaker) */
    const char *net_ico = net_icon();
    char bat_extra[32] = "";
    if (g_bat.present) {
        if (!strcmp(g_bat.status, "Charging"))
            snprintf(bat_extra, sizeof(bat_extra), "%d \uf0e7", g_bat.cap);
        else if (!strcmp(g_bat.status, "Full") || !strcmp(g_bat.status, "Not charging"))
            snprintf(bat_extra, sizeof(bat_extra), "%d \U000f1616", g_bat.cap);
        else
            snprintf(bat_extra, sizeof(bat_extra), "%d", g_bat.cap);
    }

    int nws = visible_tag_count();
    int clk_w = 0, snd_w = 0, net_w = 0, net_dw = 0, bat_w = 0, bat_dw = 0;
    int art_w = 0, dash_w = 0, ttl_w = 0;

    PangoLayout *l_clk = make_layout(cr, clk_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.clk_font_px, &clk_w, NULL);
    PangoLayout *l_ws[MAX_TAGS];
    double ws_w[MAX_TAGS], ws_pill_t[MAX_TAGS], ws_act_e[MAX_TAGS], ws_hov_e[MAX_TAGS];
    double ws_total_w = 0.0;
    for (int i = 0; i < nws; i++) {
        char letter[2] = {(char)('A' + i), 0};
        l_ws[i] = make_layout(cr, letter, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.ws_font_px, NULL, NULL);
        double ap = g_tags[i].urgent ? 1.0 : g_ws_act[i].cur;
        double hp = g_ws_hov[i].cur;
        ws_act_e[i] = g_tags[i].urgent ? 1.0 : ap;
        ws_hov_e[i] = hp;
        double t = ws_act_e[i] + ws_hov_e[i] * (1.0 - fmax(0.0, fmin(1.0, ap)));
        ws_pill_t[i] = fmax(0.0, fmin(1.0, t));
        ws_w[i] = g_cfg.ws_slot_w + (g_cfg.ws_pill_w - g_cfg.ws_slot_w) * ws_pill_t[i];
        ws_total_w += ws_w[i];
    }
    for (int i = 0; i < nws - 1; i++) {
        double gp = fmax(ws_pill_t[i], ws_pill_t[i + 1]);
        ws_total_w += g_cfg.ws_pill_gap * gp;
    }

    double snd_px = g_media.active ? g_cfg.media_note_px : g_cfg.sound_font_px;
    PangoLayout *l_snd = make_layout(cr, snd_ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, snd_px, &snd_w, NULL);

    PangoLayout *l_art = NULL, *l_dash = NULL, *l_ttl = NULL;
    double media_txt_w = 0.0;
    double cava_w = (g_media.active && g_cava_show)
        ? (CAVA_BARS * g_cfg.cava_bar_w + (CAVA_BARS - 1) * g_cfg.cava_bar_gap) : 0.0;
    if (g_media.active) {
        PangoStyle tstyle = g_media.paused ? PANGO_STYLE_ITALIC : PANGO_STYLE_NORMAL;
        if (g_media.artist[0]) {
            l_art = make_layout_styled(cr, g_media.artist, g_cfg.font_serif,
                                       PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, g_cfg.media_text_px, &art_w, NULL);
            media_txt_w += g_cfg.media_note_gap + art_w;
        }
        if (g_media.artist[0] && g_media.title[0]) {
            l_dash = make_layout_styled(cr, "-", g_cfg.font_main,
                                        PANGO_WEIGHT_SEMIBOLD, tstyle, g_cfg.media_text_px, &dash_w, NULL);
            media_txt_w += g_cfg.media_dash_gap + dash_w;
        }
        if (g_media.title[0]) {
            l_ttl = make_layout_styled(cr, g_media.title, g_cfg.font_main,
                                       PANGO_WEIGHT_SEMIBOLD, tstyle, g_cfg.media_text_px, &ttl_w, NULL);
            media_txt_w += (g_media.artist[0] ? g_cfg.media_dash_gap : g_cfg.media_note_gap) + ttl_w;
        }
        if (cava_w > 0.0)
            media_txt_w += g_cfg.media_cava_gap + cava_w;
    }

    double snd_e = g_media.active ? 0.0 : g_snd_anim.cur;
    double net_e = g_net_anim.cur;
    double bat_e = g_bat_anim.cur;

    char vol_txt[16] = "", mic_txt[24] = "";
    int vol_dw = 0, mic_dw = 0;
    PangoLayout *l_vol_d = NULL, *l_mic_d = NULL;
    if (snd_e > 0.001) {
        if (g_sound.muted)
            snprintf(vol_txt, sizeof(vol_txt), "\U000f0e08");
        else if (g_sound.vol >= 0)
            snprintf(vol_txt, sizeof(vol_txt), "%d", g_sound.vol);
        if (vol_txt[0])
            l_vol_d = make_layout(cr, vol_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &vol_dw, NULL);
        if (g_sound.mic_present) {
            if (g_sound.mic_muted)
                snprintf(mic_txt, sizeof(mic_txt), "\uf131");
            else if (g_sound.mic_vol >= 0)
                snprintf(mic_txt, sizeof(mic_txt), "\uf130 %d", g_sound.mic_vol);
            else
                snprintf(mic_txt, sizeof(mic_txt), "\uf130");
            l_mic_d = make_layout(cr, mic_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &mic_dw, NULL);
        }
    }
    double snd_drawer_full = 0.0;
    if (l_vol_d) snd_drawer_full += g_cfg.drawer_val_gap + vol_dw;
    if (l_mic_d) snd_drawer_full += g_cfg.drawer_gap + mic_dw;
    double snd_mod_w = snd_w + snd_drawer_full * snd_e;

    PangoLayout *l_net = make_layout(cr, net_ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.icon_font_px, &net_w, NULL);
    PangoLayout *l_net_d = (net_e > 0.001) ? make_layout(cr, g_net.speed, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &net_dw, NULL) : NULL;

    PangoLayout *l_bat = g_bat.present ? make_layout(cr, bat_icon(), g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.icon_font_px, &bat_w, NULL) : NULL;
    PangoLayout *l_bat_d = (g_bat.present && bat_e > 0.001) ? make_layout(cr, bat_extra, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &bat_dw, NULL) : NULL;

    char bl_txt[24] = "", tmp_txt[24] = "";
    int bl_w = 0, tmp_w = 0, wth_w = 0, prof_w = 0;
    PangoLayout *l_bl = NULL, *l_tmp = NULL, *l_wth = NULL, *l_prof = NULL;
    if (bat_e > 0.001) {
        if (g_bl.present) {
            snprintf(bl_txt, sizeof(bl_txt), "%s %d%%", backlight_icon(g_bl.pct), g_bl.pct);
            l_bl = make_layout(cr, bl_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &bl_w, NULL);
        }
        if (g_temp.present) {
            snprintf(tmp_txt, sizeof(tmp_txt), "\U000f03c8 %d", g_temp.temp_c);
            l_tmp = make_layout(cr, tmp_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &tmp_w, NULL);
        }
        if (g_weather[0] && g_cfg.weather_enabled) {
            l_wth = make_layout(cr, g_weather, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &wth_w, NULL);
        }
        if (g_prof.present) {
            l_prof = make_layout(cr, profile_icon(), g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.drawer_font_px, &prof_w, NULL);
        }
    }

    double net_drawer_full = l_net_d ? (g_cfg.drawer_val_gap + net_dw) : 0.0;
    double net_mod_w = net_w + net_drawer_full * net_e;
    double bat_drawer_full = 0.0;
    if (l_bat_d) bat_drawer_full += g_cfg.drawer_val_gap + bat_dw;
    if (l_bl)    bat_drawer_full += g_cfg.drawer_gap + bl_w;
    if (l_tmp)   bat_drawer_full += g_cfg.drawer_gap + tmp_w;
    if (l_wth)   bat_drawer_full += g_cfg.drawer_gap + wth_w;
    if (l_prof)  bat_drawer_full += g_cfg.drawer_gap + prof_w;
    double bat_mod_w = g_bat.present ? (bat_w + bat_drawer_full * bat_e) : 0.0;

    double media_tail_w = g_media.active
        ? (media_txt_w + g_cfg.sep3_gap_l + g_cfg.sep_w + g_cfg.sep3_gap_r)
        : g_cfg.snd_wifi_gap;
    double content_w = clk_w
                     + g_cfg.sep_gap_l + g_cfg.sep_w + g_cfg.sep_gap_r
                     + ws_total_w
                     + g_cfg.sep_gap_l + g_cfg.sep_w + g_cfg.sep2_gap_r
                     + snd_mod_w
                     + media_tail_w
                     + net_mod_w;
    if (g_bat.present)
        content_w += g_cfg.icon_gap + bat_mod_w;

    double rec_e = g_rec_anim.cur;
    char rec_txt[20] = "";
    int rec_tw = 0;
    PangoLayout *l_rec = NULL;
    double rec_full_w = 0.0;
    if (rec_e > 0.001) {
        int s = g_rec.elapsed_sec;
        if (s >= 3600) snprintf(rec_txt, sizeof(rec_txt), "%d:%02d:%02d", s / 3600, (s % 3600) / 60, s % 60);
        else snprintf(rec_txt, sizeof(rec_txt), "%02d:%02d", s / 60, s % 60);
        l_rec = make_layout(cr, rec_txt, g_cfg.font_main, PANGO_WEIGHT_BOLD, g_cfg.clk_font_px, &rec_tw, NULL);
        rec_full_w = g_cfg.sep_gap_l + g_cfg.sep_w + g_cfg.sep_gap_r + 5.5 + 5.0 + rec_tw;
        content_w += rec_full_w * rec_e;
    }

    int compact_w = (int)ceil(g_cfg.pad_l + content_w + g_cfg.pad_r + g_cfg.border_w * 2.0);
    double lt = 0.0;
    double dock_a = 0.0, dock_osd_h = 0.0;
    double dock_card_h[8] = {0};
    double bar_w = (double)compact_w;
    double bar_h = (double)g_cfg.bar_height;
    double rad = g_cfg.radius;
    bool dock_crit = false;
    bool ln_close_dock = false;
    double ln_close_dock_a = 0.0;
    double ln_close_panel_fade = 1.0;
    if (g_ln_prog > 0.001) {
        lt = g_ln_prog > 1.0 ? 1.0 : g_ln_prog;
        double panel_w = (g_ln_w_anim.cur > 0.5) ? g_ln_w_anim.cur : ln_mode_w(g_ln_mode);
        double panel_h = (g_ln_h_anim.cur > 0.5) ? g_ln_h_anim.cur : ln_mode_h(g_ln_mode);
        double target_w = fmax((double)compact_w, panel_w);
        double p_bar_w = compact_w + (target_w - compact_w) * lt;
        double panel_cur_ext = (panel_h + 2.0) * lt;
        if (!g_ln_open && g_cfg.dock_mode && nt_dock_has_active_content()) {
            int dw = compact_w, dh = 0;
            nt_dock_measure_rows(cr, compact_w, &dw, &dh, &dock_osd_h, dock_card_h);
            if (dh > 0) {
                if (panel_cur_ext <= (double)dh + 0.5) {
                    double start_a = (panel_cur_ext >= (double)dh - 4.0) ? 1.0 : 0.0;
                    double handoff_ext = (panel_cur_ext >= (double)dh - 16.0) ? (double)dh : panel_cur_ext;
                    if (!do_paint) {
                        nt_dock_handoff_from_panel(fmax((double)dw, p_bar_w), handoff_ext,
                                                   (double)dw, (double)dh, start_a);
                        g_ln_prog = 0.0;
                        g_ln_animating = false;
                        g_ln_anim_first_frame = false;
                        /* Never block rendering on pthread_join() or wipe the launcher cache here;
                         * signal cancellation and defer wp_free_all() to the main loop. */
                        wp_request_cancel();
                        g_wp_need_free = true;
                        clip_free_surfaces();
                        panel_cache_free();
                    }
                    lt = 0.0;
                    bar_w = fmax((double)dw, p_bar_w);
                    bar_h = (double)g_cfg.bar_height + fmax(0.0, handoff_ext);
                    dock_a = start_a;
                    rad = 8.0;
                    dock_crit = nt_has_critical_toast();
                } else {
                    ln_close_dock = true;
                    double rem = panel_cur_ext - (double)dh;
                    ln_close_dock_a = 1.0 - rem / 64.0;
                    if (ln_close_dock_a < 0.0) ln_close_dock_a = 0.0;
                    if (ln_close_dock_a > 1.0) ln_close_dock_a = 1.0;
                    ln_close_panel_fade = rem / 72.0;
                    if (ln_close_panel_fade < 0.0) ln_close_panel_fade = 0.0;
                    if (ln_close_panel_fade > 1.0) ln_close_panel_fade = 1.0;
                    if (!do_paint) nt_dock_set_blend_alpha(ln_close_dock_a);
                    bar_w = fmax((double)dw, p_bar_w);
                    bar_h = (double)g_cfg.bar_height + panel_cur_ext;
                    double denom = fmax(panel_h - (double)dh, 1.0);
                    double rt = rem / denom;
                    if (rt > 1.0) rt = 1.0;
                    rad = 8.0 + (10.0 - 8.0) * rt;
                    dock_crit = (ln_close_dock_a > 0.5) && nt_has_critical_toast();
                }
            } else {
                if (!do_paint) nt_dock_clear_blend();
                bar_w = p_bar_w;
                bar_h = (double)g_cfg.bar_height + panel_cur_ext;
                rad = g_cfg.radius + (10.0 - g_cfg.radius) * lt;
            }
        } else if (g_ln_open && g_ln_open_from_dock && g_cfg.dock_mode && lt < 0.999) {
            if (!do_paint) nt_dock_clear_blend();
            double start_w = fmax((double)compact_w, g_ln_open_start_w);
            double start_h = fmax(0.0, g_ln_open_start_h);
            bar_w = start_w + (target_w - start_w) * lt;
            bar_h = (double)g_cfg.bar_height + start_h + (panel_h + 2.0 - start_h) * lt;
            rad = 8.0 + (10.0 - 8.0) * lt;
            double toast_fade_a = 1.0 - lt / 0.35;
            if (toast_fade_a < 0.0) toast_fade_a = 0.0;
            if (toast_fade_a > 1.0) toast_fade_a = 1.0;
            if (toast_fade_a > 0.01 && (nt_dock_has_active_content() || nt_dock_has_ghost())) {
                int dw = compact_w, dh = 0;
                nt_dock_measure_rows(cr, compact_w, &dw, &dh, &dock_osd_h, dock_card_h);
                ln_close_dock = true;
                ln_close_dock_a = toast_fade_a;
            }
            ln_close_panel_fade = (lt - 0.12) / 0.65;
            if (ln_close_panel_fade < 0.0) ln_close_panel_fade = 0.0;
            if (ln_close_panel_fade > 1.0) ln_close_panel_fade = 1.0;
        } else {
            if (!do_paint) nt_dock_clear_blend();
            bar_w = p_bar_w;
            bar_h = (double)g_cfg.bar_height + panel_cur_ext;
            rad = g_cfg.radius + (10.0 - g_cfg.radius) * lt;
        }
    } else if (g_cfg.dock_mode && (nt_dock_has_active_content() || nt_dock_has_ghost() || nt_dock_geom_animating())) {
        int dw = compact_w, dh = 0;
        nt_dock_measure_rows(cr, compact_w, &dw, &dh, &dock_osd_h, dock_card_h);
        nt_dock_sync_geom(compact_w, dw, dh, !do_paint, &bar_w, &bar_h, &dock_a);
        if (bar_h > g_cfg.bar_height + 0.01) {
            double open_h = nt_dock_last_open_h();
            double denom = dh > 0 ? (double)dh : (open_h > 1.0 ? open_h : 58.0);
            double dp = (bar_h - g_cfg.bar_height) / denom;
            if (dp > 1.0) dp = 1.0;
            rad = g_cfg.radius + (8.0 - g_cfg.radius) * dp;
            dock_crit = nt_has_critical_toast();
        }
    } else if (g_media_card_anim.cur > 0.005) {
        double mp = g_media_card_anim.cur;
        double target_mc_w = fmax((double)compact_w, MEDIA_CARD_W);
        bar_w = (double)compact_w + (target_mc_w - (double)compact_w) * mp;
        bar_h = (double)g_cfg.bar_height + MEDIA_CARD_H * mp;
        rad = g_cfg.radius + (8.0 - g_cfg.radius) * mp;
    }

    if (!do_paint) {
        if (out_w) *out_w = bar_w;
        if (out_h) *out_h = bar_h;
    } else {
        if (out_w && *out_w > 0.0) bar_w = *out_w;
        if (out_h && *out_h > 0.0) bar_h = *out_h;
        double ins = g_cfg.border_w * 0.5;
        rounded_rect(cr, ins, ins, bar_w - g_cfg.border_w, bar_h - g_cfg.border_w, rad);
        set_color(cr, g_pal.bg);
        cairo_fill(cr);

        double hdr_h = g_cfg.bar_height;
        double sc_snap = g_render_sc > 0.25 ? g_render_sc : 1.0;
        double hdr_center = (bar_w - compact_w) * 0.5;
        double x = floor((g_canvas_x_off + hdr_center) * sc_snap + 0.5) / sc_snap
                 - g_canvas_x_off + g_cfg.border_w + g_cfg.pad_l;
        double cy = g_cfg.bar_height * 0.5;
        g_nhits = 0;

        /* Clock */
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ x - 6.0, 0, clk_w + 12.0, hdr_h, HIT_CLOCK, 0 };
        draw_layout_left_vcenter(cr, l_clk, x, cy, g_pal.fg_clock);
        x += clk_w + g_cfg.sep_gap_l;

        /* Separator 1 */
        set_color(cr, with_alpha(g_pal.fg, 0.55));
        cairo_rectangle(cr, x, cy - g_cfg.sep_h * 0.5, g_cfg.sep_w, g_cfg.sep_h);
        cairo_fill(cr);
        x += g_cfg.sep_w + g_cfg.sep_gap_r;

        /* Workspaces */
        for (int i = 0; i < nws; i++) {
            double w = ws_w[i];
            double pt = ws_pill_t[i];
            bool urg = g_tags[i].urgent;
            bool hov = (i == g_ws_hover);

            if (pt > 0.01) {
                double hp = g_ws_hov[i].cur;
                Color bgc = urg ? g_pal.secondary
                          : lerp_color(g_pal.color12, g_pal.secondary, g_tags[i].active ? 0.0 : hp);
                if (hov && !g_tags[i].active && !urg)
                    bgc = lerp_color(g_pal.color12, g_pal.secondary, hp);
                rounded_rect(cr, x, cy - g_cfg.ws_pill_h * 0.5, w, g_cfg.ws_pill_h, urg ? g_cfg.ws_urg_radius : g_cfg.ws_radius);
                set_color(cr, with_alpha(bgc, pt));
                cairo_fill(cr);
            }
            Color base_tc = (g_tags[i].windows > 0 ? g_pal.fg_ws_occ : g_pal.fg_ws_idle);
            Color tcol = lerp_color(base_tc, g_pal.color0, pt);
            draw_layout_center(cr, l_ws[i], x + w * 0.5, cy, tcol);

            double gap_next = 0.0;
            if (i + 1 < nws)
                gap_next = g_cfg.ws_pill_gap * fmax(ws_pill_t[i], ws_pill_t[i + 1]);
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ x, 0, w + gap_next * 0.5, hdr_h, HIT_WS, i + 1 };
            x += w + gap_next;
        }
        x += g_cfg.sep_gap_l;

        /* Separator 2 */
        set_color(cr, with_alpha(g_pal.fg, 0.55));
        cairo_rectangle(cr, x, cy - g_cfg.sep_h * 0.5, g_cfg.sep_w, g_cfg.sep_h);
        cairo_fill(cr);
        x += g_cfg.sep_w + g_cfg.sep2_gap_r;

        /* Sound icon + slide-open volume/mic drawer when idle */
        double sx0 = x;
        draw_layout_left_vcenter(cr, l_snd, x, cy, (g_sound_hover || g_media_hover) ? g_pal.color12 : g_pal.fg);
        if (!g_media.active && snd_e > 0.001) {
            Color dc = with_alpha(g_pal.fg, 0.78 * snd_e);
            double dx = sx0 + snd_w;
            cairo_save(cr);
            cairo_rectangle(cr, sx0 + snd_w, 0, snd_drawer_full * snd_e, hdr_h);
            cairo_clip(cr);
            if (l_vol_d) {
                dx += g_cfg.drawer_val_gap;
                draw_layout_left_vcenter(cr, l_vol_d, dx, cy, dc);
                dx += vol_dw;
            }
            if (l_mic_d) {
                dx += g_cfg.drawer_gap;
                if (snd_e > 0.35 && g_nhits < MAX_HITS)
                    g_hits[g_nhits++] = (HitBox){ dx - 3.0, 0, mic_dw + 6.0, hdr_h, HIT_MIC, 0 };
                draw_layout_left_vcenter(cr, l_mic_d, dx, cy, g_sound.mic_muted ? with_alpha(g_pal.secondary, snd_e) : dc);
                dx += mic_dw;
            }
            cairo_restore(cr);
        }
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ sx0 - 4.0, 0, snd_mod_w + 8.0, hdr_h, HIT_SOUND, 0 };
        x += snd_mod_w;

        if (g_media.active) {
            double mx0 = x;
            Color mcol = g_media_hover ? g_pal.color12 : g_pal.fg;
            if (l_art) {
                x += g_cfg.media_note_gap;
                draw_layout_left_vcenter(cr, l_art, x, cy, mcol);
                x += art_w;
            }
            if (l_dash) {
                x += g_cfg.media_dash_gap;
                draw_layout_left_vcenter(cr, l_dash, x, cy, mcol);
                x += dash_w;
            }
            if (l_ttl) {
                x += (l_art ? g_cfg.media_dash_gap : g_cfg.media_note_gap);
                draw_layout_left_vcenter(cr, l_ttl, x, cy, mcol);
                x += ttl_w;
            }
            if (cava_w > 0.0) {
                x += g_cfg.media_cava_gap;
                double base_y = cy + g_cfg.cava_max_h * 0.5;
                set_color(cr, g_pal.color12);
                for (int i = 0; i < CAVA_BARS; i++) {
                    int lv = g_cava_bars[i];
                    if (lv < 0) lv = 0;
                    if (lv > 7) lv = 7;
                    double bh = g_cfg.cava_min_h + (g_cfg.cava_max_h - g_cfg.cava_min_h) * ((double)lv / 7.0);
                    double bx = x + i * (g_cfg.cava_bar_w + g_cfg.cava_bar_gap);
                    cairo_rectangle(cr, bx, base_y - bh, g_cfg.cava_bar_w, bh);
                }
                cairo_fill(cr);
                x += cava_w;
            }
            if (g_nhits < MAX_HITS && x > mx0)
                g_hits[g_nhits++] = (HitBox){ mx0 + 2.0, 0, (x - mx0) + 2.0, hdr_h, HIT_MEDIA, 0 };

            /* Separator 3 */
            x += g_cfg.sep3_gap_l;
            set_color(cr, with_alpha(g_pal.fg, 0.55));
            cairo_rectangle(cr, x, cy - g_cfg.sep_h * 0.5, g_cfg.sep_w, g_cfg.sep_h);
            cairo_fill(cr);
            x += g_cfg.sep_w + g_cfg.sep3_gap_r;
        } else {
            x += g_cfg.snd_wifi_gap;
        }

        /* Network */
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ x - 4.0, 0, net_mod_w + 8.0, hdr_h, HIT_NET, 0 };
        draw_layout_left_vcenter(cr, l_net, x, cy, g_pal.fg);
        if (wf_portal_needed()) {
            cairo_arc(cr, x + net_w + 0.5, cy - 5.0, 2.3, 0, M_PI * 2.0);
            set_color(cr, g_pal.color12);
            cairo_fill(cr);
        }
        if (l_net_d && net_e > 0.001) {
            cairo_save(cr);
            cairo_rectangle(cr, x + net_w, 0, net_drawer_full * net_e, hdr_h);
            cairo_clip(cr);
            draw_layout_left_vcenter(cr, l_net_d, x + net_w + g_cfg.drawer_val_gap, cy, with_alpha(g_pal.fg, 0.78 * net_e));
            cairo_restore(cr);
        }
        x += net_mod_w;

        /* Battery */
        if (g_bat.present) {
            x += g_cfg.icon_gap;
            Color dc = with_alpha(g_pal.fg, 0.78 * bat_e);
            double bx0 = x;
            double dx = x + bat_w;
            double bat_click_w = bat_w;
            draw_layout_left_vcenter(cr, l_bat, x, cy, g_pal.fg);
            if (bat_e > 0.001) {
                cairo_save(cr);
                cairo_rectangle(cr, bx0 + bat_w, 0, bat_drawer_full * bat_e, hdr_h);
                cairo_clip(cr);
                if (l_bat_d) {
                    dx += g_cfg.drawer_val_gap;
                    draw_layout_left_vcenter(cr, l_bat_d, dx, cy, dc);
                    dx += bat_dw;
                    if (bat_e > 0.15)
                        bat_click_w = (dx - bx0);
                }
                if (l_bl) {
                    dx += g_cfg.drawer_gap;
                    if (bat_e > 0.35 && g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ dx - 3.0, 0, bl_w + 6.0, hdr_h, HIT_BL, 0 };
                    draw_layout_left_vcenter(cr, l_bl, dx, cy, dc);
                    dx += bl_w;
                }
                if (l_tmp) {
                    dx += g_cfg.drawer_gap;
                    draw_layout_left_vcenter(cr, l_tmp, dx, cy, dc);
                    dx += tmp_w;
                }
                if (l_wth) {
                    dx += g_cfg.drawer_gap;
                    draw_layout_left_vcenter(cr, l_wth, dx, cy, dc);
                    dx += wth_w;
                }
                if (l_prof) {
                    dx += g_cfg.drawer_gap;
                    if (bat_e > 0.35 && g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ dx - 3.0, 0, prof_w + 6.0, hdr_h, HIT_PROFILE, 0 };
                    draw_layout_left_vcenter(cr, l_prof, dx, cy, with_alpha(g_pal.fg, bat_e));
                    dx += prof_w;
                }
                cairo_restore(cr);
            }
            /* HIT_BAT covers strictly the battery icon + percentage number; HIT_BAT_DRAWER keeps hover open across the drawer. */
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ bx0 - 4.0, 0, bat_click_w + 8.0, hdr_h, HIT_BAT, 0 };
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ bx0 - 4.0, 0, bat_mod_w + 8.0, hdr_h, HIT_BAT_DRAWER, 0 };
            x += bat_mod_w;
        }

        if (rec_e > 0.001 && l_rec) {
            double rx0 = x;
            double vis_w = rec_full_w * rec_e;
            cairo_save(cr);
            cairo_rectangle(cr, rx0, 0, vis_w, hdr_h);
            cairo_clip(cr);

            double dx = rx0 + g_cfg.sep_gap_l;
            set_color(cr, with_alpha(g_pal.fg, 0.55 * rec_e));
            cairo_rectangle(cr, dx, cy - g_cfg.sep_h * 0.5, g_cfg.sep_w, g_cfg.sep_h);
            cairo_fill(cr);
            dx += g_cfg.sep_w + g_cfg.sep_gap_r;

            double dot_a = ((g_rec.elapsed_sec % 2 == 0) ? 1.0 : 0.35) * rec_e;
            cairo_arc(cr, dx + 2.75, cy, 2.75, 0, 2.0 * M_PI);
            set_color(cr, with_alpha(g_pal.color12, dot_a));
            cairo_fill(cr);

            draw_layout_left_vcenter(cr, l_rec, dx + 10.5, cy, with_alpha(g_pal.fg, rec_e));
            cairo_restore(cr);

            if (g_rec.active && rec_e > 0.35 && g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ rx0 + g_cfg.sep_gap_l, 0, vis_w, hdr_h, HIT_REC, 0 };
            x += vis_w;
        }

        if (g_ln_prog > 0.001) {
            double ba;
            if (g_ln_open && g_ln_open_from_dock && lt < 0.999) {
                ba = g_ln_content_a.cur * ln_close_panel_fade;
            } else if (!g_ln_open) {
                ba = (lt - 0.25) / 0.75;
                if (ba < 0.0) ba = 0.0;
                if (ba > 1.0) ba = 1.0;
                ba *= g_ln_content_a.cur * ln_close_panel_fade;
            } else {
                ba = (lt - 0.15) / 0.80;
                if (ba < 0.0) ba = 0.0;
                if (ba > 1.0) ba = 1.0;
                ba *= g_ln_content_a.cur * ln_close_panel_fade;
            }
            double panel_w = ln_mode_w(g_ln_mode);
            double panel_h = ln_mode_h(g_ln_mode);
            double lw_full = fmax((double)compact_w, panel_w);
            double px = ((double)bar_w - lw_full) * 0.5;
            double py = g_cfg.bar_height + 2.0;
            cairo_save(cr);
            rounded_rect(cr, ins, ins, bar_w - g_cfg.border_w, bar_h - g_cfg.border_w, rad);
            cairo_clip(cr);
            if (ln_close_dock && ln_close_dock_a > 0.01) {
                int saved_hits_d = g_nhits;
                nt_dock_draw(cr, g_cfg.border_w * 0.5, g_cfg.bar_height, bar_w - g_cfg.border_w,
                             ln_close_dock_a, dock_osd_h, dock_card_h);
                g_nhits = saved_hits_d;
            }
            bool use_cache = (g_ln_animating && !g_ln_query[0] && !g_ln_sel_anim);
            if (use_cache) {
                double csc = g_render_sc > 0.25 ? g_render_sc : 1.0;
                uint64_t wp_gen = (g_ln_mode < 2) ? g_ln_wp_surf_gen : 0;
                if (!g_panel_cache || g_panel_cache_mode != g_ln_mode ||
                    fabs(g_panel_cache_w - lw_full) > 0.5 || fabs(g_panel_cache_h - panel_h) > 0.5 ||
                    fabs(g_panel_cache_sc - csc) > 0.001 ||
                    g_panel_cache_wp_gen != wp_gen || g_panel_cache_pal_gen != g_pal_gen) {
                    panel_cache_free();
                    int cw = (int)ceil(lw_full * csc);
                    int ch = (int)ceil(panel_h * csc);
                    if (cw > 0 && ch > 0) {
                        g_panel_cache = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, cw, ch);
                        cairo_t *pcr = cairo_create(g_panel_cache);
                        cairo_scale(pcr, csc * PANEL_SCALE, csc * PANEL_SCALE);
                        int saved_hits = g_nhits;
                        draw_panel_body_dispatch(pcr, 0.0, 0.0, lw_full / PANEL_SCALE, panel_h / PANEL_SCALE, 1.0);
                        g_nhits = saved_hits;
                        cairo_destroy(pcr);
                        cairo_surface_flush(g_panel_cache);
                        g_panel_cache_mode = g_ln_mode;
                        g_panel_cache_w = lw_full;
                        g_panel_cache_h = panel_h;
                        g_panel_cache_sc = csc;
                        g_panel_cache_wp_gen = wp_gen;
                        g_panel_cache_pal_gen = g_pal_gen;
                    }
                }
                if (g_panel_cache && ba > 0.01) {
                    double dpx = px, dpy = py;
                    cairo_user_to_device(cr, &dpx, &dpy);
                    cairo_save(cr);
                    cairo_identity_matrix(cr);
                    cairo_set_source_surface(cr, g_panel_cache, floor(dpx + 0.5), floor(dpy + 0.5));
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
                    cairo_paint_with_alpha(cr, ba);
                    cairo_restore(cr);
                }
            } else {
                if (!g_ln_animating && g_panel_cache) panel_cache_free();
                cairo_save(cr);
                cairo_translate(cr, px, py);
                cairo_scale(cr, PANEL_SCALE, PANEL_SCALE);
                int h0 = g_nhits;
                draw_panel_body_dispatch(cr, 0.0, 0.0, lw_full / PANEL_SCALE, panel_h / PANEL_SCALE, ba);
                for (int hi = h0; hi < g_nhits; hi++) {
                    g_hits[hi].x = px + g_hits[hi].x * PANEL_SCALE;
                    g_hits[hi].y = py + g_hits[hi].y * PANEL_SCALE;
                    g_hits[hi].w *= PANEL_SCALE;
                    g_hits[hi].h *= PANEL_SCALE;
                }
                if (g_ln_mode == 4)
                    cc_transform_coords(px, PANEL_SCALE);
                cairo_restore(cr);
            }
            /* Clear first-frame latch regardless of cache path; otherwise closing
             * with an active query or selection animation deadlocks open. */
            if (g_ln_anim_first_frame) {
                g_ln_anim_first_frame = false;
                g_ln_anim_t0 = anim_now_sec();
            }
            cairo_restore(cr);
        } else {
            if (g_panel_cache) panel_cache_free();
            if (g_cfg.dock_mode && (dock_a > 0.01 || nt_dock_has_ghost())) {
                cairo_save(cr);
                rounded_rect(cr, ins, ins, bar_w - g_cfg.border_w, bar_h - g_cfg.border_w, rad);
                cairo_clip(cr);
                nt_dock_draw(cr, g_cfg.border_w * 0.5, g_cfg.bar_height, bar_w - g_cfg.border_w,
                             dock_a, dock_osd_h, dock_card_h);
                cairo_restore(cr);
            } else if (g_media_card_anim.cur > 0.005) {
                cairo_save(cr);
                rounded_rect(cr, ins, ins, bar_w - g_cfg.border_w, bar_h - g_cfg.border_w, rad);
                cairo_clip(cr);
                draw_media_hover_card(cr, g_cfg.border_w * 0.5, g_cfg.bar_height,
                                      bar_w - g_cfg.border_w, MEDIA_CARD_H, g_media_card_anim.cur);
                cairo_restore(cr);
            }
        }
        /* Stroke outer border last so bottom drain bars never clip the frame. */
        if (g_cfg.border_w > 0.01) {
            rounded_rect(cr, ins, ins, bar_w - g_cfg.border_w, bar_h - g_cfg.border_w, rad);
            set_color(cr, dock_crit ? g_pal.color12 : g_pal.border);
            cairo_set_line_width(cr, g_cfg.border_w);
            cairo_stroke(cr);
        }
    }

    g_object_unref(l_clk); g_object_unref(l_snd); g_object_unref(l_net);
    if (l_art) g_object_unref(l_art);
    if (l_dash) g_object_unref(l_dash);
    if (l_ttl) g_object_unref(l_ttl);
    if (l_vol_d) g_object_unref(l_vol_d);
    if (l_mic_d) g_object_unref(l_mic_d);
    if (l_net_d) g_object_unref(l_net_d);
    if (l_bat) g_object_unref(l_bat);
    if (l_bat_d) g_object_unref(l_bat_d);
    if (l_bl) g_object_unref(l_bl);
    if (l_tmp) g_object_unref(l_tmp);
    if (l_wth) g_object_unref(l_wth);
    if (l_prof) g_object_unref(l_prof);
    if (l_rec) g_object_unref(l_rec);
    for (int i = 0; i < nws; i++) g_object_unref(l_ws[i]);
}

static bool bar_panel_open(void) {
    return g_ln_open || g_ln_prog > 0.001;
}

static bool bar_needs_continuous_redraw(void) {
    /* Media card open/close/seek transitions are already tracked in ui_anims_active();
     * when settled open, position updates at 1 Hz without spinning at display refresh rate. */
    return g_ln_animating || g_ln_w_anim.anim || g_ln_h_anim.anim ||
           g_ln_content_a.anim || g_ln_sel_anim || g_wp_scroll.anim ||
           ui_anims_active() || nt_dock_needs_frame() || cc_split_needs_frame() ||
           wf_needs_frame();
}

static void on_frame_done(void *data, struct wl_callback *cb, uint32_t time) {
    (void)data;
    (void)time;
    wl_callback_destroy(cb);
    if (g_frame_cb == cb) g_frame_cb = NULL;
    if (bar_needs_continuous_redraw()) g_dirty = true;
}

static const struct wl_callback_listener g_frame_listener = {
    .done = on_frame_done,
};

static double bar_ui_scale(void) {
    return (g_cfg.force_scale > 0.25) ? g_cfg.force_scale : 1.0;
}

static cairo_surface_t *g_msurf = NULL;
static cairo_t *g_mcr = NULL;

static void render(void) {
    if (!g_configured || !g_shm || !g_surface) return;
    double now_ts = anim_now_sec();
    if (g_frame_cb && (now_ts - g_last_render_ts) < 0.05) return;
    if (g_frame_cb) {
        wl_callback_destroy(g_frame_cb);
        g_frame_cb = NULL;
    }
    g_dirty = false;
    g_last_render_ts = now_ts;

    double ui_sc = bar_ui_scale();
    bool use_frac = (g_frac_scale > 0.0 && g_viewport != NULL);
    double dev_sc = use_frac ? g_frac_scale : (double)(g_output_scale > 0 ? g_output_scale : 1);
    double sc = ui_sc * dev_sc;
    g_render_sc = sc;

    double bar_w = 1.0, bar_h = (double)g_cfg.bar_height;
    if (!g_msurf) {
        g_msurf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
        g_mcr = cairo_create(g_msurf);
    }
    cairo_identity_matrix(g_mcr);
    cairo_scale(g_mcr, sc, sc);
    draw_capsule(g_mcr, &bar_w, &bar_h, false);

    int canvas_w = (int)ceil(bar_w), canvas_h = (int)ceil(bar_h);
    if (g_ln_prog > 0.001) {
        double target_pw = fmax(bar_w, fmax(ln_mode_w(g_ln_mode), g_ln_w_anim.cur));
        double target_ph = fmax(bar_h, g_cfg.bar_height + fmax(ln_mode_h(g_ln_mode), g_ln_h_anim.cur) + 2.0);
        int want_w = (int)ceil(target_pw);
        int want_h = (int)ceil(target_ph);
        if (want_w > g_panel_canvas_w) g_panel_canvas_w = want_w;
        if (want_h > g_panel_canvas_h) g_panel_canvas_h = want_h;
        if (!g_ln_animating && !g_ln_w_anim.anim && !g_ln_h_anim.anim) {
            g_panel_canvas_w = want_w;
            g_panel_canvas_h = want_h;
        }
        canvas_w = g_panel_canvas_w;
        canvas_h = g_panel_canvas_h;
    } else if (nt_dock_geom_animating()) {
        int want_w = canvas_w, want_h = canvas_h;
        nt_dock_canvas_bounds(bar_w, bar_h, &want_w, &want_h);
        if (want_w > g_panel_canvas_w) g_panel_canvas_w = want_w;
        if (want_h > g_panel_canvas_h) g_panel_canvas_h = want_h;
        canvas_w = g_panel_canvas_w;
        canvas_h = g_panel_canvas_h;
    } else if (g_media_card_anim.cur > 0.005 || g_media_card_anim.anim) {
        /* Hold SHM & layer-shell canvas at full hover-card size throughout open/close
         * so frames never thrash memfd_create/mmap or set_size round-trips. */
        int want_w = (int)ceil(fmax(bar_w, MEDIA_CARD_W));
        int want_h = (int)ceil(g_cfg.bar_height + MEDIA_CARD_H);
        if (want_w > g_panel_canvas_w) g_panel_canvas_w = want_w;
        if (want_h > g_panel_canvas_h) g_panel_canvas_h = want_h;
        canvas_w = g_panel_canvas_w;
        canvas_h = g_panel_canvas_h;
    } else {
        g_panel_canvas_w = 0;
        g_panel_canvas_h = 0;
    }

    int surf_w = (int)ceil(canvas_w * ui_sc);
    if (surf_w & 1) surf_w++;
    int surf_h = (int)ceil(canvas_h * ui_sc);
    int buf_w = (int)ceil(surf_w * dev_sc);
    int buf_h = (int)ceil(surf_h * dev_sc);
    BarShmSlot *sb = acquire_bar_shm_buf(buf_w, buf_h);
    if (!sb) return;
    memset(sb->data, 0, sb->size);

    double logical_buf_w = (double)buf_w / sc;
    g_canvas_x_off = (logical_buf_w - bar_w) * 0.5;
    if (g_canvas_x_off < 0.0) g_canvas_x_off = 0.0;
    cairo_surface_t *surf = cairo_image_surface_create_for_data(
        sb->data, CAIRO_FORMAT_ARGB32, sb->w, sb->h, sb->stride);
    cairo_t *cr = cairo_create(surf);
    cairo_scale(cr, sc, sc);
    if (g_canvas_x_off > 0.0001)
        cairo_translate(cr, g_canvas_x_off, 0.0);

    draw_capsule(cr, &bar_w, &bar_h, true);

    cairo_destroy(cr);
    cairo_surface_flush(surf);
    cairo_surface_destroy(surf);

    int excl_h = (int)lround(g_cfg.bar_height * ui_sc);
    bool want_overlay = (g_ln_open || g_ln_prog > 0.001 || g_media_card_anim.cur > 0.005 ||
                         (g_cfg.dock_mode && (bar_h > g_cfg.bar_height + 0.1 ||
                                              nt_dock_has_active_content() ||
                                              nt_dock_has_ghost() ||
                                              nt_dock_geom_animating())));
    if (g_layer_shell_ver >= 2 && want_overlay != g_layer_overlay) {
        g_layer_overlay = want_overlay;
        zwlr_layer_surface_v1_set_layer(g_layer,
            want_overlay ? ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY : ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    }
    if (surf_w != g_cur_w || surf_h != g_cur_h) {
        g_cur_w = surf_w;
        g_cur_h = surf_h;
        zwlr_layer_surface_v1_set_size(g_layer, (uint32_t)surf_w, (uint32_t)surf_h);
        if (!g_ln_open && g_ln_prog <= 0.001 && !g_cfg.dock_mode && g_excl_h != excl_h) {
            g_excl_h = excl_h;
            zwlr_layer_surface_v1_set_exclusive_zone(g_layer, excl_h);
        }
    }
    if (use_frac) {
        wl_surface_set_buffer_scale(g_surface, 1);
        wp_viewport_set_destination(g_viewport, surf_w, surf_h);
    } else {
        wl_surface_set_buffer_scale(g_surface, g_output_scale > 0 ? g_output_scale : 1);
    }
    wl_surface_attach(g_surface, sb->buf, 0, 0);
    wl_surface_damage_buffer(g_surface, 0, 0, sb->w, sb->h);
    if (bar_needs_continuous_redraw() && !g_frame_cb) {
        g_frame_cb = wl_surface_frame(g_surface);
        wl_callback_add_listener(g_frame_cb, &g_frame_listener, NULL);
    }
    wl_surface_commit(g_surface);
}

/* ---- Hit testing & pointer ---- */

static HitBox *find_hit(double x, double y) {
    for (int i = 0; i < g_nhits; i++) {
        HitBox *h = &g_hits[i];
        if (x >= h->x && x <= h->x + h->w && y >= h->y && y <= h->y + h->h)
            return h;
    }
    return NULL;
}

static void update_hover(void) {
    HitBox *h = (g_ptr_x >= 0 && g_ptr_y >= 0) ? find_hit(g_ptr_x, g_ptr_y) : NULL;
    int new_ws = (h && h->kind == HIT_WS) ? h->arg - 1 : -1;
    bool new_snd = (h && (h->kind == HIT_SOUND || h->kind == HIT_MIC));
    bool new_seek = (!g_ln_open && (g_media_seek_dragging || (h && h->kind == HIT_MEDIA_SEEK)));
    bool new_med = (h && (h->kind == HIT_MEDIA ||
                          (!g_ln_open && (h->kind == HIT_MEDIA_CARD ||
                                          h->kind == HIT_MEDIA_SEEK ||
                                          h->kind == HIT_CC_MEDIA_PREV ||
                                          h->kind == HIT_CC_MEDIA_TOGGLE ||
                                          h->kind == HIT_CC_MEDIA_NEXT))));
    bool new_net = (h && h->kind == HIT_NET);
    bool new_bat = (h && (h->kind == HIT_BAT || h->kind == HIT_BAT_DRAWER || h->kind == HIT_BL || h->kind == HIT_PROFILE));
    if (new_ws != g_ws_hover) {
        g_ws_hover = new_ws;
        for (int i = 0; i < MAX_TAGS; i++)
            anim_set_target_dur(&g_ws_hov[i], i == new_ws ? 1.0 : 0.0,
                                i == new_ws ? g_cfg.ws_anim_open : g_cfg.ws_anim_close);
        g_dirty = true;
    }
    if (new_snd != g_sound_hover) {
        g_sound_hover = new_snd;
        anim_set_target_dur(&g_snd_anim, (new_snd && !g_media.active) ? 1.0 : 0.0,
                            new_snd ? g_cfg.drawer_anim_open : g_cfg.drawer_anim_close);
        g_dirty = true;
    }
    if (new_net != g_net_hover) {
        g_net_hover = new_net;
        anim_set_target_dur(&g_net_anim, new_net ? 1.0 : 0.0,
                            new_net ? g_cfg.drawer_anim_open : g_cfg.drawer_anim_close);
        g_dirty = true;
    }
    if (new_bat != g_bat_hover) {
        g_bat_hover = new_bat;
        anim_set_target_dur(&g_bat_anim, new_bat ? 1.0 : 0.0,
                            new_bat ? g_cfg.drawer_anim_open : g_cfg.drawer_anim_close);
        g_dirty = true;
    }
    if (new_seek != g_media_seek_hover) {
        g_media_seek_hover = new_seek;
        anim_set_target_dur(&g_media_seek_anim, new_seek ? 1.0 : 0.0, new_seek ? 0.14 : 0.16);
        g_dirty = true;
    }
    if (new_seek) {
        g_media_seek_hov_x = g_ptr_x;
        g_dirty = true;
    }
    if (new_med != g_media_hover) {
        g_media_hover = new_med;
        g_media_hover_leave_ts = new_med ? 0.0 : anim_now_sec();
        g_dirty = true;
    }
    if (g_ln_open && h && h->kind == HIT_LN_ROW && h->arg != g_ln_sel) {
        ln_set_sel(h->arg);
        g_dirty = true;
    }
    wf_on_hover(h);
}

static void ptr_enter(void *data, struct wl_pointer *ptr, uint32_t serial,
                      struct wl_surface *surface, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr;
    g_ptr_serial = serial;
    double x = wl_fixed_to_double(sx);
    double y = wl_fixed_to_double(sy);
    double ui_sc = bar_ui_scale();
    if (nt_is_toast_surface(surface)) {
        nt_set_ptr_surface(surface, x / ui_sc, y / ui_sc);
        return;
    }
    nt_set_ptr_surface(surface, x, y);
    x = x / ui_sc - g_canvas_x_off;
    y /= ui_sc;
    g_ptr_x = x;
    g_ptr_y = y;
    if (g_ln_open && g_ln_mode == 4 && g_cc_drag_slider >= 0) {
        cc_apply_slider_x(g_cc_drag_slider, x);
        return;
    }
    update_hover();
}

static void ptr_leave(void *data, struct wl_pointer *ptr, uint32_t serial, struct wl_surface *surface) {
    (void)data; (void)ptr; (void)serial;
    nt_clear_ptr_surface(surface);
    if (nt_is_toast_surface(surface)) return;
    g_ptr_x = g_ptr_y = -1;
    g_cc_drag_slider = -1;
    if (g_media_seek_dragging) {
        g_media_seek_dragging = false;
        media_seek_apply(g_media_seek_last_x, true);
    }
    update_hover();
}

static void ptr_motion(void *data, struct wl_pointer *ptr, uint32_t time, wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)ptr; (void)time;
    double x = wl_fixed_to_double(sx);
    double y = wl_fixed_to_double(sy);
    double ui_sc = bar_ui_scale();
    if (nt_ptr_is_toast()) {
        nt_toast_motion(x / ui_sc, y / ui_sc);
        return;
    }
    x = x / ui_sc - g_canvas_x_off;
    y /= ui_sc;
    g_ptr_x = x;
    g_ptr_y = y;
    if (g_media_seek_dragging) {
        g_media_seek_last_x = x;
        media_seek_apply(x, false);
        return;
    }
    if (g_ln_open && g_ln_mode == 4 && g_cc_drag_slider >= 0) {
        cc_apply_slider_x(g_cc_drag_slider, x);
        return;
    }
    update_hover();
}

static void ptr_button(void *data, struct wl_pointer *ptr, uint32_t serial, uint32_t time,
                       uint32_t button, uint32_t state) {
    (void)data; (void)ptr; (void)serial; (void)time;
    if (state != WL_POINTER_BUTTON_STATE_PRESSED) {
        if (button == BTN_LEFT) {
            g_cc_drag_slider = -1;
            if (g_media_seek_dragging) {
                g_media_seek_dragging = false;
                /* Use last in-surface drag coordinate so releasing after ptr_leave
                 * does not jump the track to 0:00 via g_ptr_x == -1. */
                media_seek_apply(g_media_seek_last_x, true);
                update_hover();
            }
        }
        return;
    }
    if (nt_ptr_is_toast()) {
        if (button == BTN_LEFT) nt_toast_click_cur();
        return;
    }
    HitBox *h = find_hit(g_ptr_x, g_ptr_y);
    if (!h) return;
    if (button == BTN_LEFT) {
        if (h->kind == HIT_CLOCK) {
            g_clock_alt = !g_clock_alt;
            g_dirty = true;
        } else if (h->kind == HIT_WS) {
            char cmd[32];
            snprintf(cmd, sizeof(cmd), "view %d\n", h->arg);
            ipc_send_cmd(cmd);
        } else if (h->kind == HIT_SOUND) {
            toggle_sound_mute();
        } else if (h->kind == HIT_MIC) {
            toggle_mic_mute();
        } else if (h->kind == HIT_MEDIA) {
            toggle_media_playpause();
        } else if (h->kind == HIT_MEDIA_SEEK) {
            g_media_seek_dragging = true;
            g_media_seek_last_x = g_ptr_x;
            media_seek_apply(g_ptr_x, false);
        } else if (h->kind == HIT_NET) {
            ln_toggle_wifi();
        } else if (h->kind == HIT_PROFILE) {
            cycle_profile();
        } else if (h->kind == HIT_BAT) {
            open_battery_monitor();
        } else if (h->kind == HIT_LN_APPS) {
            ln_switch_mode(0);
        } else if (h->kind == HIT_LN_RUN) {
            ln_switch_mode(1);
        } else if (h->kind == HIT_LN_WALLS) {
            ln_switch_mode(2);
        } else if (h->kind == HIT_LN_CLIP) {
            ln_switch_mode(3);
        } else if (h->kind == HIT_LN_ROW) {
            g_ln_sel = h->arg;
            ln_launch_selected();
        } else if (h->kind == HIT_WP_CARD) {
            if (h->arg == g_wp_sel) wp_apply_selected();
            else wp_set_sel(h->arg);
        } else if (h->kind == HIT_CLIP_PIN) {
            clip_toggle_pin_at(h->arg);
        } else if (h->kind == HIT_CLIP_DEL) {
            clip_remove_at(h->arg);
        } else if (h->kind == HIT_CLIP_CLEAR) {
            bool sh = g_xkb_state &&
                xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
            clip_clear(sh);
        } else if (h->kind == HIT_CLIP_FILTER) {
            g_clip_filter_tab = h->arg;
            g_clip_sel = 0;
            g_clip_row_scroll = 0;
            clip_refilter();
            g_dirty = true;
        } else if (h->kind == HIT_CLIP_COPY) {
            clip_copy_selected();
        } else if (h->kind == HIT_CLIP_BACK) {
            clip_free_preview();
            g_dirty = true;
        } else if (h->kind == HIT_CLIP_CARD) {
            if (h->arg == g_clip_sel) clip_copy_selected();
            else { g_clip_sel = h->arg; g_dirty = true; }
        } else if (h->kind == HIT_CC_WIFI) {
            ln_switch_mode(6);
        } else if (h->kind == HIT_CC_BT) {
            cc_toggle_bt();
        } else if (h->kind == HIT_CC_DND) {
            nt_toggle_dnd();
            cc_split_trigger(1);
        } else if (h->kind == HIT_CC_BOOST) {
            cc_toggle_boost();
        } else if (h->kind == HIT_CC_CHARGE) {
            cc_toggle_charge();
        } else if (h->kind == HIT_CC_MODE3D) {
            cc_toggle_mode_3d();
        } else if (h->kind == HIT_CC_PROFILE) {
            set_profile_mode(h->arg);
            cc_refresh_boost();
        } else if (h->kind == HIT_CC_SLIDER) {
            g_cc_drag_slider = h->arg;
            cc_apply_slider_x(h->arg, g_ptr_x);
        } else if (h->kind == HIT_CC_MEDIA_PREV) {
            spawn_cmd("playerctl previous");
        } else if (h->kind == HIT_CC_MEDIA_TOGGLE) {
            toggle_media_playpause();
        } else if (h->kind == HIT_CC_MEDIA_NEXT) {
            spawn_cmd("playerctl next");
        } else if (h->kind == HIT_CC_NT_CLEAR) {
            cc_reset_notif_anims();
            nt_hist_clear_all();
        } else if (h->kind == HIT_CC_NT_CLEAR_APP) {
            if (g_cc_expanded_app[0]) nt_hist_clear_app(g_cc_expanded_app);
            cc_collapse_group();
        } else if (h->kind == HIT_CC_NT_COLLAPSE) {
            cc_collapse_group();
        } else if (h->kind == HIT_CC_NT_BODY_TOGGLE) {
            cc_toggle_body_expand((uint32_t)h->arg);
        } else if (h->kind == HIT_CC_NT_GROUP) {
            cc_expand_group(h->arg);
        } else if (h->kind == HIT_CC_NT_DEL) {
            nt_hist_remove_id((uint32_t)h->arg);
        } else if (h->kind == HIT_PWR_CARD) {
            pwr_activate(h->arg);
        } else if (h->kind == HIT_PWR_CANCEL) {
            g_pwr_confirm = -1;
            g_dirty = true;
        } else if (h->kind == HIT_PWR_CONFIRM) {
            pwr_exec(h->arg);
        } else if (h->kind == HIT_TOAST) {
            nt_click_toast_at(h->arg);
        } else if (h->kind == HIT_REC) {
            spawn_cmd("fioren-rec stop");
        } else if (wf_handle_click(h)) {
            return;
        }
    } else if (button == BTN_MIDDLE && (h->kind == HIT_MEDIA || h->kind == HIT_SOUND)) {
        if (g_media.active)
            toggle_media_playpause();
    } else if (button == BTN_RIGHT && (h->kind == HIT_NET || h->kind == HIT_CC_WIFI)) {
        wf_toggle_radio();
    }
}

static void ptr_axis(void *data, struct wl_pointer *ptr, uint32_t time, uint32_t axis, wl_fixed_t value) {
    (void)data; (void)ptr; (void)time;
    double v = wl_fixed_to_double(value);
    if (v == 0.0) return;
    if (g_ln_open && g_ptr_y > g_cfg.bar_height) {
        if (g_ln_mode == 6 && axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            wf_scroll_by(v > 0 ? 1 : -1);
            return;
        }
        if (g_ln_mode == 4 && axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            HitBox *hc = find_hit(g_ptr_x, g_ptr_y);
            if (hc && hc->kind == HIT_CC_SLIDER) {
                if (hc->arg == 0) adjust_sound_vol(v < 0 ? g_cfg.vol_step_pct : -g_cfg.vol_step_pct);
                else if (hc->arg == 1) adjust_mic_vol(v < 0 ? g_cfg.vol_step_pct : -g_cfg.vol_step_pct);
                else if (hc->arg == 2) adjust_backlight(v < 0 ? g_cfg.bl_step_pct : -g_cfg.bl_step_pct);
            } else if (cc_is_notif_col(g_ptr_x)) {
                cc_scroll_by(v * 2.4);
            }
            return;
        }
        if (g_ln_mode == 3 && axis == WL_POINTER_AXIS_VERTICAL_SCROLL) {
            g_scroll_acc_clip += v;
            double thr = g_cfg.scroll_threshold > 1.0 ? g_cfg.scroll_threshold : 8.0;
            if (fabs(g_scroll_acc_clip) >= thr) {
                int steps = (int)(g_scroll_acc_clip / thr);
                g_scroll_acc_clip -= steps * thr;
                clip_scroll_rows(steps > 0 ? 1 : -1);
            }
            return;
        }
        if (g_ln_mode == 2 && (axis == WL_POINTER_AXIS_VERTICAL_SCROLL || axis == WL_POINTER_AXIS_HORIZONTAL_SCROLL)) {
            g_scroll_acc_wp += v;
            double thr = g_cfg.scroll_threshold > 1.0 ? g_cfg.scroll_threshold : 8.0;
            if (fabs(g_scroll_acc_wp) >= thr) {
                int steps = (int)(g_scroll_acc_wp / thr);
                g_scroll_acc_wp -= steps * thr;
                wp_move_sel(steps > 0 ? 1 : -1);
            }
            return;
        }
        if (axis == WL_POINTER_AXIS_VERTICAL_SCROLL)
            ln_move_sel(v < 0 ? -1 : 1);
        return;
    }
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    HitBox *h = find_hit(g_ptr_x, g_ptr_y);
    if (!h) return;
    if (h->kind == HIT_WS) {
        ipc_send_cmd(v < 0 ? "view prev\n" : "view next\n");
    } else if (h->kind == HIT_SOUND) {
        g_scroll_acc_vol += v;
        if (fabs(g_scroll_acc_vol) >= g_cfg.scroll_threshold) {
            int steps = (int)(g_scroll_acc_vol / g_cfg.scroll_threshold);
            g_scroll_acc_vol -= steps * g_cfg.scroll_threshold;
            adjust_sound_vol(steps > 0 ? -g_cfg.vol_step_pct : g_cfg.vol_step_pct);
        }
    } else if (h->kind == HIT_MIC) {
        g_scroll_acc_mic += v;
        if (fabs(g_scroll_acc_mic) >= g_cfg.scroll_threshold) {
            int steps = (int)(g_scroll_acc_mic / g_cfg.scroll_threshold);
            g_scroll_acc_mic -= steps * g_cfg.scroll_threshold;
            adjust_mic_vol(steps > 0 ? -g_cfg.vol_step_pct : g_cfg.vol_step_pct);
        }
    } else if (h->kind == HIT_BL) {
        g_scroll_acc_bl += v;
        if (fabs(g_scroll_acc_bl) >= g_cfg.scroll_threshold) {
            int steps = (int)(g_scroll_acc_bl / g_cfg.scroll_threshold);
            g_scroll_acc_bl -= steps * g_cfg.scroll_threshold;
            adjust_backlight(steps > 0 ? -g_cfg.bl_step_pct : g_cfg.bl_step_pct);
        }
    }
}

static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }

static const struct wl_pointer_listener g_ptr_listener = {
    .enter = ptr_enter,
    .leave = ptr_leave,
    .motion = ptr_motion,
    .button = ptr_button,
    .axis = ptr_axis,
    .frame = ptr_frame,
    .axis_source = ptr_axis_source,
    .axis_stop = ptr_axis_stop,
    .axis_discrete = ptr_axis_discrete,
};

static void seat_caps(void *data, struct wl_seat *seat, uint32_t caps) {
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_ptr) {
        g_ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_ptr, &g_ptr_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_POINTER) && g_ptr) {
        if (g_seat_ver >= 3) wl_pointer_release(g_ptr);
        else wl_pointer_destroy(g_ptr);
        g_ptr = NULL;
        g_media_seek_dragging = false;
        g_media_hover = false;
        g_media_hover_leave_ts = 0.0;
        g_cc_drag_slider = -1;
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_kbd) {
        g_kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_kbd, &g_kbd_listener, NULL);
    } else if (!(caps & WL_SEAT_CAPABILITY_KEYBOARD) && g_kbd) {
        if (g_seat_ver >= 3) wl_keyboard_release(g_kbd);
        else wl_keyboard_destroy(g_kbd);
        g_kbd = NULL;
        g_kbd_rep_key = 0;
    }
}

static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }

static const struct wl_seat_listener g_seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

#define MAX_WL_OUTPUTS 16
typedef struct {
    uint32_t name;
    struct wl_output *out;
    int scale;
} BarOutput;
static BarOutput g_outputs[MAX_WL_OUTPUTS];
static int g_noutputs = 0;

static void outputs_recompute_scale(void) {
    int mx = 1;
    for (int i = 0; i < g_noutputs; i++) {
        if (g_outputs[i].scale > mx) mx = g_outputs[i].scale;
    }
    if (mx != g_output_scale) {
        g_output_scale = mx;
        g_dirty = true;
    }
}

static void output_geom(void *d, struct wl_output *o, int32_t x, int32_t y, int32_t pw, int32_t ph,
                        int32_t sub, const char *mk, const char *md, int32_t tr) {
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph; (void)sub; (void)mk; (void)md; (void)tr;
}
static void output_mode(void *d, struct wl_output *o, uint32_t f, int32_t w, int32_t h, int32_t r) {
    (void)d; (void)o; (void)f; (void)w; (void)h; (void)r;
}
static void output_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void output_scale(void *d, struct wl_output *o, int32_t factor) {
    (void)d;
    if (factor <= 0) return;
    for (int i = 0; i < g_noutputs; i++) {
        if (g_outputs[i].out == o) {
            g_outputs[i].scale = factor;
            break;
        }
    }
    outputs_recompute_scale();
}

static const struct wl_output_listener g_output_listener = {
    .geometry = output_geom,
    .mode = output_mode,
    .done = output_done,
    .scale = output_scale,
};

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *surf,
                            uint32_t serial, uint32_t w, uint32_t h) {
    (void)data; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(surf, serial);
    g_configured = true;
    g_dirty = true;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *surf) {
    (void)data; (void)surf;
    /* Output resets / hotplug / s2idle resume can close a layer surface.
     * Re-attach smoothly instead of killing the long-running bar daemon. */
    if (g_frame_cb) { wl_callback_destroy(g_frame_cb); g_frame_cb = NULL; }
    if (g_layer) { zwlr_layer_surface_v1_destroy(g_layer); g_layer = NULL; }
    g_configured = false;
    g_layer_overlay = false;
    g_cur_w = g_cur_h = 0;
    g_layer_need_recreate = true;
    g_layer_recreate_at = anim_now_sec() + 0.25;
}

static const struct zwlr_layer_surface_v1_listener g_layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

static bool bar_create_layer_surface(void) {
    if (!g_layer_shell || !g_surface) return false;
    if (g_layer) { zwlr_layer_surface_v1_destroy(g_layer); g_layer = NULL; }
    g_layer = zwlr_layer_shell_v1_get_layer_surface(
        g_layer_shell, g_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_TOP, "fioren-bar");
    if (!g_layer) return false;
    double init_sc = bar_ui_scale();
    int init_excl = (int)lround(g_cfg.bar_height * init_sc);
    zwlr_layer_surface_v1_set_anchor(g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP);
    zwlr_layer_surface_v1_set_margin(g_layer, (int)lround(g_cfg.margin_top * init_sc),
                                     (int)lround(g_cfg.margin_lr * init_sc), 0,
                                     (int)lround(g_cfg.margin_lr * init_sc));
    zwlr_layer_surface_v1_set_size(g_layer, (uint32_t)lround(160 * init_sc), (uint32_t)init_excl);
    zwlr_layer_surface_v1_set_exclusive_zone(g_layer, init_excl);
    g_excl_h = init_excl;
    g_layer_overlay = false;
    zwlr_layer_surface_v1_set_keyboard_interactivity(g_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    zwlr_layer_surface_v1_add_listener(g_layer, &g_layer_listener, NULL);
    wl_surface_commit(g_surface);
    g_layer_need_recreate = false;
    return true;
}

static void frac_preferred_scale(void *d, struct wp_fractional_scale_v1 *fs, uint32_t scale120) {
    (void)d; (void)fs;
    double ns = (double)scale120 / 120.0;
    if (ns > 0.25 && fabs(ns - g_frac_scale) > 0.001) {
        g_frac_scale = ns;
        g_dirty = true;
    }
}

static const struct wp_fractional_scale_v1_listener g_frac_listener = {
    .preferred_scale = frac_preferred_scale,
};

#include "notify.h"
#include "control.h"
#include "power.h"
#include "wifi.h"

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t ver) {
    (void)data;
    if (!strcmp(iface, wl_compositor_interface.name))
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, ver < 4 ? ver : 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, wl_seat_interface.name)) {
        g_seat_ver = ver < 5 ? ver : 5;
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, g_seat_ver);
        wl_seat_add_listener(g_seat, &g_seat_listener, NULL);
    } else if (!strcmp(iface, wl_output_interface.name)) {
        if (g_noutputs < MAX_WL_OUTPUTS) {
            struct wl_output *out = wl_registry_bind(reg, name, &wl_output_interface, ver < 2 ? ver : 2);
            if (out) {
                g_outputs[g_noutputs++] = (BarOutput){ .name = name, .out = out, .scale = 1 };
                wl_output_add_listener(out, &g_output_listener, NULL);
                if (g_layer_need_recreate) g_layer_recreate_at = 0.0;
            }
        }
    } else if (!strcmp(iface, zwlr_layer_shell_v1_interface.name)) {
        g_layer_shell_ver = ver < 4 ? ver : 4;
        g_layer_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, g_layer_shell_ver);
    } else if (!strcmp(iface, wp_viewporter_interface.name)) {
        g_viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (!strcmp(iface, ext_data_control_manager_v1_interface.name)) {
        g_clip_mgr = wl_registry_bind(reg, name, &ext_data_control_manager_v1_interface, 1);
    } else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name)) {
        g_frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    }
}

static void reg_remove(void *d, struct wl_registry *r, uint32_t n) {
    (void)d; (void)r;
    for (int i = 0; i < g_noutputs; i++) {
        if (g_outputs[i].name == n) {
            wl_output_destroy(g_outputs[i].out);
            for (int j = i; j + 1 < g_noutputs; j++)
                g_outputs[j] = g_outputs[j + 1];
            g_noutputs--;
            outputs_recompute_scale();
            break;
        }
    }
}

static const struct wl_registry_listener g_reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGUSR1, on_sig);
    signal(SIGUSR2, on_sig);
    signal(SIGRTMIN + 1, on_sig);
    signal(SIGRTMIN + 2, on_sig);
    signal(SIGRTMIN + 3, on_sig);
    signal(SIGRTMIN + 4, on_sig);
    signal(SIGRTMIN + 5, on_sig);
    signal(SIGRTMIN + 6, on_sig);
    signal(SIGRTMIN + 7, on_sig);
    signal(SIGRTMIN + 8, on_sig);
    signal(SIGRTMIN + 9, on_sig);
    signal(SIGPIPE, SIG_IGN);

    g_start_mono = anim_now_sec();
    load_palette();
    detect_battery();
    detect_backlight();
    restore_backlight_state();
    detect_temp();
    update_battery();
    update_backlight();
    update_temp();
    update_profile();
    update_sound();
    update_net();
    cc_refresh_ssid();
    cc_restore_bt();
    cc_restore_charge_limit();
    read_weather_cache();
    maybe_refresh_weather();
    g_tags[0].active = true;
    g_ws_act[0].cur = g_ws_act[0].to = 1.0;

    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) {
        fprintf(stderr, "fioren-bar: cannot connect to Wayland display\n");
        return 1;
    }
    g_reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(g_reg, &g_reg_listener, NULL);
    wl_display_roundtrip(g_dpy);
    clip_try_init_wl();

    if (!g_comp || !g_shm || !g_layer_shell) {
        fprintf(stderr, "fioren-bar: missing compositor/shm/layer-shell\n");
        return 1;
    }

    g_surface = wl_compositor_create_surface(g_comp);
    if (g_viewporter)
        g_viewport = wp_viewporter_get_viewport(g_viewporter, g_surface);
    if (g_frac_mgr) {
        g_frac_obj = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_surface);
        wp_fractional_scale_v1_add_listener(g_frac_obj, &g_frac_listener, NULL);
    }
    if (!bar_create_layer_surface()) {
        fprintf(stderr, "fioren-bar: failed to create layer surface\n");
        return 1;
    }
    wl_display_roundtrip(g_dpy);
    clip_try_init_wl();

    ipc_connect_watch();
    pctl_connect();
    nt_start();
    g_osd_armed = true;

    int wl_fd = wl_display_get_fd(g_dpy);
    int last_min = -1;
    double last_sys = anim_now_sec();
    double last_bat_poll = last_sys;
    double last_temp_poll = last_sys;
    double last_fast = last_sys;
    double last_cfg = last_sys;

    while (g_running) {
        reap_abandoned_children();
        double now_mono = anim_now_sec();
        if (g_layer_need_recreate && g_noutputs > 0 && now_mono >= g_layer_recreate_at) {
            if (!bar_create_layer_surface())
                g_layer_recreate_at = now_mono + 1.0;
        }
        if (now_mono - last_cfg >= 2.0) {
            last_cfg = now_mono;
            if (cfg_files_changed() || pal_sources_changed()) g_reload = 1;
        }
        if (g_reload) {
            g_reload = 0;
            int old_bh = g_cfg.bar_height, old_mt = g_cfg.margin_top, old_mlr = g_cfg.margin_lr;
            double old_sc = g_cfg.force_scale;
            int old_fps = g_cfg.cava_fps;
            char old_wp[384], old_src_wp[384];
            snprintf(old_wp, sizeof(old_wp), "%s", g_cfg.ln_wallpaper);
            snprintf(old_src_wp, sizeof(old_src_wp), "%s", g_pal_watch.wp_path);
            load_palette();
            double new_sc = bar_ui_scale();
            int new_excl = (int)lround(g_cfg.bar_height * new_sc);
            if (g_layer && (old_mt != g_cfg.margin_top || old_mlr != g_cfg.margin_lr || fabs(old_sc - g_cfg.force_scale) > 0.001))
                zwlr_layer_surface_v1_set_margin(g_layer, (int)lround(g_cfg.margin_top * new_sc),
                                                 (int)lround(g_cfg.margin_lr * new_sc), 0,
                                                 (int)lround(g_cfg.margin_lr * new_sc));
            if (g_layer && (old_bh != g_cfg.bar_height || g_excl_h != new_excl) && !g_ln_open && g_ln_prog <= 0.001) {
                g_excl_h = new_excl;
                zwlr_layer_surface_v1_set_exclusive_zone(g_layer, new_excl);
            }
            if (old_fps != g_cfg.cava_fps && g_cava_fd >= 0) cava_stop();
            if (strcmp(old_wp, g_cfg.ln_wallpaper) != 0 || strcmp(old_src_wp, g_pal_watch.wp_path) != 0) {
                ln_free_wp();
                if (g_ln_open && g_ln_mode < 2) {
                    double sc = g_cfg.force_scale > 0.25 ? g_cfg.force_scale
                              : (g_frac_scale > 0.0 ? g_frac_scale : (double)(g_output_scale > 0 ? g_output_scale : 1));
                    ln_ensure_wp(sc);
                }
            }
            nt_apply_config_geom();
            cc_mcache_invalidate();
            g_has_cava = -1;
            g_dirty = true;
        }
        if (g_toggle_launcher) {
            g_toggle_launcher = 0;
            ln_toggle();
        }
        if (g_toggle_walls) {
            g_toggle_walls = 0;
            ln_toggle_walls();
        }
        if (g_toggle_clip) {
            g_toggle_clip = 0;
            ln_toggle_clip();
        }
        if (g_toggle_control) {
            g_toggle_control = 0;
            ln_toggle_control();
        }
        if (g_toggle_power) {
            g_toggle_power = 0;
            ln_toggle_power();
        }
        if (g_open_power) {
            g_open_power = 0;
            ln_open_power();
        }
        if (g_rec_check) {
            g_rec_check = 0;
            update_rec_state();
        }
        if (g_bl_check) {
            g_bl_check = 0;
            int old_bl = g_bl.pct;
            update_backlight();
            if (old_bl != g_bl.pct) {
                save_backlight_state(g_bl.pct);
                if (g_bat_hover) g_dirty = true;
                osd_show_brightness(g_bl.pct);
            }
        }
        if (g_vol_check) {
            g_vol_check = 0;
            if (pw_sock_ready() ? pw_read_sink() : (alsa_open() && alsa_read_state())) {
                if (g_audio_restored && (anim_now_sec() - g_start_mono) > 3.0) save_audio_state();
                g_dirty = true;
                osd_show_volume(g_sound.vol >= 0 ? g_sound.vol : 0, g_sound.muted);
            }
        }
        if (g_mic_check) {
            g_mic_check = 0;
            if (pw_sock_ready() ? pw_read_source() : (alsa_open() && alsa_read_state())) {
                if (g_audio_restored && (anim_now_sec() - g_start_mono) > 3.0) save_audio_state();
                g_dirty = true;
                osd_show_mic(g_sound.mic_vol >= 0 ? g_sound.mic_vol : 0, g_sound.mic_muted);
            }
        }
        ln_tick_anim();
        clip_drain_orphan_surfs();
        if (g_wp_need_free) {
            g_wp_need_free = false;
            wp_free_all();
            panel_cache_free();
            bar_trim_heap();
        }
        wp_poll_pending_pal();
        if (g_ln_open && g_ln_mode == 4 && !g_ln_animating)
            cc_refresh_state(false);
        if (anim_tick(&g_wp_scroll)) g_dirty = true;
        ln_kbd_repeat_tick();
        if (ui_anims_tick()) g_dirty = true;
        ipc_connect_watch();
        pctl_connect();
        cava_sync();
        if (!g_alsa_mx || (!g_audio_restored && pw_sock_ready())) {
            static double last_pw_try = 0.0;
            if (!g_alsa_mx || (now_mono - last_pw_try >= 0.5)) {
                last_pw_try = now_mono;
                int old_sv = g_sound.vol;
                bool old_sm = g_sound.muted;
                update_sound();
                if (old_sv != g_sound.vol || old_sm != g_sound.muted)
                    g_dirty = true;
            }
        }

        if (now_mono - last_fast >= (double)g_cfg.fast_poll_ms / 1000.0) {
            last_fast = now_mono;
            int old_bl = g_bl.pct;
            char old_pf[32];
            snprintf(old_pf, sizeof(old_pf), "%s", g_prof.name);
            update_backlight();
            update_profile();
            update_rec_state();
            if (old_bl != g_bl.pct) {
                if (g_bl.pct > 0) save_backlight_state(g_bl.pct);
                if (g_bat_hover) g_dirty = true;
                if (g_bl.pct > 0) osd_show_brightness(g_bl.pct);
            }
            if (strcmp(old_pf, g_prof.name) != 0) {
                if (g_bat_hover) g_dirty = true;
                osd_show_profile(g_prof.name);
            }
        }

        time_t now = time(NULL);
        struct tm tm_buf;
        struct tm *tm = localtime_r(&now, &tm_buf);
        if (tm && tm->tm_min != last_min) {
            last_min = tm->tm_min;
            g_dirty = true;
        }
        double sys_interval = g_cfg.sys_poll_sec > 0 ? (double)g_cfg.sys_poll_sec : 2.0;
        if (now_mono - last_sys >= sys_interval) {
            last_sys = now_mono;
            int old_pct = g_net.pct, old_nt = g_net.type, old_bc = g_bat.cap;
            int old_tc = g_temp.temp_c;
            char old_bs[24], old_sp[48], old_wt[32];
            snprintf(old_bs, sizeof(old_bs), "%s", g_bat.status);
            snprintf(old_sp, sizeof(old_sp), "%s", g_net.speed);
            snprintf(old_wt, sizeof(old_wt), "%s", g_weather);
            update_net();
            /* Throttle ACPI EC battery reads to 10s when idle (2s when hovered or low). */
            double bat_iv = (g_bat_hover || (g_bat.present && g_bat.cap <= 22)) ? sys_interval : 10.0;
            if (now_mono - last_bat_poll >= bat_iv) {
                last_bat_poll = now_mono;
                update_battery();
            }
            /* Only read hwmon temperature when battery drawer is hovered (or every 15s). */
            double temp_iv = g_bat_hover ? sys_interval : 15.0;
            if (now_mono - last_temp_poll >= temp_iv) {
                last_temp_poll = now_mono;
                update_temp();
            }
            cc_tick_charge_soak();
            {
                static bool bat_low_sent = false, bat_crit_sent = false;
                if (old_nt != g_net.type) {
                    cc_refresh_ssid();
                    if (g_net.type == 1) {
                        char nb[128];
                        snprintf(nb, sizeof(nb), "%s (%d%%)",
                                 g_cc_wifi_ssid[0] ? g_cc_wifi_ssid : g_net.ifname, g_net.pct);
                        nt_push_internal("Network", "Wi-Fi Connected", nb, 1, -1);
                    } else if (g_net.type == 2) {
                        nt_push_internal("Network", "Ethernet Connected",
                                         g_net.ifname[0] ? g_net.ifname : "Wired link active", 1, -1);
                    } else if (old_nt == 1) {
                        nt_push_internal("Network", "Wi-Fi Disconnected", "Connection lost", 1, -1);
                    } else if (old_nt == 2) {
                        nt_push_internal("Network", "Ethernet Disconnected", "Link lost", 1, -1);
                    }
                }
                if (g_bat.present) {
                    bool was_ac = (!strcmp(old_bs, "Charging") || !strcmp(old_bs, "Full") || !strcmp(old_bs, "Not charging"));
                    bool now_ac = (!strcmp(g_bat.status, "Charging") || !strcmp(g_bat.status, "Full") || !strcmp(g_bat.status, "Not charging"));
                    char bb[96];
                    if (now_ac) {
                        bat_low_sent = false;
                        bat_crit_sent = false;
                        if (!was_ac) {
                            snprintf(bb, sizeof(bb), "Battery at %d%%", g_bat.cap);
                            nt_push_internal("Battery", !strcmp(g_bat.status, "Full") ? "Battery Full" : "Charger Connected", bb, 0, 3500);
                        } else if (strcmp(old_bs, "Full") != 0 && !strcmp(g_bat.status, "Full")) {
                            nt_push_internal("Battery", "Battery Full", "100% charged", 0, 4000);
                        }
                    } else {
                        if (was_ac) {
                            snprintf(bb, sizeof(bb), "%d%% remaining", g_bat.cap);
                            nt_push_internal("Battery", "On Battery", bb, 0, 3500);
                        }
                        if (g_bat.cap >= 25) bat_low_sent = false;
                        if (g_bat.cap >= 15) bat_crit_sent = false;
                        if (g_bat.cap <= 10 && !bat_crit_sent) {
                            bat_crit_sent = true;
                            bat_low_sent = true;
                            snprintf(bb, sizeof(bb), "%d%% remaining \u2014 plug in charger now!", g_bat.cap);
                            nt_push_internal("Battery", "Battery Critical", bb, 2, 0);
                        } else if (g_bat.cap <= 20 && g_bat.cap > 10 && !bat_low_sent) {
                            bat_low_sent = true;
                            snprintf(bb, sizeof(bb), "%d%% remaining \u2014 consider charging.", g_bat.cap);
                            nt_push_internal("Battery", "Battery Low", bb, 1, 6000);
                        }
                    }
                }
            }
            media_recompute_active();
            read_weather_cache();
            maybe_refresh_weather();
            if (old_pct != g_net.pct || old_nt != g_net.type ||
                old_bc != g_bat.cap || strcmp(old_bs, g_bat.status) != 0 ||
                (g_net_hover && strcmp(old_sp, g_net.speed) != 0) ||
                (g_bat_hover && (old_tc != g_temp.temp_c || strcmp(old_wt, g_weather) != 0)))
                g_dirty = true;
        }

        wf_tick();
        media_card_tick();
        nt_tick_and_render();
        if (g_dirty) render();
        if (g_wp_need_free) {
            g_wp_need_free = false;
            wp_free_all();
            panel_cache_free();
            bar_trim_heap();
        }

        while (wl_display_prepare_read(g_dpy) != 0) {
            if (wl_display_dispatch_pending(g_dpy) < 0) {
                g_running = 0;
                break;
            }
        }
        if (!g_running) break;

        bool wl_need_write = false;
        if (wl_display_flush(g_dpy) < 0) {
            if (errno == EAGAIN) {
                wl_need_write = true;
            } else {
                wl_display_cancel_read(g_dpy);
                break;
            }
        }

        struct pollfd fds[16];
        int idx_ipc = -1, idx_pctl = -1, idx_cava = -1, idx_nt = -1;
        int idx_alsa = -1, n_alsa = 0, idx_wf[2] = { -1, -1 };
        int nfds = 0;
        fds[nfds++] = (struct pollfd){ .fd = wl_fd, .events = (short)(POLLIN | (wl_need_write ? POLLOUT : 0)) };
        if (g_ipc_fd >= 0) {
            idx_ipc = nfds;
            fds[nfds++] = (struct pollfd){ .fd = g_ipc_fd, .events = POLLIN };
        }
        if (g_pctl_fd >= 0) {
            idx_pctl = nfds;
            fds[nfds++] = (struct pollfd){ .fd = g_pctl_fd, .events = POLLIN };
        }
        if (g_cava_fd >= 0) {
            idx_cava = nfds;
            fds[nfds++] = (struct pollfd){ .fd = g_cava_fd, .events = POLLIN };
        }
        if (g_nt_pipe[0] >= 0) {
            idx_nt = nfds;
            fds[nfds++] = (struct pollfd){ .fd = g_nt_pipe[0], .events = POLLIN };
        }
        if (nfds < 14) {
            int wf_slot[2];
            int nw = wf_fill_pollfds(&fds[nfds], 14 - nfds, wf_slot);
            for (int i = 0; i < 2; i++) {
                if (wf_slot[i] >= 0) idx_wf[i] = nfds + wf_slot[i];
            }
            nfds += nw;
        }
        if (g_alsa_mx && nfds < 16) {
            idx_alsa = nfds;
            n_alsa = alsa_fill_pollfds(&fds[nfds], 16 - nfds);
            nfds += n_alsa;
        }

        int idle_ms = (g_bat_hover || g_net_hover || g_sound_hover || g_media_hover)
                    ? (g_cfg.fast_poll_ms < 500 ? 500 : g_cfg.fast_poll_ms)
                    : 2000;
        int poll_ms = g_frame_cb ? 50
                    : (bar_needs_continuous_redraw() ? 16
                    : (g_ln_open ? (g_kbd_rep_key ? 16 : 250) : idle_ms));
        if (g_layer_need_recreate && poll_ms > 250) poll_ms = 250;
        int np = nt_poll_ms();
        if (np < poll_ms) poll_ms = np;
        int csp = cc_split_poll_ms();
        if (csp < poll_ms) poll_ms = csp;
        int mp = media_card_poll_ms();
        if (mp < poll_ms) poll_ms = mp;
        if (g_ln_open && ln_cursor_tick()) g_dirty = true;
        int pr = poll(fds, (nfds_t)nfds, poll_ms);
        if (pr < 0) {
            wl_display_cancel_read(g_dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            wl_display_cancel_read(g_dpy);
            break;
        }
        if (fds[0].revents & POLLIN) {
            if (wl_display_read_events(g_dpy) < 0) break;
            if (wl_display_dispatch_pending(g_dpy) < 0) break;
        } else {
            wl_display_cancel_read(g_dpy);
        }
        if (fds[0].revents & POLLOUT) {
            if (wl_display_flush(g_dpy) < 0 && errno != EAGAIN) break;
        }
        if (idx_ipc >= 0 && (fds[idx_ipc].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
            ipc_read();
        if (idx_pctl >= 0 && (fds[idx_pctl].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
            pctl_read();
        if (idx_cava >= 0 && (fds[idx_cava].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
            cava_read();
        if (idx_nt >= 0) {
            if (fds[idx_nt].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                pthread_mutex_lock(&g_nt_lock);
                if (g_nt_pipe[0] >= 0) { close(g_nt_pipe[0]); g_nt_pipe[0] = -1; }
                pthread_mutex_unlock(&g_nt_lock);
            } else if (fds[idx_nt].revents & POLLIN) {
                nt_drain_queue();
            }
        }
        for (int i = 0; i < 2; i++) {
            if (idx_wf[i] >= 0 && (fds[idx_wf[i]].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
                wf_job_read(i);
        }
        if (n_alsa > 0) {
            bool alsa_bad = false;
            for (int i = 0; i < n_alsa; i++) {
                if (fds[idx_alsa + i].revents & (POLLERR | POLLHUP | POLLNVAL))
                    alsa_bad = true;
            }
            unsigned short rev = 0;
            if (alsa_bad || snd_mixer_poll_descriptors_revents(g_alsa_mx, &fds[idx_alsa], (unsigned int)n_alsa, &rev) < 0) {
                alsa_close();
                g_alsa_retry_at = anim_now_sec() + 2.0;
            } else if (rev & (POLLERR | POLLHUP)) {
                alsa_close();
                g_alsa_retry_at = anim_now_sec() + 2.0;
            } else if (rev & POLLIN) {
                alsa_handle_events();
            }
        }
    }

    /* Stop all worker threads and subprocesses BEFORE closing g_nt_pipe in nt_stop(). */
    wp_free_all();
    for (int i = 0; i < 40 && (atomic_load(&g_ln_wp_active_threads) > 0 ||
                               atomic_load(&g_wp_active_threads) > 0 ||
                               atomic_load(&g_pal_papirus_busy) > 0); i++) {
        sleep_ms_eintr(5);
    }
    clip_shutdown();
    wf_job_stop(0);
    wf_job_stop(1);
    media_art_free();
    cava_stop();
    pctl_stop();
    ipc_disconnect();
    nt_stop();
    alsa_close();
    ln_free_entries();
    ln_free_wp();
    for (int i = 0; i < g_noutputs; i++) {
        if (g_outputs[i].out) wl_output_destroy(g_outputs[i].out);
    }
    g_noutputs = 0;
    if (g_xkb_state) xkb_state_unref(g_xkb_state);
    if (g_xkb_keymap) xkb_keymap_unref(g_xkb_keymap);
    if (g_xkb_ctx) xkb_context_unref(g_xkb_ctx);
    if (g_kbd) { if (g_seat_ver >= 3) wl_keyboard_release(g_kbd); else wl_keyboard_destroy(g_kbd); }
    if (g_layer) zwlr_layer_surface_v1_destroy(g_layer);
    if (g_frac_obj) wp_fractional_scale_v1_destroy(g_frac_obj);
    if (g_viewport) wp_viewport_destroy(g_viewport);
    if (g_frac_mgr) wp_fractional_scale_manager_v1_destroy(g_frac_mgr);
    if (g_viewporter) wp_viewporter_destroy(g_viewporter);
    panel_cache_free();
    bar_shm_release_all();
    if (g_mcr) cairo_destroy(g_mcr);
    if (g_msurf) cairo_surface_destroy(g_msurf);
    if (g_frame_cb) wl_callback_destroy(g_frame_cb);
    if (g_surface) wl_surface_destroy(g_surface);
    if (g_ptr) { if (g_seat_ver >= 3) wl_pointer_release(g_ptr); else wl_pointer_destroy(g_ptr); }
    if (g_seat) { if (g_seat_ver >= 5) wl_seat_release(g_seat); else wl_seat_destroy(g_seat); }
    if (g_layer_shell) zwlr_layer_shell_v1_destroy(g_layer_shell);
    if (g_shm) wl_shm_destroy(g_shm);
    if (g_comp) wl_compositor_destroy(g_comp);
    if (g_reg) wl_registry_destroy(g_reg);
    wl_display_disconnect(g_dpy);
    return 0;
}

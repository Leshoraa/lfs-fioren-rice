/*
 * fioren-lock — lightweight Wayland session lockscreen (ext-session-lock-v1)
 * Flat OLED editorial aesthetic with cached backdrop/text layers, smooth
 * self-rotating Progressive-style orbital rings, natural animations,
 * top-capsule morphing music controller (Super+N or hover), and bottom-left
 * track indicator.
 */
#define _GNU_SOURCE
#include <cairo.h>
#include <dirent.h>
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
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <jpeglib.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "ext-session-lock-v1-client-protocol.h"
#include "wlr-output-power-management-unstable-v1-client-protocol.h"
#include "../fioren-bar/fioren_http.h"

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

#define FB_SCALE         1.2
#define BAR_MARGIN_TOP   4.0                /* lround(3.0 * 1.2) — matches fioren-bar layer margin */
#define BAR_MARGIN_LR    10.0               /* lround(8.0 * 1.2) — matches fioren-bar layer margin */
#define BAR_H            30.0               /* lround(25.0 * 1.2) — matches fioren-bar height */
#define BAR_RADIUS       (4.0 * FB_SCALE)   /* matches fioren-bar 4.0 card radius */
#define ART_RADIUS       (2.0 * FB_SCALE)   /* matches fioren-bar 2.0 inner/art radius */
#define BAR_BORDER_W     (1.2 * FB_SCALE)   /* 1.44 px — matches fioren-bar */
#define MEDIA_W_CLOSED   308.0
#define MEDIA_W_OPEN     396.0
#define MEDIA_H_OPEN     104.0
#define STATUS_W         226.0
#define MAX_SHOW_DOTS    10

typedef struct { double r, g, b, a; } Color;

typedef struct {
    Color bg, fg, accent, secondary, err, dim, border;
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
    struct zwlr_output_power_v1 *power;
    struct wl_surface *surface;
    struct ext_session_lock_surface_v1 *lock_surface;
    struct wl_callback *frame_cb;
    double frame_cb_ts;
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
static uint32_t g_comp_ver = 1;
static struct wl_shm *g_shm = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_keyboard *g_kb = NULL;
static struct wl_pointer *g_ptr = NULL;
static struct ext_session_lock_manager_v1 *g_lock_mgr = NULL;
static struct ext_session_lock_v1 *g_lock = NULL;
static struct zwlr_output_power_manager_v1 *g_power_mgr = NULL;
static struct wl_list g_outputs;

static struct xkb_context *g_xkb_ctx = NULL;
static struct xkb_keymap *g_xkb_km = NULL;
static struct xkb_state *g_xkb_st = NULL;

/* Theme & system info */
static Theme g_theme;
static char g_user[64] = "user";
static char g_host[32] = "LFS";
static char g_wp_path[512] = "";
static char g_media[256] = "";
static char g_media_artist[96] = "";
static char g_media_title[128] = "";
static char g_media_art_url[512] = "";
static char g_media_art_loaded_url[512] = "";
static char g_media_art_fetch_url[512] = "";
static char g_media_art_failed_url[512] = "";
static time_t g_media_art_mtime = 0;
static cairo_surface_t *g_media_art_surf = NULL;
static pid_t g_media_art_pid = -1;
static double g_media_art_start_ts = 0.0;
static char g_media_art_tmp[256] = "";
static bool g_media_active = false;
static bool g_media_playing = false;

static int g_bat_pct = -1;
static bool g_ac_online = false;
static int g_temp_c = -1;
static bool g_wifi_on = false;
static bool g_eth_on = false;
static int g_wifi_pct = 0;
static char g_wifi_iface[32] = "";
static char g_wifi_ssid[64] = "";
static double g_status_w = STATUS_W;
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
static OutputLock *g_ptr_ol = NULL;
static int g_last_w = 1920, g_last_h = 1200;

/* Password & lock state (fail-closed: only explicit authentication unlocks) */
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
static bool g_authenticated = false;
static bool g_unlocking = false;
static int g_exit_code = 1;
static double g_last_key_ts = -100.0;
static double g_last_input_ts = 0.0;
static bool g_dpms_off = false;
static volatile sig_atomic_t g_dpms_req_off = 0;
#define DPMS_IDLE_SEC 20.0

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
static int g_sig_pipe[2] = { -1, -1 };
static time_t g_last_wall_ts = 0;
static double g_caret_t0 = 0.0;
static double g_last_orbit_draw = -100.0;
static int g_last_min = -1;
static bool g_dirty = true;
static bool g_buf_starved = false;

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

static FILE *open_owned_readonly(const char *path) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
        close(fd);
        return NULL;
    }
    FILE *f = fdopen(fd, "r");
    if (!f) close(fd);
    return f;
}

static void load_theme(void) {
    g_theme.bg         = hex_col("#0b0b0c", 1.0);
    g_theme.fg         = hex_col("#dbdcde", 1.0);
    g_theme.accent     = hex_col("#959798", 1.0);
    g_theme.secondary  = hex_col("#8c8d8f", 1.0);
    g_theme.err        = hex_col("#9c8686", 1.0);
    g_theme.dim        = hex_col("#4e4f52", 1.0);
    /* Always initialize border before file lookup so missing theme files keep visible borders. */
    g_theme.border     = (Color){ g_theme.err.r * 0.32, g_theme.err.g * 0.32, g_theme.err.b * 0.32, 1.0 };
    g_theme.font_main  = "JetBrainsMono Nerd Font";
    g_theme.font_serif = "Georgia, Noto Serif, serif";

    FILE *f = NULL;
    const char *env_c = getenv("UNDERTERM_COLORS");
    if (env_c && env_c[0])
        f = open_owned_readonly(env_c);
    if (!f) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && rt[0]) {
            char rp[256];
            snprintf(rp, sizeof(rp), "%s/fioren-theme/colors", rt);
            f = open_owned_readonly(rp);
        }
    }
    if (!f)
        f = open_owned_readonly("/tmp/fioren-theme/colors");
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
    /* Exact fioren-bar border formula: mix_black(color1, 0.68, 1.0) = color1 * (1 - 0.68) */
    g_theme.border = (Color){ g_theme.err.r * 0.32, g_theme.err.g * 0.32, g_theme.err.b * 0.32, 1.0 };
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
static void mark_all_static_dirty(void);

static int lock_hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void lock_url_decode(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        if (in[i] == '%' && lock_hex_val(in[i + 1]) >= 0 && lock_hex_val(in[i + 2]) >= 0) {
            out[o++] = (char)((lock_hex_val(in[i + 1]) << 4) | lock_hex_val(in[i + 2]));
            i += 2;
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = 0;
}

static const char *lock_art_tmp_path(void) {
    if (!g_media_art_tmp[0]) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && rt[0] == '/')
            snprintf(g_media_art_tmp, sizeof(g_media_art_tmp), "%s/fioren-lock-art-%ld.img", rt, (long)getpid());
        else
            snprintf(g_media_art_tmp, sizeof(g_media_art_tmp), "/tmp/fioren-lock-art-%u-%ld.img",
                     (unsigned)getuid(), (long)getpid());
    }
    return g_media_art_tmp;
}

/* Bounded non-shell command capture so hung players/iw never freeze password entry. */
static bool run_cmd_capture_timeout(char *const argv[], char *out, size_t cap, int timeout_ms) {
    if (out && cap > 0) out[0] = 0;
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]); close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        /* Redirect pipe to stdout first (moving above stdio if needed) before opening /dev/null. */
        int wfd = pfd[1];
        if (wfd <= STDERR_FILENO) {
            wfd = fcntl(wfd, F_DUPFD_CLOEXEC, 3);
            if (wfd < 0) _exit(127);
        }
        dup2(wfd, STDOUT_FILENO);
        if (wfd > STDERR_FILENO) close(wfd);
        if (pfd[0] > STDERR_FILENO) close(pfd[0]);
        if (pfd[1] > STDERR_FILENO && pfd[1] != wfd) close(pfd[1]);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
            if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        int fl = fcntl(STDOUT_FILENO, F_GETFL, 0);
        if (fl >= 0) fcntl(STDOUT_FILENO, F_SETFL, fl & ~O_NONBLOCK);
        signal(SIGPIPE, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);

    size_t used = 0;
    double deadline = now_sec() + (double)timeout_ms / 1000.0;
    bool timed_out = false;
    for (;;) {
        int rem = (int)((deadline - now_sec()) * 1000.0);
        if (rem <= 0) {
            timed_out = true;
            break;
        }
        struct pollfd p = { .fd = pfd[0], .events = POLLIN };
        int pr = poll(&p, 1, rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            timed_out = true;
            break;
        }
        char buf[512];
        ssize_t r = read(pfd[0], buf, sizeof(buf));
        if (r > 0) {
            if (out && cap > 1 && used + 1 < cap) {
                size_t cp = (size_t)r;
                if (used + cp >= cap) cp = cap - 1 - used;
                memcpy(out + used, buf, cp);
                used += cp;
                out[used] = 0;
            }
        } else if (r == 0) {
            break;
        } else if (errno != EAGAIN && errno != EINTR) {
            break;
        }
    }
    close(pfd[0]);
    if (timed_out) kill(pid, SIGKILL);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) ;
    return !timed_out && WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

static void lock_art_free(void) {
    if (g_media_art_surf) {
        cairo_surface_destroy(g_media_art_surf);
        g_media_art_surf = NULL;
    }
    g_media_art_loaded_url[0] = 0;
    g_media_art_mtime = 0;
    if (g_media_art_pid > 0) {
        int st = 0;
        if (waitpid(g_media_art_pid, &st, WNOHANG) == 0) {
            kill(g_media_art_pid, SIGTERM);
            for (int i = 0; i < 10; i++) {
                if (waitpid(g_media_art_pid, &st, WNOHANG) != 0) break;
                usleep(5000);
            }
            if (waitpid(g_media_art_pid, &st, WNOHANG) == 0) {
                kill(g_media_art_pid, SIGKILL);
                while (waitpid(g_media_art_pid, &st, 0) < 0 && errno == EINTR) ;
            }
        }
        g_media_art_pid = -1;
    }
    if (g_media_art_tmp[0]) unlink(g_media_art_tmp);
    g_media_art_fetch_url[0] = 0;
}

static cairo_surface_t *lock_decode_square_art(const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 4 * 1024 * 1024)
        return NULL;
    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info(path, &iw, &ih, &comp) ||
        iw <= 0 || ih <= 0 || iw > 8192 || ih > 8192 ||
        (uint64_t)iw * (uint64_t)ih > 33554432ULL) {
        return NULL;
    }
    unsigned char *src = stbi_load(path, &iw, &ih, &comp, 4);
    if (!src || iw <= 0 || ih <= 0 || iw > 8192 || ih > 8192) {
        if (src) stbi_image_free(src);
        return NULL;
    }
    const int dst_sz = 128;
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dst_sz, dst_sz);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        stbi_image_free(src);
        return NULL;
    }
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    if (!dst) {
        cairo_surface_destroy(surf);
        stbi_image_free(src);
        return NULL;
    }

    /* Center-crop cover scale so 16:9 thumbnails fill the square frame cleanly. */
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

static void lock_art_ensure(void) {
    const char *art_tmp = lock_art_tmp_path();
    if (g_media_art_pid > 0) {
        int st = 0;
        pid_t wr = waitpid(g_media_art_pid, &st, WNOHANG);
        if (wr == 0 && g_media_art_start_ts > 0.0 && now_sec() - g_media_art_start_ts > 15.0) {
            /* Hard wall-clock watchdog so a hung DNS/TLS fetch cannot block future covers forever. */
            kill(g_media_art_pid, SIGKILL);
            wr = waitpid(g_media_art_pid, &st, 0);
        }
        if (wr == g_media_art_pid || wr < 0) {
            g_media_art_pid = -1;
            g_media_art_start_ts = 0.0;
            if (wr > 0 && WIFEXITED(st) && WEXITSTATUS(st) == 0 &&
                !strcmp(g_media_art_fetch_url, g_media_art_url)) {
                cairo_surface_t *ns = lock_decode_square_art(art_tmp);
                if (ns) {
                    if (g_media_art_surf) cairo_surface_destroy(g_media_art_surf);
                    g_media_art_surf = ns;
                    snprintf(g_media_art_loaded_url, sizeof(g_media_art_loaded_url), "%s", g_media_art_fetch_url);
                    mark_all_static_dirty();
                } else {
                    snprintf(g_media_art_failed_url, sizeof(g_media_art_failed_url), "%s", g_media_art_fetch_url);
                }
            } else {
                snprintf(g_media_art_failed_url, sizeof(g_media_art_failed_url), "%s", g_media_art_fetch_url);
            }
            g_media_art_fetch_url[0] = 0;
        }
    }

    if (!g_media_active || !g_media_art_url[0]) {
        if (g_media_art_surf) {
            cairo_surface_destroy(g_media_art_surf);
            g_media_art_surf = NULL;
            g_media_art_loaded_url[0] = 0;
            g_media_art_mtime = 0;
        }
        return;
    }

    if (!strncmp(g_media_art_url, "file://", 7)) {
        char path[512];
        lock_url_decode(g_media_art_url + 7, path, sizeof(path));
        struct stat st;
        if (stat(path, &st) != 0) {
            if (g_media_art_surf) {
                cairo_surface_destroy(g_media_art_surf);
                g_media_art_surf = NULL;
                g_media_art_loaded_url[0] = 0;
            }
            return;
        }
        if (!strcmp(g_media_art_loaded_url, g_media_art_url) && g_media_art_mtime == st.st_mtime)
            return;
        cairo_surface_t *ns = lock_decode_square_art(path);
        if (g_media_art_surf) cairo_surface_destroy(g_media_art_surf);
        g_media_art_surf = ns;
        snprintf(g_media_art_loaded_url, sizeof(g_media_art_loaded_url), "%s", g_media_art_url);
        g_media_art_mtime = st.st_mtime;
        return;
    }

    if (!strncmp(g_media_art_url, "http://", 7) || !strncmp(g_media_art_url, "https://", 8)) {
        if (!strcmp(g_media_art_loaded_url, g_media_art_url)) return;
        if (!strcmp(g_media_art_failed_url, g_media_art_url)) return;
        if (g_media_art_pid > 0) return;
        snprintf(g_media_art_fetch_url, sizeof(g_media_art_fetch_url), "%s", g_media_art_url);
        pid_t pid = fork();
        if (pid == 0) {
            wipe_mem(g_pw, sizeof(g_pw));
            prctl(PR_SET_PDEATHSIG, SIGTERM);
            signal(SIGPIPE, SIG_IGN);
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0);
                dup2(dn, 1);
                dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            fioren_http_close_extra_fds();
            /* Pure-C11 OpenSSL fetch: strict 5s timeout, 4 MiB cap, PID-unique O_NOFOLLOW temp file. */
            bool ok = fioren_http_download_atomic(
                g_media_art_fetch_url, art_tmp, "fioren-lock", 4 * 1024 * 1024, 5000);
            _exit(ok ? 0 : 1);
        }
        if (pid > 0) {
            g_media_art_pid = pid;
            g_media_art_start_ts = now_sec();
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

static void refresh_media(void) {
    g_media_poll_ts = now_sec();
    char prev_line[256], prev_art[512];
    bool prev_play = g_media_playing;
    snprintf(prev_line, sizeof(prev_line), "%s", g_media);
    snprintf(prev_art, sizeof(prev_art), "%s", g_media_art_url);

    g_media[0] = 0;
    g_media_artist[0] = 0;
    g_media_title[0] = 0;
    g_media_art_url[0] = 0;
    g_media_active = false;
    g_media_playing = false;
    char *const pctl_argv[] = {
        "playerctl", "metadata", "--format",
        "{{status}}\t{{artist}}\t{{title}}\t{{mpris:artUrl}}", NULL
    };
    char line[1024];
    if (run_cmd_capture_timeout(pctl_argv, line, sizeof(line), 250)) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        char *t1 = strchr(line, '\t');
        if (t1) {
            *t1++ = 0;
            char *t2 = strchr(t1, '\t');
            char *t3 = NULL;
            if (t2) {
                *t2++ = 0;
                t3 = strchr(t2, '\t');
                if (t3) *t3++ = 0;
            }
            if (!strcmp(line, "Playing") || !strcmp(line, "Paused")) {
                g_media_active = true;
                g_media_playing = !strcmp(line, "Playing");
                if (t1[0]) snprintf(g_media_artist, sizeof(g_media_artist), "%.95s", t1);
                if (t2 && t2[0]) snprintf(g_media_title, sizeof(g_media_title), "%.127s", t2);
                if (t3 && t3[0]) snprintf(g_media_art_url, sizeof(g_media_art_url), "%.511s", t3);
                if (strcmp(prev_art, g_media_art_url) != 0)
                    g_media_art_failed_url[0] = 0;
                if (g_media_artist[0] && g_media_title[0])
                    snprintf(g_media, sizeof(g_media), "%s \u2014 %s", g_media_artist, g_media_title);
                else if (g_media_title[0])
                    snprintf(g_media, sizeof(g_media), "%s", g_media_title);
                else if (g_media_artist[0])
                    snprintf(g_media, sizeof(g_media), "%s", g_media_artist);
            }
        }
    }
    lock_art_ensure();
    if (strcmp(prev_line, g_media) != 0 || strcmp(prev_art, g_media_art_url) != 0 ||
        prev_play != g_media_playing)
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

    int old_bat = g_bat_pct, old_tmp = g_temp_c, old_wpct = g_wifi_pct;
    bool old_ac = g_ac_online, old_wifi = g_wifi_on, old_eth = g_eth_on;
    char old_ssid[64];
    snprintf(old_ssid, sizeof(old_ssid), "%s", g_wifi_ssid);

    g_bat_pct = -1;
    g_ac_online = false;
    {
        DIR *pd = opendir("/sys/class/power_supply");
        if (pd) {
            int best_bat_rank = 0;
            bool mains_found = false;
            bool usb_online = false;
            struct dirent *de;
            while ((de = readdir(pd)) != NULL) {
                if (de->d_name[0] == '.' || strncmp(de->d_name, "hid-", 4) == 0)
                    continue;
                char tp[320], tv[64];
                snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/type", de->d_name);
                if (!read_line_file(tp, tv, sizeof(tv)))
                    continue;
                if (!strcmp(tv, "Battery")) {
                    snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/scope", de->d_name);
                    if (read_line_file(tp, tv, sizeof(tv)) && !strcmp(tv, "Device"))
                        continue;
                    snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/capacity", de->d_name);
                    char cb[32];
                    if (!read_line_file(tp, cb, sizeof(cb)))
                        continue;
                    int rank = (!strcmp(de->d_name, "BATT") || !strcmp(de->d_name, "BAT0")) ? 4 :
                               (!strcmp(de->d_name, "BAT1") || !strcmp(de->d_name, "CMB0")) ? 3 :
                               (!strncmp(de->d_name, "BAT", 3) || !strncmp(de->d_name, "CMB", 3) ||
                                !strcmp(de->d_name, "macsmc-battery")) ? 2 : 1;
                    if (rank > best_bat_rank) {
                        best_bat_rank = rank;
                        g_bat_pct = atoi(cb);
                        if (g_bat_pct < 0) g_bat_pct = 0;
                        if (g_bat_pct > 100) g_bat_pct = 100;
                    }
                } else if (!strcmp(tv, "Mains")) {
                    snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/online", de->d_name);
                    char ob[32];
                    if (read_line_file(tp, ob, sizeof(ob))) {
                        mains_found = true;
                        if (atoi(ob) != 0) g_ac_online = true;
                    }
                } else if (!strncmp(tv, "USB", 3)) {
                    snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.200s/online", de->d_name);
                    char ob[32];
                    if (read_line_file(tp, ob, sizeof(ob)) && atoi(ob) != 0)
                        usb_online = true;
                }
            }
            closedir(pd);
            if (!mains_found && usb_online)
                g_ac_online = true;
        }
    }

    g_temp_c = -1;
    {
        DIR *hd = opendir("/sys/class/hwmon");
        if (hd) {
            int fallback_c = -1;
            struct dirent *de;
            while ((de = readdir(hd)) != NULL) {
                if (de->d_name[0] == '.') continue;
                char np[320], tp[320], name[64], val[32];
                snprintf(np, sizeof(np), "/sys/class/hwmon/%.63s/name", de->d_name);
                snprintf(tp, sizeof(tp), "/sys/class/hwmon/%.63s/temp1_input", de->d_name);
                if (!read_line_file(np, name, sizeof(name)) || !read_line_file(tp, val, sizeof(val)))
                    continue;
                int tc = (int)(strtol(val, NULL, 10) / 1000);
                if (tc <= 0 || tc > 200) continue;
                if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp") ||
                    !strcmp(name, "zenpower") || !strcmp(name, "cpu_thermal")) {
                    g_temp_c = tc;
                    break;
                }
                if (fallback_c < 0 && (!strcmp(name, "thinkpad") || !strcmp(name, "dell_smm") || !strcmp(name, "acpitz")))
                    fallback_c = tc;
            }
            closedir(hd);
            if (g_temp_c < 0 && fallback_c >= 0)
                g_temp_c = fallback_c;
        }
        if (g_temp_c < 0) {
            char val[32];
            if (read_line_file("/sys/class/thermal/thermal_zone0/temp", val, sizeof(val))) {
                int tc = (int)(strtol(val, NULL, 10) / 1000);
                if (tc > 0 && tc < 200) g_temp_c = tc;
            }
        }
    }

    g_wifi_on = false;
    g_eth_on = false;
    g_wifi_pct = 0;
    g_wifi_iface[0] = 0;
    g_wifi_ssid[0] = 0;
    FILE *f = fopen("/proc/net/wireless", "r");
    if (f) {
        char line[256];
        int ln = 0;
        while (fgets(line, sizeof(line), f)) {
            ln++;
            if (ln >= 3 && strchr(line, ':')) {
                char ifn[32] = "";
                double qual = 0.0;
                if (sscanf(line, " %31[^:]: %*d %lf", ifn, &qual) >= 1 && ifn[0]) {
                    g_wifi_on = true;
                    snprintf(g_wifi_iface, sizeof(g_wifi_iface), "%s", ifn);
                    int pct = (int)(qual * 100.0 / 70.0 + 0.5);
                    if (pct < 0) pct = 0;
                    if (pct > 100) pct = 100;
                    g_wifi_pct = pct;
                    break;
                }
            }
        }
        fclose(f);
    }
    if (g_wifi_on && g_wifi_iface[0]) {
        const char *iw_bin = (access("/usr/sbin/iw", X_OK) == 0) ? "/usr/sbin/iw" : "iw";
        char *const iw_argv[] = { (char *)iw_bin, "dev", g_wifi_iface, "link", NULL };
        char iw_out[1024];
        if (run_cmd_capture_timeout(iw_argv, iw_out, sizeof(iw_out), 250)) {
            char *p = strstr(iw_out, "SSID: ");
            if (p) {
                p += 6;
                char *e = p;
                while (*e && *e != '\n' && *e != '\r') e++;
                *e = 0;
                snprintf(g_wifi_ssid, sizeof(g_wifi_ssid), "%.63s", p);
            }
        }
        if (!g_wifi_ssid[0])
            snprintf(g_wifi_ssid, sizeof(g_wifi_ssid), "Connected");
    } else {
        DIR *nd = opendir("/sys/class/net");
        if (nd) {
            struct dirent *de;
            while ((de = readdir(nd)) != NULL) {
                if (!strncmp(de->d_name, "eth", 3) || !strncmp(de->d_name, "en", 2)) {
                    char op[160], st[32];
                    snprintf(op, sizeof(op), "/sys/class/net/%.64s/operstate", de->d_name);
                    if (read_line_file(op, st, sizeof(st)) && !strcmp(st, "up")) {
                        g_eth_on = true;
                        break;
                    }
                }
            }
            closedir(nd);
        }
        snprintf(g_wifi_ssid, sizeof(g_wifi_ssid), "%s", g_eth_on ? "Ethernet" : "Offline");
    }

    if (force || old_bat != g_bat_pct || old_tmp != g_temp_c || old_wpct != g_wifi_pct ||
        old_ac != g_ac_online || old_wifi != g_wifi_on || old_eth != g_eth_on ||
        strcmp(old_ssid, g_wifi_ssid) != 0)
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
}

static void set_media_want(bool want) {
    if (want == g_media_want) return;
    double now = now_sec();
    update_anims(now);
    g_media_want = want;
    g_media_anim_from = g_media_anim;
    g_media_anim_ts = now;
    if (want) refresh_media();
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

/* Fast vsync-driven animation only during active transitions (0% CPU when idle!) */
static bool fast_anim_active(double now) {
    if (g_unlocking) return true;
    if (now - g_start_ts < 0.36) return true;
    if (g_shake_ts > 0.0 && now - g_shake_ts < 0.48) return true;
    if (g_media_anim_ts >= 0.0 && now - g_media_anim_ts < 0.24) return true;
    if (g_err_ts >= 0.0 && now - g_err_ts < 0.36) return true;
    if (g_focus_ts >= 0.0 && now - g_focus_ts < 0.24) return true;
    /* Only run high-rate caret/bullet animation briefly while typing; idle caret ticks at ~2 Hz. */
    if (g_pw_len > 0 && now - g_last_key_ts < 1.2) return true;
    for (int i = 0; i < MAX_SHOW_DOTS; i++)
        if (g_bullet_ts[i] > 0.0 && now - g_bullet_ts[i] < 0.24) return true;
    return false;
}

static bool any_pending_frame_cb(double now, bool expire_stale) {
    bool any = false;
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        if (!ol->frame_cb) continue;
        if (expire_stale && ol->frame_cb_ts > 0.0 && now - ol->frame_cb_ts >= 0.25) {
            wl_callback_destroy(ol->frame_cb);
            ol->frame_cb = NULL;
            ol->frame_cb_ts = 0.0;
            continue;
        }
        any = true;
    }
    return any;
}

static void media_pill_rect(double *ox, double *oy, double *ow, double *oh) {
    *ox = BAR_MARGIN_LR;
    *oy = BAR_MARGIN_TOP;
    *ow = MEDIA_W_CLOSED + (MEDIA_W_OPEN - MEDIA_W_CLOSED) * g_media_anim;
    *oh = BAR_H + (MEDIA_H_OPEN - BAR_H) * g_media_anim;
}

static int media_hit_button(double vx, double vy, double vw) {
    (void)vw;
    double ox, oy, ow, oh;
    media_pill_rect(&ox, &oy, &ow, &oh);
    double body_y = oy + BAR_H + 1.0;
    double body_h = oh - BAR_H - 1.0;
    double mbcy = body_y + body_h * 0.5;
    if (vx < ox || vx > ox + ow || vy < oy + BAR_H || vy > oy + oh) return -1;
    double px_next = ox + ow - 26.0;
    double px_play = ox + ow - 58.0;
    double px_prev = ox + ow - 90.0;
    if (fabs(vy - mbcy) > 22.0) return -1;
    if (fabs(vx - px_prev) <= 15.0) return 0;
    if (fabs(vx - px_play) <= 16.5) return 1;
    if (fabs(vx - px_next) <= 15.0) return 2;
    return -1;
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

static void draw_diamond(cairo_t *cr, double cx, double cy, double r, Color fill) {
    cairo_save(cr);
    cairo_translate(cr, cx, cy);
    cairo_rotate(cr, M_PI * 0.25);
    rounded_rect(cr, -r, -r, r * 2.0, r * 2.0, r * 0.16);
    set_c(cr, fill);
    cairo_fill(cr);
    cairo_restore(cr);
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
    PangoLayout *l = mk_layout(cr, txt, fam, wt, st, sz, ls, NULL, NULL);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double iw = (double)ink.width / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    cairo_move_to(cr, cx - (ix + iw * 0.5), cy - (iy + ih * 0.5));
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
    unsigned char *volatile rgba = NULL;
    unsigned char *volatile row = NULL;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = lock_jpg_err;
    if (setjmp(jerr.jb)) {
        free(rgba);
        free(row);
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
    if (w <= 0 || h <= 0 || w > 16384 || h > 16384) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    rgba = malloc((size_t)w * (size_t)h * 4);
    row = malloc((size_t)w * 3);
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
    row = NULL;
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

#define BG_CACHE_MAGIC 0x464C4332u

static void bg_cache_file(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0] == '/')
        snprintf(out, cap, "%s/fioren-lock-bg-v2.raw", rt);
    else
        snprintf(out, cap, "/tmp/fioren-lock-bg-v2-%u.raw", (unsigned)getuid());
}

static uint32_t theme_bg_u32(void) {
    uint32_t r = (uint32_t)(g_theme.bg.r * 255.0 + 0.5) & 0xFFu;
    uint32_t g = (uint32_t)(g_theme.bg.g * 255.0 + 0.5) & 0xFFu;
    uint32_t b = (uint32_t)(g_theme.bg.b * 255.0 + 0.5) & 0xFFu;
    return (r << 16) | (g << 8) | b;
}

/* Pre-bake sharp cover-cropped wallpaper + natural bottom scrim (cached in tmpfs, ~1.5ms warm lock!). */
static cairo_surface_t *build_bg_surface(const char *wp_path, int W, int H) {
    cairo_surface_t *bg = cairo_image_surface_create(CAIRO_FORMAT_RGB24, W, H);
    cairo_t *cr = cairo_create(bg);
    set_c(cr, g_theme.bg);
    cairo_paint(cr);

    size_t pix_bytes = (size_t)W * (size_t)H * 4;
    struct stat wst;
    bool have_wp = (wp_path && wp_path[0] && stat(wp_path, &wst) == 0);
    uint32_t bg_u32 = theme_bg_u32();
    char cpath[256];
    bg_cache_file(cpath, sizeof(cpath));

    if (have_wp) {
        int fd = open(cpath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (fd >= 0) {
            struct stat cst;
            BgCacheHdr hdr;
            if (fstat(fd, &cst) == 0 && S_ISREG(cst.st_mode) && cst.st_uid == getuid() &&
                read(fd, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr) &&
                hdr.magic == BG_CACHE_MAGIC && hdr.bw == W && hdr.bh == H &&
                hdr.mtime_sec == (int64_t)wst.st_mtim.tv_sec &&
                hdr.fsize == (int64_t)wst.st_size &&
                hdr.bg_rgb == bg_u32 && strncmp(hdr.path, wp_path, sizeof(hdr.path)) == 0) {
                uint8_t *dst = cairo_image_surface_get_data(bg);
                size_t got = 0;
                while (dst && got < pix_bytes) {
                    ssize_t r = read(fd, dst + got, pix_bytes - got);
                    if (r <= 0) break;
                    got += (size_t)r;
                }
                close(fd);
                if (got == pix_bytes) {
                    cairo_surface_mark_dirty(bg);
                    cairo_destroy(cr);
                    return bg;
                }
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
            raw = load_jpeg_fast_rgba(wp_path, W, H, &iw, &ih);
        if (!raw) {
            if (stbi_info(wp_path, &iw, &ih, &ic) &&
                iw > 0 && ih > 0 && iw <= 16384 && ih <= 16384 &&
                (uint64_t)iw * (uint64_t)ih <= 67108864ULL) {
                raw = stbi_load(wp_path, &iw, &ih, &ic, 4);
                from_stbi = (raw != NULL);
            }
        }
        if (raw && iw > 0 && ih > 0) {
            cairo_surface_t *src = cairo_image_surface_create(CAIRO_FORMAT_RGB24, iw, ih);
            uint8_t *sd = (cairo_surface_status(src) == CAIRO_STATUS_SUCCESS)
                          ? cairo_image_surface_get_data(src) : NULL;
            int ss = sd ? cairo_image_surface_get_stride(src) : 0;
            if (sd && ss > 0) {
                for (int y = 0; y < ih; y++) {
                    const unsigned char *sp = raw + (size_t)y * (size_t)iw * 4;
                    uint32_t *dp = (uint32_t *)(sd + (size_t)y * (size_t)ss);
                    for (int x = 0; x < iw; x++)
                        dp[x] = (0xFFu << 24) | ((uint32_t)sp[x * 4] << 16) |
                                ((uint32_t)sp[x * 4 + 1] << 8) | sp[x * 4 + 2];
                }
                cairo_surface_mark_dirty(src);
                double s = fmax((double)W / iw, (double)H / ih);
                cairo_save(cr);
                cairo_translate(cr, (W - iw * s) * 0.5, (H - ih * s) * 0.5);
                cairo_scale(cr, s, s);
                cairo_set_source_surface(cr, src, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint(cr);
                cairo_restore(cr);
            }
            if (from_stbi) stbi_image_free(raw);
            else free(raw);
            cairo_surface_destroy(src);

            /* Natural Horizon bottom scrim — upper 65% of wallpaper stays razor-sharp */
            cairo_pattern_t *g = cairo_pattern_create_linear(0, H * 0.25, 0, H);
            cairo_pattern_add_color_stop_rgba(g, 0.0, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.04);
            cairo_pattern_add_color_stop_rgba(g, 0.55, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.36);
            cairo_pattern_add_color_stop_rgba(g, 1.0, g_theme.bg.r, g_theme.bg.g, g_theme.bg.b, 0.86);
            cairo_set_source(cr, g);
            cairo_paint(cr);
            cairo_pattern_destroy(g);

            cairo_destroy(cr);
            cairo_surface_flush(bg);

            char tmp_p[288];
            snprintf(tmp_p, sizeof(tmp_p), "%s.tmp.%d", cpath, (int)getpid());
            unlink(tmp_p);
            int out = open(tmp_p, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (out >= 0) {
                BgCacheHdr hdr;
                memset(&hdr, 0, sizeof(hdr));
                hdr.magic = BG_CACHE_MAGIC;
                hdr.bw = W; hdr.bh = H;
                hdr.mtime_sec = (int64_t)wst.st_mtim.tv_sec;
                hdr.fsize = (int64_t)wst.st_size;
                hdr.bg_rgb = bg_u32;
                snprintf(hdr.path, sizeof(hdr.path), "%s", wp_path);
                const uint8_t *bd = cairo_image_surface_get_data(bg);
                bool ok = (write(out, &hdr, sizeof(hdr)) == (ssize_t)sizeof(hdr));
                size_t sent = 0;
                while (ok && sent < pix_bytes) {
                    ssize_t wr = write(out, bd + sent, pix_bytes - sent);
                    if (wr <= 0) { ok = false; break; }
                    sent += (size_t)wr;
                }
                close(out);
                if (ok) rename(tmp_p, cpath);
                else unlink(tmp_p);
            }
            return bg;
        }
    }

    cairo_destroy(cr);
    cairo_surface_flush(bg);
    return bg;
}

/* Pre-bake Horizon bottom-left date, Liberation Sans Bold clock, hairline & user label */
static void rebuild_static_surface(OutputLock *ol) {
    int W = ol->w, H = ol->h;
    if (ol->static_surf) cairo_surface_destroy(ol->static_surf);
    ol->static_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, W, H);
    cairo_t *cr = cairo_create(ol->static_surf);

    double sc = lock_scale(W, H);
    double vh = H / sc;
    cairo_scale(cr, sc, sc);

    time_t tt = time(NULL);
    struct tm *tm = localtime(&tt);
    g_last_min = tm ? tm->tm_min : -1;
    char clock_s[16] = "00:00", date_s[64] = "";
    if (tm) {
        strftime(clock_s, sizeof(clock_s), "%H:%M", tm);
        strftime(date_s, sizeof(date_s), "%a  \u00b7  %d %B %Y", tm);
        for (char *p = date_s; *p; p++)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 32);
    }

    double lx = 84.0, by = vh - 84.0;
    int dw = 0, dh = 0, cw = 0, ch = 0;
    PangoLayout *ld = mk_layout(cr, date_s, g_theme.font_main, PANGO_WEIGHT_MEDIUM,
                                PANGO_STYLE_NORMAL, 13.5, 2400, &dw, &dh);
    cairo_move_to(cr, lx + 3.0, by - 108.0 - 148.0 - 14.0 - dh);
    set_c(cr, with_a(g_theme.fg, 0.80));
    pango_cairo_show_layout(cr, ld);
    g_object_unref(ld);

    PangoLayout *lc = mk_layout(cr, clock_s, "Liberation Sans", PANGO_WEIGHT_BOLD,
                                PANGO_STYLE_NORMAL, 148.0, -3200, &cw, &ch);
    cairo_move_to(cr, lx - 3.0, by - 92.0 - ch);
    set_c(cr, with_a(g_theme.fg, 0.96));
    pango_cairo_show_layout(cr, lc);
    g_object_unref(lc);

    /* Hairline rule matching fioren-bar tone */
    set_c(cr, with_a(g_theme.accent, 0.38));
    cairo_rectangle(cr, lx, by - 78.0, 466.0, 1.0);
    cairo_fill(cr);

    /* User editorial label next to password input */
    int uw = 0, uh = 0;
    PangoLayout *lu = mk_layout(cr, g_user, g_theme.font_serif, PANGO_WEIGHT_NORMAL,
                                PANGO_STYLE_ITALIC, 22.0, 200, &uw, &uh);
    cairo_move_to(cr, lx, by - 30.0 - uh * 0.5);
    set_c(cr, with_a(g_theme.fg, 0.92));
    pango_cairo_show_layout(cr, lu);
    g_object_unref(lu);

    char host_s[64];
    snprintf(host_s, sizeof(host_s), "@%s", g_host);
    for (char *p = host_s; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p + 32);
    int hw = 0, hh = 0;
    PangoLayout *lh = mk_layout(cr, host_s, g_theme.font_main, PANGO_WEIGHT_NORMAL,
                                PANGO_STYLE_NORMAL, 12.5, 400, &hw, &hh);
    cairo_move_to(cr, lx + uw + 10.0, by - 28.0 - hh * 0.5);
    set_c(cr, with_a(g_theme.accent, 0.80));
    pango_cairo_show_layout(cr, lh);
    g_object_unref(lh);

    cairo_destroy(cr);
    cairo_surface_flush(ol->static_surf);
    ol->static_dirty = false;
}

static const char *lock_net_icon(void) {
    static const char *wifi_icons[5] = {
        "\U000f092f", "\U000f091f", "\U000f0922", "\U000f0925", "\U000f0928"
    };
    if (g_eth_on) return "\U000f0318";
    if (g_wifi_on) {
        int i = g_wifi_pct / 20;
        if (i < 0) i = 0;
        if (i > 4) i = 4;
        return wifi_icons[i];
    }
    return "\U000f0319";
}

static const char *lock_bat_icon(void) {
    static const char *icons[11] = {
        "\uf244", "\uf244", "\uf243", "\uf243", "\uf242",
        "\uf242", "\uf242", "\uf241", "\uf241", "\uf240", "\uf240"
    };
    if (g_ac_online) return "\uf0e7";
    if (g_bat_pct < 0) return "\uf240";
    int i = g_bat_pct / 10;
    if (i < 0) i = 0;
    if (i > 10) i = 10;
    return icons[i];
}

static void ink_metrics(PangoLayout *l, double *ox, double *oy, double *ow, double *oh) {
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    if (ox) *ox = (double)ink.x / PANGO_SCALE;
    if (oy) *oy = (double)ink.y / PANGO_SCALE;
    if (ow) *ow = (double)ink.width / PANGO_SCALE;
    if (oh) *oh = (double)ink.height / PANGO_SCALE;
}

static void draw_ink_item(cairo_t *cr, PangoLayout *l, double x, double cy,
                          double ix, double iy, double ih, Color c) {
    cairo_move_to(cr, x - ix, cy - (iy + ih * 0.5));
    set_c(cr, c);
    pango_cairo_show_layout(cr, l);
}

/* Pre-bake top-right status pill content (ink-centered icons, SSID, symmetric fioren-bar padding) */
static void rebuild_cap_surface(OutputLock *ol) {
    double sc = lock_scale(ol->w, ol->h);
    const double S = FB_SCALE;
    double cy = BAR_H * 0.5;
    double pad_x = 12.0 * S;
    double sep_h = 10.0 * S, sep_w = 1.0 * S, sep_gap = 10.5 * S;
    double iv_gap = 6.0 * S;
    double max_ssid_w = 132.0;

    cairo_surface_t *ms = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    cairo_t *mcr = cairo_create(ms);

    PangoLayout *lwi = mk_layout(mcr, lock_net_icon(), g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 11.4 * S, 0, NULL, NULL);
    const char *ssid_txt = g_wifi_ssid[0] ? g_wifi_ssid : (g_wifi_on ? "Connected" : "Offline");
    PangoLayout *lws = mk_layout(mcr, ssid_txt, g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 9.8 * S, 0, NULL, NULL);
    pango_layout_set_single_paragraph_mode(lws, TRUE);
    pango_layout_set_width(lws, (int)(max_ssid_w * PANGO_SCALE));
    pango_layout_set_ellipsize(lws, PANGO_ELLIPSIZE_END);

    PangoLayout *lti = mk_layout(mcr, "\uf2c9", g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 10.6 * S, 0, NULL, NULL);
    char tmp_s[16];
    if (g_temp_c >= 0) snprintf(tmp_s, sizeof(tmp_s), "%d\u00b0", g_temp_c);
    else snprintf(tmp_s, sizeof(tmp_s), "--\u00b0");
    PangoLayout *ltv = mk_layout(mcr, tmp_s, g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 9.8 * S, 0, NULL, NULL);

    PangoLayout *lbi = mk_layout(mcr, lock_bat_icon(), g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 11.0 * S, 0, NULL, NULL);
    char bat_s[16];
    if (g_bat_pct >= 0) snprintf(bat_s, sizeof(bat_s), "%d", g_bat_pct);
    else snprintf(bat_s, sizeof(bat_s), "AC");
    PangoLayout *lbv = mk_layout(mcr, bat_s, g_theme.font_main,
                                 PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 9.8 * S, 0, NULL, NULL);

    /* Cap-height vertical reference so descenders (e.g. 'g') don't push text upward */
    PangoLayout *lref = mk_layout(mcr, "H0", g_theme.font_main,
                                  PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 9.8 * S, 0, NULL, NULL);
    double ref_iy = 0, ref_ih = 0;
    ink_metrics(lref, NULL, &ref_iy, NULL, &ref_ih);
    g_object_unref(lref);

    double wi_x, wi_y, wi_w, wi_h; ink_metrics(lwi, &wi_x, &wi_y, &wi_w, &wi_h);
    double ws_x, ws_y, ws_w, ws_h; ink_metrics(lws, &ws_x, &ws_y, &ws_w, &ws_h);
    double ti_x, ti_y, ti_w, ti_h; ink_metrics(lti, &ti_x, &ti_y, &ti_w, &ti_h);
    double tv_x, tv_y, tv_w, tv_h; ink_metrics(ltv, &tv_x, &tv_y, &tv_w, &tv_h);
    double bi_x, bi_y, bi_w, bi_h; ink_metrics(lbi, &bi_x, &bi_y, &bi_w, &bi_h);
    double bv_x, bv_y, bv_w, bv_h; ink_metrics(lbv, &bv_x, &bv_y, &bv_w, &bv_h);
    (void)ws_y; (void)ws_h; (void)tv_y; (void)tv_h; (void)bv_y; (void)bv_h;

    double content_w = wi_w + iv_gap + ws_w
                     + sep_gap + sep_w + sep_gap
                     + ti_w + iv_gap + tv_w
                     + sep_gap + sep_w + sep_gap
                     + bi_w + iv_gap + bv_w;
    g_status_w = (BAR_BORDER_W + pad_x) * 2.0 + content_w;

    int cw = (int)ceil(g_status_w * sc) + 2;
    int ch = (int)ceil(BAR_H * sc) + 2;
    if (ol->cap_surf) cairo_surface_destroy(ol->cap_surf);
    ol->cap_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, cw, ch);
    cairo_t *cr = cairo_create(ol->cap_surf);
    cairo_scale(cr, sc, sc);

    double x = BAR_BORDER_W + pad_x;
    bool net_up = g_wifi_on || g_eth_on;
    draw_ink_item(cr, lwi, x, cy, wi_x, wi_y, wi_h, with_a(g_theme.fg, net_up ? 0.86 : 0.40));
    x += wi_w + iv_gap;
    draw_ink_item(cr, lws, x, cy, ws_x, ref_iy, ref_ih, with_a(g_theme.fg, net_up ? 0.78 : 0.44));
    x += ws_w + sep_gap;

    set_c(cr, with_a(g_theme.fg, 0.24));
    cairo_rectangle(cr, x, cy - sep_h * 0.5, sep_w, sep_h);
    cairo_fill(cr);
    x += sep_w + sep_gap;

    draw_ink_item(cr, lti, x, cy, ti_x, ti_y, ti_h, with_a(g_theme.fg, 0.82));
    x += ti_w + iv_gap;
    draw_ink_item(cr, ltv, x, cy, tv_x, ref_iy, ref_ih, with_a(g_theme.fg, 0.76));
    x += tv_w + sep_gap;

    set_c(cr, with_a(g_theme.fg, 0.24));
    cairo_rectangle(cr, x, cy - sep_h * 0.5, sep_w, sep_h);
    cairo_fill(cr);
    x += sep_w + sep_gap;

    draw_ink_item(cr, lbi, x, cy, bi_x, bi_y, bi_h, with_a(g_theme.fg, 0.86));
    x += bi_w + iv_gap;
    draw_ink_item(cr, lbv, x, cy, bv_x, ref_iy, ref_ih, with_a(g_theme.fg, 0.76));

    g_object_unref(lwi); g_object_unref(lws);
    g_object_unref(lti); g_object_unref(ltv);
    g_object_unref(lbi); g_object_unref(lbv);
    cairo_destroy(mcr);
    cairo_surface_destroy(ms);
    cairo_destroy(cr);
    cairo_surface_flush(ol->cap_surf);
    ol->cap_dirty = false;
}

/* SHM double buffer management */
static void buf_release(void *data, struct wl_buffer *wl_buf) {
    (void)wl_buf;
    ShmBuf *b = data;
    b->busy = false;
    if (g_buf_starved) {
        g_buf_starved = false;
        g_dirty = true;
    }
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
    if (!pool) {
        close(fd);
        munmap(data, size);
        return NULL;
    }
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
    if (ol->frame_cb == cb) {
        ol->frame_cb = NULL;
        ol->frame_cb_ts = 0.0;
    }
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
    if (!b) {
        g_buf_starved = true;
        return;
    }

    ensure_caches(ol);

    double now = now_sec();
    if (g_first_frame_pending) {
        g_first_frame_pending = false;
        g_start_ts = now;
        g_caret_t0 = now;
    }
    update_anims(now);

    double in_e = ease_out_cubic((now - g_start_ts) / 0.34);
    double out_e = g_unlocking ? ease_in_out_cubic((now - g_unlock_ts) / 0.24) : 0.0;
    double ui_a = in_e * (1.0 - out_e);
    bool fading = (ui_a < 0.999);
    double slide_y = (1.0 - in_e) * 10.0 - out_e * 8.0;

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

    /* Sharp pre-baked Horizon backdrop immediately (0 black flash!) */
    cairo_set_operator(cr, CAIRO_OPERATOR_SOURCE);
    cairo_set_source_surface(cr, ol->bg_surf, 0, 0);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);

    /* Cached static bottom-left stack (date, Liberation Sans Bold clock, hairline, user) */
    if (!fading) {
        cairo_set_source_surface(cr, ol->static_surf, 0, 0);
        cairo_paint(cr);
    } else {
        cairo_save(cr);
        cairo_translate(cr, 0.0, slide_y * sc);
        cairo_set_source_surface(cr, ol->static_surf, 0, 0);
        cairo_paint_with_alpha(cr, ui_a);
        cairo_restore(cr);
    }

    cairo_save(cr);
    cairo_scale(cr, sc, sc);

    /* Bottom-left password capsule (matches fioren-bar solid bg, border & radius) */
    {
        double lx = 84.0, by = vh - 84.0;
        double box_w = 322.0, box_h = 44.0;
        double box_x = lx + 144.0 + shake_x;
        double box_y = by - 52.0 + slide_y;
        double ins = BAR_BORDER_W * 0.5;
        double bcy = box_y + box_h * 0.5;

        rounded_rect(cr, box_x + ins, box_y + ins, box_w - BAR_BORDER_W, box_h - BAR_BORDER_W, BAR_RADIUS);
        set_c(cr, with_a(g_theme.bg, ui_a));
        cairo_fill_preserve(cr);
        Color lock_ic = mix_col(mix_col(g_theme.accent, g_theme.fg, g_focus_anim * 0.5), g_theme.err, g_err_anim);
        Color bcol = mix_col(g_theme.border, g_theme.err, g_err_anim);
        bcol.a = ui_a;
        set_c(cr, bcol);
        cairo_set_line_width(cr, BAR_BORDER_W);
        cairo_stroke(cr);

        draw_text_c(cr, "\uf023", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                    13.0, 0, box_x + 22.0, bcy, with_a(lock_ic, 0.90 * ui_a));

        bool show_err_dots = (g_wrong || g_err_anim > 0.05) && g_pw_len == 0 && g_wrong_dots > 0;
        if (g_pw_len == 0 && !show_err_dots) {
            draw_text_l_ellip(cr, "Enter password", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                              12.0, 300, box_x + 44.0, bcy, box_w - 86.0, with_a(g_theme.fg, 0.36 * ui_a));
        } else if (show_err_dots) {
            int show = g_wrong_dots > MAX_SHOW_DOTS ? MAX_SHOW_DOTS : g_wrong_dots;
            double gap = 18.5;
            double sx = box_x + 49.0;
            for (int i = 0; i < show; i++) {
                draw_diamond(cr, sx + i * gap, bcy, 3.5, with_a(g_theme.err, 0.92 * g_err_anim * ui_a));
            }
        } else {
            int n = count_utf8_cp(g_pw, g_pw_len);
            int show = n > MAX_SHOW_DOTS ? MAX_SHOW_DOTS : n;
            double gap = 18.5;
            double sx = box_x + 49.0;
            for (int i = 0; i < show; i++) {
                double p = spring_pop(now - g_bullet_ts[i]);
                draw_diamond(cr, sx + i * gap, bcy, 3.5 * p, with_a(g_theme.fg, 0.94 * ui_a));
            }
            double ca = 0.25 + 0.65 * (0.5 + 0.5 * cos((now - g_caret_t0) * 5.6));
            set_c(cr, with_a(g_theme.accent, ca * ui_a));
            cairo_rectangle(cr, sx + show * gap - 5.0, bcy - 8.0, 1.4, 16.0);
            cairo_fill(cr);
        }

        Color arr_ic = mix_col(g_theme.fg, g_theme.err, g_err_anim);
        draw_text_c(cr, "\uf061", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                    12.5, 0, box_x + box_w - 22.0, bcy,
                    with_a(arr_ic, (g_pw_len > 0 ? 0.90 : 0.42) * ui_a));

        if (g_err_anim > 0.02) {
            draw_text_l_ellip(cr, "Incorrect password", g_theme.font_main,
                              PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 11.2, 400,
                              box_x + 4.0, box_y + box_h + 17.0, box_w,
                              with_a(g_theme.err, 0.94 * g_err_anim * ui_a));
        } else if (g_caps) {
            draw_text_l_ellip(cr, "Caps Lock is on", g_theme.font_main,
                              PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 11.0, 400,
                              box_x + 4.0, box_y + box_h + 17.0, box_w,
                              with_a(g_theme.accent, 0.85 * ui_a));
        }
    }

    /* Top-left media pill (two-pill Horizon layout + exact fioren-bar bg, border, radius & gap!) */
    {
        double mx, my, mw, mh;
        media_pill_rect(&mx, &my, &mw, &mh);
        double ma = g_media_anim;
        double ins = BAR_BORDER_W * 0.5;
        double hcy = my + BAR_H * 0.5;
        double rad = BAR_RADIUS;

        rounded_rect(cr, mx + ins, my + ins, mw - BAR_BORDER_W, mh - BAR_BORDER_W, rad);
        set_c(cr, with_a(g_theme.bg, ui_a));
        cairo_fill_preserve(cr);
        set_c(cr, with_a(g_theme.border, ui_a));
        cairo_set_line_width(cr, BAR_BORDER_W);
        cairo_stroke(cr);

        draw_text_c(cr, "\U000f0387", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                    8.8 * FB_SCALE, 0, mx + BAR_BORDER_W + 12.0 * FB_SCALE + 5.0, hcy,
                    with_a(g_media_active ? g_theme.accent : g_theme.fg,
                           (g_media_active ? 0.92 : 0.52) * ui_a));

        const char *m_txt = g_media[0] ? g_media : "No media playing";
        draw_text_l_ellip(cr, m_txt, g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                          10.2 * FB_SCALE, 0, mx + BAR_BORDER_W + 30.0 * FB_SCALE, hcy,
                          mw - 68.0 * FB_SCALE, with_a(g_theme.fg, (g_media[0] ? 0.82 : 0.48) * ui_a));

        draw_text_c(cr, g_media_playing ? "\uf04c" : "\uf04b", g_theme.font_main,
                    PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 9.6 * FB_SCALE, 0,
                    mx + mw - BAR_BORDER_W - 14.0 * FB_SCALE, hcy,
                    with_a(g_theme.fg, (g_media_active ? 0.72 : 0.34) * ui_a));

        if (ma > 0.02) {
            double body_a = fmax(0.0, (ma - 0.18) / 0.82) * ui_a;
            if (body_a > 0.01) {
                cairo_save(cr);
                rounded_rect(cr, mx + ins, my + ins, mw - BAR_BORDER_W, mh - BAR_BORDER_W, rad);
                cairo_clip(cr);

                set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                cairo_rectangle(cr, mx + 14.0, my + BAR_H, mw - 28.0, 1.0);
                cairo_fill(cr);

                double body_y = my + BAR_H + 1.0;
                double body_h = mh - BAR_H - 1.0;
                double mbcy = body_y + body_h * 0.5;
                double bs = 50.0;
                double ix = mx + 14.0;
                double iy = mbcy - bs * 0.5;

                lock_art_ensure();
                if (g_media_art_surf) {
                    int sw = cairo_image_surface_get_width(g_media_art_surf);
                    int sh = cairo_image_surface_get_height(g_media_art_surf);
                    cairo_save(cr);
                    rounded_rect(cr, ix, iy, bs, bs, ART_RADIUS);
                    cairo_clip(cr);
                    cairo_translate(cr, ix, iy);
                    cairo_scale(cr, bs / (double)sw, bs / (double)sh);
                    cairo_set_source_surface(cr, g_media_art_surf, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                    cairo_paint_with_alpha(cr, body_a);
                    cairo_restore(cr);

                    rounded_rect(cr, ix, iy, bs, bs, ART_RADIUS);
                    set_c(cr, with_a(g_theme.border, body_a));
                    cairo_set_line_width(cr, 0.9);
                    cairo_stroke(cr);
                } else {
                    rounded_rect(cr, ix, iy, bs, bs, ART_RADIUS);
                    set_c(cr, with_a(g_theme.border, body_a));
                    cairo_set_line_width(cr, 0.9);
                    cairo_stroke(cr);
                    draw_text_c(cr, "\U000f0387", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                15.5, 0, ix + bs * 0.5, mbcy,
                                with_a(g_media_active ? g_theme.accent : g_theme.fg,
                                       (g_media_active ? 0.94 : 0.48) * body_a));
                }

                double px_next = mx + mw - 26.0;
                double px_play = mx + mw - 58.0;
                double px_prev = mx + mw - 90.0;

                double tx = ix + bs + 12.0;
                double max_tw = (px_prev - 20.0) - tx;
                if (max_tw > 20.0) {
                    const char *art = (g_media_active && g_media_artist[0]) ? g_media_artist : "No Media";
                    char status_s[192];
                    if (g_media_active && g_media_title[0])
                        snprintf(status_s, sizeof(status_s), "%s  \u00b7  %s", g_media_title,
                                 g_media_playing ? "Playing" : "Paused");
                    else
                        snprintf(status_s, sizeof(status_s), "Idle");

                    draw_text_l_ellip(cr, art, g_theme.font_serif, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC,
                                      14.0, 150, tx, mbcy - 9.0, max_tw,
                                      with_a(g_theme.fg, (g_media_active ? 0.94 : 0.65) * body_a));
                    draw_text_l_ellip(cr, status_s, g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                      10.2, 100, tx, mbcy + 9.5, max_tw,
                                      with_a(g_theme.fg, 0.62 * body_a));
                }

                if (g_media_btn_hover == 0) {
                    cairo_new_path(cr);
                    cairo_arc(cr, px_prev, mbcy, 12.0, 0, 2.0 * M_PI);
                    set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                    cairo_fill(cr);
                }
                draw_text_c(cr, "\uf048", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                            11.5, 0, px_prev, mbcy, with_a(g_theme.fg, (g_media_btn_hover == 0 ? 0.98 : 0.80) * body_a));

                cairo_new_path(cr);
                cairo_arc(cr, px_play, mbcy, g_media_btn_hover == 1 ? 14.0 : 13.0, 0, 2.0 * M_PI);
                set_c(cr, with_a(g_theme.accent, (g_media_btn_hover == 1 ? 1.0 : 0.94) * body_a));
                cairo_fill(cr);
                draw_text_c(cr, g_media_playing ? "\uf04c" : "\uf04b", g_theme.font_main,
                            PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL, 10.5, 0,
                            g_media_playing ? px_play : px_play + 0.8, mbcy, with_a(g_theme.bg, body_a));

                if (g_media_btn_hover == 2) {
                    cairo_new_path(cr);
                    cairo_arc(cr, px_next, mbcy, 12.0, 0, 2.0 * M_PI);
                    set_c(cr, with_a(g_theme.fg, 0.12 * body_a));
                    cairo_fill(cr);
                }
                draw_text_c(cr, "\uf051", g_theme.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                            11.5, 0, px_next, mbcy, with_a(g_theme.fg, (g_media_btn_hover == 2 ? 0.98 : 0.80) * body_a));

                cairo_restore(cr);
            }
        }
    }

    /* Top-right status pill (exact fioren-bar bg, border, radius & gap!) */
    {
        double sx = vw - BAR_MARGIN_LR - g_status_w;
        double sy = BAR_MARGIN_TOP;
        double ins = BAR_BORDER_W * 0.5;

        rounded_rect(cr, sx + ins, sy + ins, g_status_w - BAR_BORDER_W, BAR_H - BAR_BORDER_W, BAR_RADIUS);
        set_c(cr, with_a(g_theme.bg, ui_a));
        cairo_fill(cr);

        cairo_save(cr);
        cairo_translate(cr, sx, sy);
        cairo_scale(cr, 1.0 / sc, 1.0 / sc);
        cairo_set_source_surface(cr, ol->cap_surf, 0, 0);
        cairo_paint_with_alpha(cr, ui_a);
        cairo_restore(cr);

        rounded_rect(cr, sx + ins, sy + ins, g_status_w - BAR_BORDER_W, BAR_H - BAR_BORDER_W, BAR_RADIUS);
        set_c(cr, with_a(g_theme.border, ui_a));
        cairo_set_line_width(cr, BAR_BORDER_W);
        cairo_stroke(cr);
    }

    cairo_restore(cr);
    cairo_surface_flush(cs);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    b->busy = true;
    wl_surface_attach(ol->surface, b->buf, 0, 0);
    if (g_comp_ver >= 4)
        wl_surface_damage_buffer(ol->surface, 0, 0, ol->w, ol->h);
    else
        wl_surface_damage(ol->surface, 0, 0, ol->w, ol->h);
    if (ol->full_damage > 0) ol->full_damage--;

    if (need_cb && !ol->frame_cb) {
        ol->frame_cb = wl_surface_frame(ol->surface);
        ol->frame_cb_ts = now;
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
        if (pfd[0] == STDIN_FILENO) {
            fcntl(STDIN_FILENO, F_SETFD, 0);
        } else {
            dup2(pfd[0], STDIN_FILENO);
            close(pfd[0]);
        }
        char *const args[] = { (char *)AUTH_HELPER_PATH, NULL };
        execv(AUTH_HELPER_PATH, args);
        _exit(127);
    }
    close(pfd[0]);
    /* EINTR-safe full write so SIGUSR1 can never truncate password sent to helper. */
    size_t woff = 0;
    while (woff < g_pw_len) {
        ssize_t nw = write(pfd[1], g_pw + woff, g_pw_len - woff);
        if (nw < 0) { if (errno == EINTR) continue; break; }
        if (nw == 0) break;
        woff += (size_t)nw;
    }
    char nl = '\n';
    while (write(pfd[1], &nl, 1) < 0 && errno == EINTR) {}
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

static void on_sigusr1(int sig) {
    int saved = errno;
    (void)sig;
    g_dpms_req_off = 1;
    if (g_sig_pipe[1] >= 0) {
        char b = 1;
        ssize_t w = write(g_sig_pipe[1], &b, 1);
        (void)w;
    }
    errno = saved;
}

static void power_mode_cb(void *data, struct zwlr_output_power_v1 *p, uint32_t mode) {
    OutputLock *ol = data;
    (void)p;
    if (mode == ZWLR_OUTPUT_POWER_V1_MODE_ON && g_dpms_off) {
        g_dpms_off = false;
        g_last_input_ts = now_sec();
        if (ol && ol->frame_cb) {
            wl_callback_destroy(ol->frame_cb);
            ol->frame_cb = NULL;
            ol->frame_cb_ts = 0.0;
        }
        refresh_sys_info(true);
        mark_all_static_dirty();
        g_dirty = true;
    }
}

static void power_failed_cb(void *data, struct zwlr_output_power_v1 *p) {
    OutputLock *ol = data;
    if (ol && ol->power == p) {
        zwlr_output_power_v1_destroy(p);
        ol->power = NULL;
    }
}

static const struct zwlr_output_power_v1_listener g_power_l = {
    .mode = power_mode_cb,
    .failed = power_failed_cb,
};

static void output_attach_power(OutputLock *ol) {
    if (!ol || !ol->output || !g_power_mgr || ol->power) return;
    ol->power = zwlr_output_power_manager_v1_get_output_power(g_power_mgr, ol->output);
    if (ol->power)
        zwlr_output_power_v1_add_listener(ol->power, &g_power_l, ol);
}

static void set_all_outputs_power(bool on) {
    if (!g_power_mgr) return;
    bool changed = (g_dpms_off == on);
    g_dpms_off = !on;
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        if (!ol->power) output_attach_power(ol);
        if (!on && ol->frame_cb) {
            /* Never leave a stale frame_cb hanging across DPMS-OFF / s2idle resume. */
            wl_callback_destroy(ol->frame_cb);
            ol->frame_cb = NULL;
            ol->frame_cb_ts = 0.0;
        }
        if (ol->power) {
            zwlr_output_power_v1_set_mode(
                ol->power,
                on ? ZWLR_OUTPUT_POWER_V1_MODE_ON : ZWLR_OUTPUT_POWER_V1_MODE_OFF);
        }
        if (on) {
            ol->full_damage = 2;
        }
    }
    if (g_dpy) wl_display_flush(g_dpy);
    if (on && changed) {
        refresh_sys_info(true);
        mark_all_static_dirty();
        g_dirty = true;
    }
}

static bool wake_display_on_input(void) {
    g_last_input_ts = now_sec();
    if (g_dpms_off) {
        set_all_outputs_power(true);
        return true;
    }
    return false;
}

static void kb_key(void *data, struct wl_keyboard *kb, uint32_t serial, uint32_t time_ms,
                   uint32_t key, uint32_t state) {
    (void)data; (void)kb; (void)serial; (void)time_ms;
    if (g_unlocking || state != WL_KEYBOARD_KEY_STATE_PRESSED || !g_xkb_st) return;

    bool woke_dpms = wake_display_on_input();
    uint32_t kc = key + 8;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_st, kc);
    g_caret_t0 = now_sec();
    /* First wake press on modifier/Escape/Space just turns the display back on. */
    if (woke_dpms && (sym == XKB_KEY_Escape || sym == XKB_KEY_Return ||
                      sym == XKB_KEY_KP_Enter || sym == XKB_KEY_space ||
                      sym == XKB_KEY_Shift_L || sym == XKB_KEY_Shift_R ||
                      sym == XKB_KEY_Control_L || sym == XKB_KEY_Control_R ||
                      sym == XKB_KEY_Alt_L || sym == XKB_KEY_Alt_R ||
                      sym == XKB_KEY_Super_L || sym == XKB_KEY_Super_R)) {
        return;
    }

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
            g_authenticated = true;
            g_exit_code = 0;
            g_unlocking = true;
            g_unlock_ts = now_sec();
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
            g_last_key_ts = now_sec();
            g_wrong_dots = 0;
            set_err_state(false);
            sync_focus_state();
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
static void ptr_output_dims(int *ow, int *oh) {
    if (g_ptr_ol && g_ptr_ol->w > 0 && g_ptr_ol->h > 0) {
        *ow = g_ptr_ol->w;
        *oh = g_ptr_ol->h;
    } else {
        *ow = g_last_w;
        *oh = g_last_h;
    }
}

static void update_pointer_hover(void) {
    int ow = 0, oh = 0;
    ptr_output_dims(&ow, &oh);
    if (g_unlocking || !g_ptr_inside || ow <= 0 || oh <= 0) {
        if (g_media_hover || g_media_btn_hover != -1) {
            g_media_hover = false;
            g_media_btn_hover = -1;
            set_media_want(g_media_pinned);
            g_dirty = true;
        }
        return;
    }
    double sc = lock_scale(ow, oh);
    double vw = ow / sc;
    double vx = g_ptr_x / sc;
    double vy = g_ptr_y / sc;

    double ox, oy, owp, ohp;
    media_pill_rect(&ox, &oy, &owp, &ohp);
    bool hover = (vx >= ox - 8.0 && vx <= ox + owp + 8.0 && vy >= 0.0 && vy <= oy + ohp + 8.0);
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
    (void)data; (void)p; (void)serial;
    g_ptr_ol = NULL;
    OutputLock *ol;
    wl_list_for_each(ol, &g_outputs, link) {
        if (ol->surface == s) { g_ptr_ol = ol; break; }
    }
    g_ptr_inside = true;
    g_ptr_x = wl_fixed_to_double(sx);
    g_ptr_y = wl_fixed_to_double(sy);
    update_pointer_hover();
}
static void ptr_leave(void *data, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)data; (void)p; (void)serial; (void)s;
    g_ptr_inside = false;
    g_ptr_ol = NULL;
    update_pointer_hover();
}
static void ptr_motion(void *data, struct wl_pointer *p, uint32_t time_ms,
                       wl_fixed_t sx, wl_fixed_t sy) {
    (void)data; (void)p; (void)time_ms;
    wake_display_on_input();
    g_ptr_inside = true;
    g_ptr_x = wl_fixed_to_double(sx);
    g_ptr_y = wl_fixed_to_double(sy);
    update_pointer_hover();
}
static void ptr_button(void *data, struct wl_pointer *p, uint32_t serial, uint32_t time_ms,
                       uint32_t button, uint32_t state) {
    (void)data; (void)p; (void)serial; (void)time_ms;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED && wake_display_on_input()) return;
    if (g_unlocking || state != WL_POINTER_BUTTON_STATE_PRESSED || button != BTN_LEFT) return;
    if (!(g_media_want || g_media_anim > 0.35)) return;
    int ow = 0, oh = 0;
    ptr_output_dims(&ow, &oh);
    double sc = lock_scale(ow, oh);
    int btn = media_hit_button(g_ptr_x / sc, g_ptr_y / sc, ow / sc);
    if (btn == 0) spawn_playerctl("previous");
    else if (btn == 1) spawn_playerctl("play-pause");
    else if (btn == 2) spawn_playerctl("next");
    else return;
    g_media_recheck_ts = now_sec() + 0.14;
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
    if (ol->power) zwlr_output_power_v1_destroy(ol->power);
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
        g_comp_ver = ver < 4 ? ver : 4;
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, g_comp_ver);
    } else if (!strcmp(iface, wl_shm_interface.name)) {
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, ver < 5 ? ver : 5);
        wl_seat_add_listener(g_seat, &g_seat_l, NULL);
    } else if (!strcmp(iface, ext_session_lock_manager_v1_interface.name)) {
        g_lock_mgr = wl_registry_bind(reg, name, &ext_session_lock_manager_v1_interface, 1);
    } else if (!strcmp(iface, zwlr_output_power_manager_v1_interface.name)) {
        g_power_mgr = wl_registry_bind(reg, name, &zwlr_output_power_manager_v1_interface, 1);
        OutputLock *ol;
        wl_list_for_each(ol, &g_outputs, link)
            output_attach_power(ol);
    } else if (!strcmp(iface, wl_output_interface.name)) {
        OutputLock *ol = calloc(1, sizeof(*ol));
        if (!ol) return;
        ol->name = name;
        ol->output = wl_registry_bind(reg, name, &wl_output_interface, ver < 4 ? ver : 4);
        wl_output_add_listener(ol->output, &g_out_l, ol);
        wl_list_insert(&g_outputs, &ol->link);
        output_attach_power(ol);
        if (g_lock) {
            output_lock_create_surface(ol);
            if (g_dpms_off && g_power_mgr) {
                output_attach_power(ol);
                if (ol->power)
                    zwlr_output_power_v1_set_mode(ol->power, ZWLR_OUTPUT_POWER_V1_MODE_OFF);
            }
        }
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)data; (void)reg;
    OutputLock *ol, *tmp;
    wl_list_for_each_safe(ol, tmp, &g_outputs, link) {
        if (ol->name == name) {
            if (g_ptr_ol == ol) g_ptr_ol = NULL;
            output_lock_destroy(ol);
        }
    }
}
static const struct wl_registry_listener g_reg_l = {
    .global = reg_global,
    .global_remove = reg_remove,
};

int main(void) {
    /* Never die on stray termination signals while holding ext-session-lock-v1
     * (dying before unlock permanently locks the Wayland session). */
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGINT, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    signal(SIGUSR2, SIG_IGN);
    if (pipe2(g_sig_pipe, O_CLOEXEC | O_NONBLOCK) != 0)
        g_sig_pipe[0] = g_sig_pipe[1] = -1;
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_sigusr1;
        sigaction(SIGUSR1, &sa, NULL);
    }
    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    (void)mlock(g_pw, sizeof(g_pw));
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
    if (!g_xkb_ctx) {
        fprintf(stderr, "fioren-lock: xkb_context_new failed\n");
        return 1;
    }
    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) {
        xkb_context_unref(g_xkb_ctx);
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
    g_last_input_ts = g_start_ts;
    g_caret_t0 = g_start_ts;
    g_last_wall_ts = time(NULL);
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
        if (g_dpms_req_off) {
            g_dpms_req_off = 0;
            if (!g_unlocking && !g_dpms_off)
                set_all_outputs_power(false);
        }
        if (g_unlocking && now - g_unlock_ts >= 0.26) {
            g_running = false;
            break;
        }
        if (g_wrong && now - g_wrong_ts >= 2.6)
            set_err_state(false);
        /* Always tick media-art child watchdog/reaper even when drawer is closed or DPMS off. */
        if (g_media_art_pid > 0)
            lock_art_ensure();
        /* Auto-clear stale partial password after 30s idle so DPMS-off is never permanently blocked. */
        if (g_pw_len > 0 && !g_unlocking && (now - g_last_input_ts >= 30.0)) {
            clear_pw();
            sync_focus_state();
            g_dirty = true;
        }
        if (!g_dpms_off) {
            if (g_media_recheck_ts > 0.0 && now >= g_media_recheck_ts) {
                g_media_recheck_ts = -100.0;
                refresh_media();
                g_dirty = true;
            } else if (g_media_want && now - g_media_poll_ts >= 2.0) {
                refresh_media();
                g_dirty = true;
            }
        }
        time_t tt = time(NULL);
        struct tm tm_buf;
        struct tm *tm = localtime_r(&tt, &tm_buf);
        bool wall_jumped = (g_last_wall_ts > 0 && llabs((long long)(tt - g_last_wall_ts)) > 90);
        g_last_wall_ts = tt;
        if (!g_dpms_off && ((tm && tm->tm_min != g_last_min) || wall_jumped)) {
            refresh_sys_info(wall_jumped);
            mark_all_static_dirty();
            g_dirty = true;
        }

        update_anims(now);
        bool any_cb = !g_dpms_off && any_pending_frame_cb(now, true);
        bool fast = !g_dpms_off && fast_anim_active(now);

        if (!g_dpms_off && !g_unlocking && !fast && g_pw_len == 0 && !g_wrong &&
            g_power_mgr && (now - g_last_input_ts >= DPMS_IDLE_SEC)) {
            set_all_outputs_power(false);
        }

        if (!g_dpms_off && g_dirty && (!fast || !any_cb)) {
            g_dirty = false;
            render_all();
            any_cb = any_pending_frame_cb(now_sec(), false);
        }

        /* Clean event/vsync sleep — 0% CPU when idle or DPMS-off. */
        int poll_ms = 5000;
        bool caret_tick = false;
        if (g_dpms_off) {
            poll_ms = (g_media_art_pid > 0) ? 2000 : 60000;
        } else if (fast && any_cb) {
            poll_ms = 250;
        } else if (fast) {
            poll_ms = 16;
        } else if (g_pw_len > 0) {
            poll_ms = 500;
            caret_tick = true;
        } else if (tm) {
            int secs_left = 60 - tm->tm_sec;
            poll_ms = (secs_left > 0 ? secs_left : 1) * 1000 + 20;
            if (poll_ms > 60000) poll_ms = 60000;
        }
        if (g_media_art_pid > 0 && poll_ms > 2000) poll_ms = 2000;
        if (!g_dpms_off && !g_unlocking && !fast && g_pw_len == 0 && !g_wrong && g_power_mgr) {
            int rem = (int)((DPMS_IDLE_SEC - (now - g_last_input_ts)) * 1000.0) + 50;
            if (rem < 50) rem = 50;
            if (rem < poll_ms) poll_ms = rem;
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
        if (!g_dpms_off && g_media_recheck_ts > 0.0) {
            int rem = (int)((g_media_recheck_ts - now) * 1000.0) + 10;
            if (rem < 15) rem = 15;
            if (rem < poll_ms) poll_ms = rem;
        } else if (!g_dpms_off && g_media_want) {
            int rem = (int)((2.0 - (now - g_media_poll_ts)) * 1000.0) + 15;
            if (rem < 100) rem = 100;
            if (rem < poll_ms) poll_ms = rem;
        }

        bool wl_fatal = false;
        while (wl_display_prepare_read(g_dpy) != 0) {
            if (wl_display_dispatch_pending(g_dpy) < 0) {
                wl_fatal = true;
                break;
            }
        }
        if (wl_fatal) break;
        /* If dispatching pending events unlocked, requested DPMS, or dirtied UI that can render now,
         * loop immediately. Never skip poll() when fast && any_cb is blocking render (prevents livelock). */
        {
            double dnow = now_sec();
            update_anims(dnow);
            bool d_any_cb = !g_dpms_off && any_pending_frame_cb(dnow, true);
            bool d_fast = !g_dpms_off && fast_anim_active(dnow);
            if (!g_running || g_dpms_req_off || (!g_dpms_off && g_dirty && (!d_fast || !d_any_cb))) {
                wl_display_cancel_read(g_dpy);
                continue;
            }
        }
        bool need_flush = false;
        if (wl_display_flush(g_dpy) < 0) {
            if (errno == EAGAIN) {
                need_flush = true;
            } else {
                wl_display_cancel_read(g_dpy);
                break;
            }
        }
        struct pollfd pfds[2];
        int npfds = 0;
        pfds[npfds++] = (struct pollfd){ .fd = wfd, .events = (short)(POLLIN | (need_flush ? POLLOUT : 0)) };
        int sig_idx = -1;
        if (g_sig_pipe[0] >= 0) {
            sig_idx = npfds;
            pfds[npfds++] = (struct pollfd){ .fd = g_sig_pipe[0], .events = POLLIN };
        }
        int pr = poll(pfds, (nfds_t)npfds, poll_ms);
        if (pr < 0) {
            wl_display_cancel_read(g_dpy);
            if (errno != EINTR) break;
        } else if (pr > 0) {
            if (sig_idx >= 0 && (pfds[sig_idx].revents & POLLIN)) {
                char drain[32];
                while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {}
            }
            if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
                wl_display_cancel_read(g_dpy);
                break;
            }
            if (pfds[0].revents & POLLIN) {
                if (wl_display_read_events(g_dpy) < 0) break;
                if (wl_display_dispatch_pending(g_dpy) < 0) break;
            } else {
                wl_display_cancel_read(g_dpy);
            }
            if (pfds[0].revents & POLLOUT) {
                if (wl_display_flush(g_dpy) < 0 && errno != EAGAIN) break;
            }
        } else {
            wl_display_cancel_read(g_dpy);
        }
        if (caret_tick && g_pw_len > 0 && !g_dpms_off &&
            (pr == 0 || now_sec() - g_last_orbit_draw >= 0.48)) {
            g_dirty = true;
        }
    }

    if (g_sig_pipe[0] >= 0) { close(g_sig_pipe[0]); g_sig_pipe[0] = -1; }
    if (g_sig_pipe[1] >= 0) { close(g_sig_pipe[1]); g_sig_pipe[1] = -1; }

    clear_pw();
    lock_art_free();
    if (g_dpms_off) {
        set_all_outputs_power(true);
        if (g_dpy) wl_display_roundtrip(g_dpy);
    }
    /* Fail-closed: unlock ONLY when password authentication explicitly succeeded. */
    if (g_authenticated && g_exit_code == 0 && g_lock && g_locked) {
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
    if (g_power_mgr) zwlr_output_power_manager_v1_destroy(g_power_mgr);
    if (g_shm) wl_shm_destroy(g_shm);
    if (g_comp) wl_compositor_destroy(g_comp);
    if (g_reg) wl_registry_destroy(g_reg);
    if (g_dpy) wl_display_disconnect(g_dpy);
    if (g_xkb_st) xkb_state_unref(g_xkb_st);
    if (g_xkb_km) xkb_keymap_unref(g_xkb_km);
    if (g_xkb_ctx) xkb_context_unref(g_xkb_ctx);
    return g_exit_code;
}

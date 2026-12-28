#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <cairo/cairo.h>
#include <jpeglib.h>
#include <pipewire/pipewire.h>
#include <png.h>
#include <spa/param/audio/format-utils.h>
#include <wayland-client.h>
#include <webp/decode.h>
#include <xkbcommon/xkbcommon.h>

#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#include "fractional-scale-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "view_render.h"

#define VIEW_MAX_FILES 2048
#define AUDIO_RING_FRAMES (48000 * 2) /* 2 seconds stereo */
#define VID_RING_SLOTS 3
#define HUD_HIDE_SEC 2.4

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static bool str_ends_ci(const char *s, const char *suf) {
    size_t sl = strlen(s), ul = strlen(suf);
    return sl >= ul && strcasecmp(s + sl - ul, suf) == 0;
}

static bool is_image_ext(const char *n) {
    if (!n) return false;
    return str_ends_ci(n, ".png") || str_ends_ci(n, ".jpg") || str_ends_ci(n, ".jpeg") ||
           str_ends_ci(n, ".webp") || str_ends_ci(n, ".bmp") || str_ends_ci(n, ".gif") ||
           str_ends_ci(n, ".tga");
}

static bool is_video_ext(const char *n) {
    if (!n) return false;
    return str_ends_ci(n, ".mp4") || str_ends_ci(n, ".mkv") || str_ends_ci(n, ".webm") ||
           str_ends_ci(n, ".mov") || str_ends_ci(n, ".avi") || str_ends_ci(n, ".m4v") ||
           str_ends_ci(n, ".ts") || str_ends_ci(n, ".flv");
}

static void fmt_bytes(off_t sz, char *out, size_t cap) {
    static const char *const u[] = { "B", "KiB", "MiB", "GiB" };
    double v = sz > 0 ? (double)sz : 0.0;
    int i = 0;
    while (v >= 1024.0 && i < 3) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, cap, "%lld B", (long long)sz);
    else snprintf(out, cap, "%.2f %s", v, u[i]);
}

static void fmt_bitrate(int64_t bps, char *out, size_t cap) {
    if (bps <= 0) { snprintf(out, cap, "-"); return; }
    if (bps >= 1000000) snprintf(out, cap, "%.1f Mbps", (double)bps / 1e6);
    else snprintf(out, cap, "%lld kbps", (long long)(bps / 1000));
}

static bool find_tool_bin(const char *name, char *out, size_t cap) {
    const char *path = getenv("PATH");
    if (path) {
        char buf[4096];
        snprintf(buf, sizeof(buf), "%s", path);
        char *save = NULL;
        for (char *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
            char cand[1024];
            snprintf(cand, sizeof(cand), "%s/%s", d, name);
            if (access(cand, X_OK) == 0) {
                snprintf(out, cap, "%s", cand);
                return true;
            }
        }
    }
    char pat[128];
    snprintf(pat, sizeof(pat), "/nix/store/*ffmpeg*/bin/%s", name);
    glob_t g = {0};
    bool ok = false;
    if (glob(pat, 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc; i++) {
            if (access(g.gl_pathv[i], X_OK) == 0) {
                snprintf(out, cap, "%s", g.gl_pathv[i]);
                ok = true;
                break;
            }
        }
    }
    globfree(&g);
    return ok;
}

static inline uint8_t cl8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

/* Accurate fixed-point BT.709 / BT.601 YUV420P -> Cairo ARGB32 (BGRX in LE). */
static void yuv420p_to_argb32(const uint8_t *y_p, const uint8_t *u_p, const uint8_t *v_p,
                              int w, int h, uint8_t *dst, int dst_stride,
                              bool bt709, bool limited) {
    int uv_w = w >> 1;
    for (int y = 0; y < h; y++) {
        const uint8_t *py = y_p + (size_t)y * (size_t)w;
        const uint8_t *pu = u_p + (size_t)(y >> 1) * (size_t)uv_w;
        const uint8_t *pv = v_p + (size_t)(y >> 1) * (size_t)uv_w;
        uint8_t *out = dst + (size_t)y * (size_t)dst_stride;
        for (int x = 0; x < w; x++) {
            int Y = py[x];
            int U = pu[x >> 1] - 128;
            int V = pv[x >> 1] - 128;
            int r, g, b;
            if (bt709) {
                if (limited) {
                    int c = Y - 16; if (c < 0) c = 0;
                    r = (1192 * c + 1836 * V) >> 10;
                    g = (1192 * c -  218 * U - 546 * V) >> 10;
                    b = (1192 * c + 2163 * U) >> 10;
                } else {
                    r = Y + ((1613 * V) >> 10);
                    g = Y - (( 191 * U + 479 * V) >> 10);
                    b = Y + ((1900 * U) >> 10);
                }
            } else { /* BT.601 */
                if (limited) {
                    int c = Y - 16; if (c < 0) c = 0;
                    r = (1192 * c + 1634 * V) >> 10;
                    g = (1192 * c -  400 * U - 833 * V) >> 10;
                    b = (1192 * c + 2066 * U) >> 10;
                } else {
                    r = Y + ((1436 * V) >> 10);
                    g = Y - (( 352 * U + 731 * V) >> 10);
                    b = Y + ((1815 * U) >> 10);
                }
            }
            out[x * 4 + 0] = cl8(b);
            out[x * 4 + 1] = cl8(g);
            out[x * 4 + 2] = cl8(r);
            out[x * 4 + 3] = 255;
        }
    }
}

static inline uint32_t premul_argb(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    if (a == 255) return (0xFFu << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | b;
    if (a == 0) return 0;
    uint32_t pr = ((uint32_t)r * a + 127) / 255;
    uint32_t pg = ((uint32_t)g * a + 127) / 255;
    uint32_t pb = ((uint32_t)b * a + 127) / 255;
    return ((uint32_t)a << 24) | (pr << 16) | (pg << 8) | pb;
}

static cairo_surface_t *load_png_full(const char *path, char *color_out, size_t ccap) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); return NULL; }
    png_infop info = png_create_info_struct(png);
    if (!info || setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, info ? &info : NULL, NULL);
        fclose(fp);
        return NULL;
    }
    png_init_io(png, fp);
    png_read_info(png, info);
    png_uint_32 w = png_get_image_width(png, info);
    png_uint_32 h = png_get_image_height(png, info);
    int raw_bd = png_get_bit_depth(png, info);
    int raw_ct = png_get_color_type(png, info);
    if (color_out) {
        const char *cs = (raw_ct == PNG_COLOR_TYPE_GRAY || raw_ct == PNG_COLOR_TYPE_GRAY_ALPHA) ? "Grayscale" : "sRGB";
        bool has_a = (raw_ct & PNG_COLOR_MASK_ALPHA) != 0;
        snprintf(color_out, ccap, "%s%s · %d-bit", cs, has_a ? " + Alpha" : "", raw_bd);
    }
    if (raw_bd == 16) png_set_strip_16(png);
    if (raw_ct == PNG_COLOR_TYPE_PALETTE) png_set_palette_to_rgb(png);
    if (raw_ct == PNG_COLOR_TYPE_GRAY && raw_bd < 8) png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS)) png_set_tRNS_to_alpha(png);
    if (raw_ct == PNG_COLOR_TYPE_RGB || raw_ct == PNG_COLOR_TYPE_GRAY || raw_ct == PNG_COLOR_TYPE_PALETTE)
        png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    if (raw_ct == PNG_COLOR_TYPE_GRAY || raw_ct == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    png_read_update_info(png, info);

    uint8_t *rgba = malloc((size_t)w * (size_t)h * 4);
    png_bytep *rows = malloc((size_t)h * sizeof(png_bytep));
    if (!rgba || !rows) {
        free(rgba); free(rows);
        png_destroy_read_struct(&png, &info, NULL);
        fclose(fp);
        return NULL;
    }
    for (png_uint_32 y = 0; y < h; y++) rows[y] = rgba + (size_t)y * (size_t)w * 4;
    png_read_image(png, rows);
    free(rows);
    png_destroy_read_struct(&png, &info, NULL);
    fclose(fp);

    cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, (int)w, (int)h);
    uint8_t *dst = cairo_image_surface_get_data(sf);
    int stride = cairo_image_surface_get_stride(sf);
    for (png_uint_32 y = 0; y < h; y++) {
        const uint8_t *sr = rgba + (size_t)y * (size_t)w * 4;
        uint32_t *dr = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (png_uint_32 x = 0; x < w; x++)
            dr[x] = premul_argb(sr[x * 4], sr[x * 4 + 1], sr[x * 4 + 2], sr[x * 4 + 3]);
    }
    free(rgba);
    cairo_surface_mark_dirty(sf);
    return sf;
}

struct JpgErr { struct jpeg_error_mgr pub; jmp_buf jb; };
static void jpg_err_exit(j_common_ptr cinfo) {
    struct JpgErr *e = (struct JpgErr *)cinfo->err;
    longjmp(e->jb, 1);
}

static cairo_surface_t *load_jpeg_full(const char *path, char *color_out, size_t ccap) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    struct jpeg_decompress_struct cinfo;
    struct JpgErr jerr;
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpg_err_exit;
    if (setjmp(jerr.jb)) {
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    jpeg_create_decompress(&cinfo);
    jpeg_stdio_src(&cinfo, fp);
    jpeg_read_header(&cinfo, TRUE);
    if (color_out) {
        const char *cs = cinfo.jpeg_color_space == JCS_GRAYSCALE ? "Grayscale"
                       : cinfo.jpeg_color_space == JCS_CMYK ? "CMYK" : "YCbCr (sRGB)";
        snprintf(color_out, ccap, "%s · 8-bit", cs);
    }
    cinfo.out_color_space = JCS_RGB;
    jpeg_start_decompress(&cinfo);
    int w = (int)cinfo.output_width, h = (int)cinfo.output_height;
    cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint8_t *dst = cairo_image_surface_get_data(sf);
    int stride = cairo_image_surface_get_stride(sf);
    uint8_t *row = malloc((size_t)w * 3);
    if (!row) {
        cairo_surface_destroy(sf);
        jpeg_destroy_decompress(&cinfo);
        fclose(fp);
        return NULL;
    }
    while (cinfo.output_scanline < cinfo.output_height) {
        int y = (int)cinfo.output_scanline;
        JSAMPROW rp = row;
        jpeg_read_scanlines(&cinfo, &rp, 1);
        uint32_t *dr = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++)
            dr[x] = (0xFFu << 24) | ((uint32_t)row[x * 3] << 16) | ((uint32_t)row[x * 3 + 1] << 8) | row[x * 3 + 2];
    }
    free(row);
    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    fclose(fp);
    cairo_surface_mark_dirty(sf);
    return sf;
}

static cairo_surface_t *load_webp_full(const char *path, char *color_out, size_t ccap) {
    FILE *fp = fopen(path, "rb");
    if (!fp) return NULL;
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    if (sz <= 0 || sz > 128L * 1024 * 1024) { fclose(fp); return NULL; }
    uint8_t *buf = malloc((size_t)sz);
    if (!buf || fread(buf, 1, (size_t)sz, fp) != (size_t)sz) { free(buf); fclose(fp); return NULL; }
    fclose(fp);
    int w = 0, h = 0;
    uint8_t *rgba = WebPDecodeRGBA(buf, (size_t)sz, &w, &h);
    free(buf);
    if (!rgba || w <= 0 || h <= 0) { WebPFree(rgba); return NULL; }
    if (color_out) snprintf(color_out, ccap, "WebP RGBA · 8-bit");
    cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint8_t *dst = cairo_image_surface_get_data(sf);
    int stride = cairo_image_surface_get_stride(sf);
    for (int y = 0; y < h; y++) {
        const uint8_t *sr = rgba + (size_t)y * (size_t)w * 4;
        uint32_t *dr = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++)
            dr[x] = premul_argb(sr[x * 4], sr[x * 4 + 1], sr[x * 4 + 2], sr[x * 4 + 3]);
    }
    WebPFree(rgba);
    cairo_surface_mark_dirty(sf);
    return sf;
}

static cairo_surface_t *load_image_any(const char *path, char *fmt_out, size_t fcap, char *color_out, size_t ccap) {
    if (str_ends_ci(path, ".png")) {
        snprintf(fmt_out, fcap, "PNG (Lossless)");
        return load_png_full(path, color_out, ccap);
    }
    if (str_ends_ci(path, ".jpg") || str_ends_ci(path, ".jpeg")) {
        snprintf(fmt_out, fcap, "JPEG");
        return load_jpeg_full(path, color_out, ccap);
    }
    if (str_ends_ci(path, ".webp")) {
        snprintf(fmt_out, fcap, "WebP");
        return load_webp_full(path, color_out, ccap);
    }
    int w = 0, h = 0, ch = 0;
    stbi_uc *px = stbi_load(path, &w, &h, &ch, 4);
    if (!px || w <= 0 || h <= 0) { if (px) stbi_image_free(px); return NULL; }
    snprintf(fmt_out, fcap, str_ends_ci(path, ".gif") ? "GIF" : (str_ends_ci(path, ".bmp") ? "BMP" : "Image"));
    snprintf(color_out, ccap, ch == 4 ? "RGBA · 8-bit" : "RGB · 8-bit");
    cairo_surface_t *sf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    uint8_t *dst = cairo_image_surface_get_data(sf);
    int stride = cairo_image_surface_get_stride(sf);
    for (int y = 0; y < h; y++) {
        const uint8_t *sr = px + (size_t)y * (size_t)w * 4;
        uint32_t *dr = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        for (int x = 0; x < w; x++)
            dr[x] = premul_argb(sr[x * 4], sr[x * 4 + 1], sr[x * 4 + 2], sr[x * 4 + 3]);
    }
    stbi_image_free(px);
    cairo_surface_mark_dirty(sf);
    return sf;
}

/* Global viewer & Wayland state */
typedef struct {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h;
} ShmBuf;

static struct wl_display *g_dpy = NULL;
static struct wl_registry *g_reg = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct xdg_wm_base *g_wm = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_pointer *g_ptr = NULL;
static struct wl_keyboard *g_kbd = NULL;
static struct wp_viewporter *g_viewporter = NULL;
static struct wp_viewport *g_viewport = NULL;
static struct wp_fractional_scale_manager_v1 *g_frac_mgr = NULL;
static struct wp_fractional_scale_v1 *g_frac_obj = NULL;
static struct wl_surface *g_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_toplevel = NULL;

static struct xkb_context *g_xkb_ctx = NULL;
static struct xkb_keymap *g_xkb_map = NULL;
static struct xkb_state *g_xkb_state = NULL;

static ShmBuf g_bufs[2];
static int g_cur_buf = 0;
static bool g_configured = false;
static bool g_running = true;
static bool g_dirty = true;
static double g_frac_scale = 0.0;
static int g_surf_w = 1280, g_surf_h = 800;

static VPal g_pal;
static VStamp g_pal_stamp;
static VRenderState g_st;

static char g_ffmpeg_bin[512] = "";
static char g_ffprobe_bin[512] = "";
static char g_cur_path[1024] = "";
static char g_files[VIEW_MAX_FILES][1024];
static int g_nfiles = 0;

static double g_last_input_t = 0.0;
static double g_toast_until = 0.0;
static double g_px = 0.0, g_py = 0.0;
static bool g_btn_down = false;
static bool g_pan_drag = false;
static bool g_seek_drag = false;
static bool g_vol_drag = false;
static double g_drag_x0 = 0.0, g_drag_y0 = 0.0;
static double g_pan_x0 = 0.0, g_pan_y0 = 0.0;
static double g_last_click_t = 0.0;
static int g_wake_fd[2] = { -1, -1 };

static void wake_main(void) {
    if (g_wake_fd[1] >= 0) {
        char b = 1;
        ssize_t n = write(g_wake_fd[1], &b, 1);
        (void)n;
    }
}

static void show_toast(const char *msg, double dur) {
    snprintf(g_st.toast_msg, sizeof(g_st.toast_msg), "%s", msg);
    g_st.toast_on = true;
    g_toast_until = now_sec() + dur;
    g_dirty = true;
}

static void touch_hud(void) {
    g_last_input_t = now_sec();
    if (!g_st.hud_active) { g_st.hud_active = true; g_dirty = true; }
}

/* Video playback engine (dual ffmpeg pipe + BT.709/601 converter + PipeWire) */
static pthread_mutex_t g_v_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_v_cond = PTHREAD_COND_INITIALIZER;
static pthread_t g_v_thread;
static pthread_t g_a_thread;
static bool g_v_started = false;
static bool g_a_started = false;
static atomic_bool g_v_stop = false;
static atomic_bool g_a_stop = false;
static atomic_bool g_v_eof = false;
static atomic_int g_v_gen = 0;

static pid_t g_v_pid = -1;
static pid_t g_a_pid = -1;
static bool g_v_bt709 = true;
static bool g_v_limited = true;
static double g_play_base_pos = 0.0;
static double g_play_base_wall = 0.0;
static bool g_seek_pending = false;
static double g_seek_target = 0.0;
static bool g_step_one = false;

typedef struct {
    uint8_t *bgra;
    int w, h, stride;
    double pts;
    bool valid;
} VidFrame;

static VidFrame g_vring[VID_RING_SLOTS];
static int g_vr_head = 0, g_vr_tail = 0, g_vr_count = 0;

/* PipeWire audio ring buffer */
static float g_aring[AUDIO_RING_FRAMES * 2];
static atomic_size_t g_ar_r = 0;
static atomic_size_t g_ar_w = 0;
static _Atomic float g_vol_gain = 0.85f;
static struct pw_thread_loop *g_pw_loop = NULL;
static struct pw_stream *g_pw_stream = NULL;

static void kill_child(pid_t *ppid) {
    pid_t pid = *ppid;
    if (pid > 0) {
        kill(pid, SIGTERM);
        int st = 0;
        for (int i = 0; i < 20; i++) {
            pid_t r = waitpid(pid, &st, WNOHANG);
            if (r == pid || r < 0) break;
            usleep(5000);
        }
        kill(pid, SIGKILL);
        waitpid(pid, &st, 0);
        *ppid = -1;
    }
}

static bool read_full(int fd, uint8_t *buf, size_t n, atomic_bool *stop, int gen) {
    size_t got = 0;
    while (got < n) {
        if (stop && atomic_load(stop)) return false;
        if (gen >= 0 && atomic_load(&g_v_gen) != gen) return false;
        ssize_t r = read(fd, buf + got, n - got);
        if (r > 0) got += (size_t)r;
        else if (r == 0) return false;
        else if (errno == EINTR) continue;
        else return false;
    }
    return true;
}

static int spawn_pipe_cmd(char *const argv[], pid_t *out_pid) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return -1;
    pid_t pid = fork();
    if (pid < 0) { close(pfd[0]); close(pfd[1]); return -1; }
    if (pid == 0) {
        dup2(pfd[1], STDOUT_FILENO);
        int devnull = open("/dev/null", O_WRONLY);
        if (devnull >= 0) { dup2(devnull, STDERR_FILENO); close(devnull); }
        close(pfd[0]); close(pfd[1]);
        execv(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);
    *out_pid = pid;
    return pfd[0];
}

static void on_pw_process(void *userdata) {
    (void)userdata;
    if (!g_pw_stream) return;
    struct pw_buffer *b = pw_stream_dequeue_buffer(g_pw_stream);
    if (!b) return;
    struct spa_buffer *buf = b->buffer;
    float *dst = buf->datas[0].data;
    if (!dst) { pw_stream_queue_buffer(g_pw_stream, b); return; }
    uint32_t stride = sizeof(float) * 2;
    uint32_t nframes = buf->datas[0].maxsize / stride;
    if (b->requested > 0 && b->requested < nframes) nframes = (uint32_t)b->requested;

    size_t r = atomic_load_explicit(&g_ar_r, memory_order_relaxed);
    size_t w = atomic_load_explicit(&g_ar_w, memory_order_acquire);
    size_t avail = w - r;
    float g = atomic_load_explicit(&g_vol_gain, memory_order_relaxed);
    for (uint32_t i = 0; i < nframes; i++) {
        if (i < avail) {
            size_t idx = ((r + i) % AUDIO_RING_FRAMES) * 2;
            dst[i * 2 + 0] = g_aring[idx + 0] * g;
            dst[i * 2 + 1] = g_aring[idx + 1] * g;
        } else {
            dst[i * 2 + 0] = 0.0f;
            dst[i * 2 + 1] = 0.0f;
        }
    }
    size_t consumed = nframes < avail ? nframes : avail;
    atomic_store_explicit(&g_ar_r, r + consumed, memory_order_release);
    buf->datas[0].chunk->offset = 0;
    buf->datas[0].chunk->stride = (int32_t)stride;
    buf->datas[0].chunk->size = nframes * stride;
    pw_stream_queue_buffer(g_pw_stream, b);
}

static const struct pw_stream_events g_pw_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = on_pw_process,
};

static void pw_audio_init(void) {
    if (g_pw_loop) return;
    pw_init(NULL, NULL);
    g_pw_loop = pw_thread_loop_new("fioren-view-audio", NULL);
    if (!g_pw_loop) return;
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Playback",
        PW_KEY_MEDIA_ROLE, "Movie",
        PW_KEY_APP_NAME, "fioren-view",
        NULL);
    g_pw_stream = pw_stream_new_simple(pw_thread_loop_get_loop(g_pw_loop), "fioren-view", props, &g_pw_events, NULL);
    if (!g_pw_stream) {
        pw_thread_loop_destroy(g_pw_loop);
        g_pw_loop = NULL;
        return;
    }
    uint8_t pbuf[1024];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[1];
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_F32,
        .rate = 48000,
        .channels = 2,
        .position = { SPA_AUDIO_CHANNEL_FL, SPA_AUDIO_CHANNEL_FR });
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);
    pw_stream_connect(g_pw_stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
                      PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                      params, 1);
    pw_thread_loop_start(g_pw_loop);
}

static void pw_audio_destroy(void) {
    if (g_pw_loop) pw_thread_loop_stop(g_pw_loop);
    if (g_pw_stream) { pw_stream_destroy(g_pw_stream); g_pw_stream = NULL; }
    if (g_pw_loop) { pw_thread_loop_destroy(g_pw_loop); g_pw_loop = NULL; }
}

static void clear_vring(void) {
    for (int i = 0; i < VID_RING_SLOTS; i++) g_vring[i].valid = false;
    g_vr_head = g_vr_tail = g_vr_count = 0;
}

static void *audio_thread_main(void *arg) {
    (void)arg;
    int last_gen = -1;
    int fd = -1;
    float tmp[1024 * 2];
    while (!atomic_load(&g_a_stop)) {
        int gen = atomic_load(&g_v_gen);
        bool want = g_st.is_video && g_st.has_audio && g_st.playing && g_ffmpeg_bin[0];
        if (!want || gen != last_gen) {
            if (fd >= 0) { close(fd); fd = -1; }
            kill_child(&g_a_pid);
            atomic_store(&g_ar_r, 0);
            atomic_store(&g_ar_w, 0);
            if (!want) { usleep(15000); continue; }
            last_gen = gen;
            char ss[32], af[32];
            snprintf(ss, sizeof(ss), "%.3f", fmax(0.0, g_play_base_pos));
            snprintf(af, sizeof(af), "atempo=%.2f", g_st.speed);
            if (fabs(g_st.speed - 1.0) < 0.01) {
                char *av[] = { g_ffmpeg_bin, "-v", "error", "-ss", ss, "-i", g_cur_path,
                               "-vn", "-sn", "-dn", "-ac", "2", "-ar", "48000", "-f", "f32le", "pipe:1", NULL };
                fd = spawn_pipe_cmd(av, &g_a_pid);
            } else {
                char *av[] = { g_ffmpeg_bin, "-v", "error", "-ss", ss, "-i", g_cur_path,
                               "-vn", "-sn", "-dn", "-ac", "2", "-ar", "48000", "-af", af, "-f", "f32le", "pipe:1", NULL };
                fd = spawn_pipe_cmd(av, &g_a_pid);
            }
            if (fd < 0) { usleep(40000); continue; }
        }
        size_t r = atomic_load_explicit(&g_ar_r, memory_order_relaxed);
        size_t w = atomic_load_explicit(&g_ar_w, memory_order_relaxed);
        if (w - r > AUDIO_RING_FRAMES - 1024) {
            usleep(8000);
            continue;
        }
        ssize_t n = read(fd, tmp, sizeof(tmp));
        if (n <= 0) {
            close(fd); fd = -1;
            kill_child(&g_a_pid);
            while (!atomic_load(&g_a_stop) && atomic_load(&g_v_gen) == last_gen && g_st.playing)
                usleep(20000);
            continue;
        }
        size_t frames = (size_t)n / (sizeof(float) * 2);
        for (size_t i = 0; i < frames; i++) {
            size_t idx = ((w + i) % AUDIO_RING_FRAMES) * 2;
            g_aring[idx + 0] = tmp[i * 2 + 0];
            g_aring[idx + 1] = tmp[i * 2 + 1];
        }
        atomic_store_explicit(&g_ar_w, w + frames, memory_order_release);
    }
    if (fd >= 0) close(fd);
    kill_child(&g_a_pid);
    return NULL;
}

static void *video_thread_main(void *arg) {
    (void)arg;
    int last_gen = -1;
    int fd = -1;
    int w = 0, h = 0;
    size_t y_sz = 0, uv_sz = 0, frame_sz = 0;
    uint8_t *yuv = NULL;
    double cur_pts = 0.0;
    double frame_dt = 1.0 / 30.0;

    while (!atomic_load(&g_v_stop)) {
        pthread_mutex_lock(&g_v_mtx);
        int gen = atomic_load(&g_v_gen);
        bool restart = (gen != last_gen || g_seek_pending);
        double start_pos = g_seek_pending ? g_seek_target : g_play_base_pos;
        if (g_seek_pending) {
            g_seek_pending = false;
            g_play_base_pos = start_pos;
            g_play_base_wall = now_sec();
            gen = atomic_fetch_add(&g_v_gen, 1) + 1;
            clear_vring();
            restart = true;
        }
        int fw = g_st.src_w & ~1;
        int fh = g_st.src_h & ~1;
        bool playing = g_st.playing;
        bool step = g_step_one;
        if (step) g_step_one = false;
        double fps = g_st.fps > 1.0 ? g_st.fps : 30.0;
        pthread_mutex_unlock(&g_v_mtx);

        if (restart) {
            if (fd >= 0) { close(fd); fd = -1; }
            kill_child(&g_v_pid);
            atomic_store(&g_v_eof, false);
            last_gen = gen;
            if (fw <= 0 || fh <= 0 || !g_ffmpeg_bin[0]) { usleep(20000); continue; }
            if (fw != w || fh != h) {
                w = fw; h = fh;
                y_sz = (size_t)w * (size_t)h;
                uv_sz = y_sz / 4;
                frame_sz = y_sz + uv_sz * 2;
                free(yuv);
                yuv = malloc(frame_sz);
                pthread_mutex_lock(&g_v_mtx);
                for (int i = 0; i < VID_RING_SLOTS; i++) {
                    free(g_vring[i].bgra);
                    g_vring[i].stride = w * 4;
                    g_vring[i].w = w; g_vring[i].h = h;
                    g_vring[i].bgra = malloc((size_t)w * (size_t)h * 4);
                    g_vring[i].valid = false;
                }
                g_vr_head = g_vr_tail = g_vr_count = 0;
                pthread_mutex_unlock(&g_v_mtx);
            }
            char ss[32], sc_arg[32];
            snprintf(ss, sizeof(ss), "%.3f", fmax(0.0, start_pos));
            snprintf(sc_arg, sizeof(sc_arg), "scale=%d:%d", w, h);
            char *av[] = { g_ffmpeg_bin, "-v", "error", "-ss", ss, "-i", g_cur_path,
                           "-an", "-sn", "-dn", "-vf", sc_arg, "-pix_fmt", "yuv420p",
                           "-f", "rawvideo", "pipe:1", NULL };
            fd = spawn_pipe_cmd(av, &g_v_pid);
            cur_pts = start_pos;
            frame_dt = 1.0 / fps;
            if (fd < 0) { usleep(30000); continue; }
            /* Always decode first frame immediately for crisp preview */
            step = true;
        }

        if (fd < 0 || !yuv) { usleep(15000); continue; }
        if (!playing && !step) {
            pthread_mutex_lock(&g_v_mtx);
            if (!g_st.playing && !g_step_one && !g_seek_pending && atomic_load(&g_v_gen) == last_gen && !atomic_load(&g_v_stop)) {
                struct timespec ts;
                clock_gettime(CLOCK_REALTIME, &ts);
                ts.tv_nsec += 30000000;
                if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
                pthread_cond_timedwait(&g_v_cond, &g_v_mtx, &ts);
            }
            pthread_mutex_unlock(&g_v_mtx);
            continue;
        }

        pthread_mutex_lock(&g_v_mtx);
        bool full = (g_vr_count >= VID_RING_SLOTS);
        pthread_mutex_unlock(&g_v_mtx);
        if (full && !step) { usleep(4000); continue; }

        if (!read_full(fd, yuv, frame_sz, &g_v_stop, last_gen)) {
            if (atomic_load(&g_v_gen) == last_gen && !atomic_load(&g_v_stop)) {
                close(fd); fd = -1;
                kill_child(&g_v_pid);
                atomic_store(&g_v_eof, true);
                wake_main();
            }
            continue;
        }

        pthread_mutex_lock(&g_v_mtx);
        if (atomic_load(&g_v_gen) == last_gen) {
            int slot = g_vr_tail;
            if (g_vr_count == VID_RING_SLOTS) {
                g_vr_head = (g_vr_head + 1) % VID_RING_SLOTS;
                g_vr_count--;
            }
            yuv420p_to_argb32(yuv, yuv + y_sz, yuv + y_sz + uv_sz,
                              w, h, g_vring[slot].bgra, g_vring[slot].stride,
                              g_v_bt709, g_v_limited);
            g_vring[slot].pts = cur_pts;
            g_vring[slot].valid = true;
            g_vr_tail = (g_vr_tail + 1) % VID_RING_SLOTS;
            g_vr_count++;
            cur_pts += frame_dt;
            wake_main();
        }
        pthread_mutex_unlock(&g_v_mtx);
    }
    if (fd >= 0) close(fd);
    kill_child(&g_v_pid);
    free(yuv);
    return NULL;
}

static void stop_video_threads(void) {
    if (g_v_started) {
        atomic_store(&g_v_stop, true);
        pthread_mutex_lock(&g_v_mtx);
        pthread_cond_broadcast(&g_v_cond);
        pthread_mutex_unlock(&g_v_mtx);
        pthread_join(g_v_thread, NULL);
        g_v_started = false;
    }
    if (g_a_started) {
        atomic_store(&g_a_stop, true);
        pthread_join(g_a_thread, NULL);
        g_a_started = false;
    }
    pw_audio_destroy();
    for (int i = 0; i < VID_RING_SLOTS; i++) { free(g_vring[i].bgra); g_vring[i].bgra = NULL; g_vring[i].valid = false; }
}

static void vid_seek(double target) {
    if (!g_st.is_video) return;
    if (target < 0.0) target = 0.0;
    if (g_st.dur_sec > 0.0 && target > g_st.dur_sec) target = g_st.dur_sec;
    pthread_mutex_lock(&g_v_mtx);
    g_seek_target = target;
    g_seek_pending = true;
    g_st.pos_sec = target;
    g_play_base_pos = target;
    g_play_base_wall = now_sec();
    atomic_fetch_add(&g_v_gen, 1);
    pthread_cond_broadcast(&g_v_cond);
    pthread_mutex_unlock(&g_v_mtx);
    atomic_store(&g_v_eof, false);
    g_dirty = true;
}

static void vid_toggle_play(void) {
    if (!g_st.is_video) return;
    pthread_mutex_lock(&g_v_mtx);
    if (!g_st.playing && g_st.dur_sec > 0.0 && g_st.pos_sec >= g_st.dur_sec - 0.15) {
        g_seek_target = 0.0;
        g_seek_pending = true;
        g_st.pos_sec = 0.0;
    }
    g_st.playing = !g_st.playing;
    g_play_base_pos = g_st.pos_sec;
    g_play_base_wall = now_sec();
    if (!g_st.playing) atomic_fetch_add(&g_v_gen, 1);
    pthread_cond_broadcast(&g_v_cond);
    pthread_mutex_unlock(&g_v_mtx);
    touch_hud();
    g_dirty = true;
}

static void vid_step_frame(int dir) {
    if (!g_st.is_video) return;
    double dt = g_st.fps > 1.0 ? (1.0 / g_st.fps) : (1.0 / 30.0);
    pthread_mutex_lock(&g_v_mtx);
    g_st.playing = false;
    if (dir > 0) {
        g_step_one = true;
        g_st.pos_sec = fmin(g_st.dur_sec, g_st.pos_sec + dt);
    } else {
        g_seek_target = fmax(0.0, g_st.pos_sec - dt);
        g_seek_pending = true;
        g_st.pos_sec = g_seek_target;
    }
    g_play_base_pos = g_st.pos_sec;
    g_play_base_wall = now_sec();
    pthread_cond_broadcast(&g_v_cond);
    pthread_mutex_unlock(&g_v_mtx);
    touch_hud();
    g_dirty = true;
}

static void vid_set_speed(double spd) {
    if (!g_st.is_video) return;
    pthread_mutex_lock(&g_v_mtx);
    g_st.speed = spd;
    g_play_base_pos = g_st.pos_sec;
    g_play_base_wall = now_sec();
    atomic_fetch_add(&g_v_gen, 1);
    pthread_cond_broadcast(&g_v_cond);
    pthread_mutex_unlock(&g_v_mtx);
    g_dirty = true;
}

static bool probe_video_meta(const char *path) {
    if (!g_ffprobe_bin[0]) return false;
    char *av[] = {
        g_ffprobe_bin, "-v", "error",
        "-show_entries", "format=format_name,duration,size,bit_rate",
        "-show_entries", "stream=codec_type,codec_name,profile,width,height,pix_fmt,color_space,color_range,r_frame_rate,sample_rate,channels,bit_rate",
        "-of", "default=noprint_wrappers=0",
        (char *)path, NULL
    };
    pid_t pid = -1;
    int fd = spawn_pipe_cmd(av, &pid);
    if (fd < 0) return false;
    FILE *fp = fdopen(fd, "r");
    if (!fp) { close(fd); kill_child(&pid); return false; }

    g_st.has_audio = false;
    g_st.fps = 30.0;
    g_st.dur_sec = 0.0;
    g_v_bt709 = true;
    g_v_limited = true;
    snprintf(g_st.v_container, sizeof(g_st.v_container), "Video");
    snprintf(g_st.v_total_br, sizeof(g_st.v_total_br), "-");
    snprintf(g_st.v_codec, sizeof(g_st.v_codec), "-");
    snprintf(g_st.v_pix_fmt, sizeof(g_st.v_pix_fmt), "-");
    snprintf(g_st.v_color, sizeof(g_st.v_color), "BT.709 · TV");
    snprintf(g_st.v_bitrate, sizeof(g_st.v_bitrate), "-");

    char line[512], v_name[32] = "", v_prof[32] = "", a_name[32] = "", a_prof[32] = "";
    char cspace[32] = "bt709", crange[32] = "tv";
    bool in_stream = false, in_format = false, got_vid = false, got_aud = false;
    char s_type[16] = "", s_codec[32] = "", s_prof[32] = "", s_pix[32] = "", s_cs[32] = "", s_cr[32] = "", s_fps[32] = "", s_sr[32] = "";
    int s_w = 0, s_h = 0, s_ch = 0;
    int64_t s_br = 0;

    while (fgets(line, sizeof(line), fp)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!strcmp(line, "[STREAM]")) {
            in_stream = true; in_format = false;
            s_type[0] = s_codec[0] = s_prof[0] = s_pix[0] = s_cs[0] = s_cr[0] = s_fps[0] = s_sr[0] = 0;
            s_w = s_h = s_ch = 0; s_br = 0;
            continue;
        }
        if (!strcmp(line, "[/STREAM]")) {
            if (in_stream && !strcmp(s_type, "video") && !got_vid) {
                got_vid = true;
                g_st.src_w = s_w; g_st.src_h = s_h;
                snprintf(v_name, sizeof(v_name), "%s", s_codec);
                snprintf(v_prof, sizeof(v_prof), "%s", s_prof);
                if (s_pix[0]) snprintf(g_st.v_pix_fmt, sizeof(g_st.v_pix_fmt), "%s", s_pix);
                if (s_cs[0]) snprintf(cspace, sizeof(cspace), "%s", s_cs);
                if (s_cr[0]) snprintf(crange, sizeof(crange), "%s", s_cr);
                int num = 0, den = 1;
                if (s_fps[0] && sscanf(s_fps, "%d/%d", &num, &den) == 2 && den > 0) g_st.fps = (double)num / (double)den;
                fmt_bitrate(s_br, g_st.v_bitrate, sizeof(g_st.v_bitrate));
            } else if (in_stream && !strcmp(s_type, "audio") && !got_aud) {
                got_aud = true; g_st.has_audio = true;
                snprintf(a_name, sizeof(a_name), "%s", s_codec);
                snprintf(a_prof, sizeof(a_prof), "%s", s_prof);
                if (s_sr[0]) snprintf(g_st.a_rate, sizeof(g_st.a_rate), "%s Hz", s_sr);
                snprintf(g_st.a_chan, sizeof(g_st.a_chan), s_ch == 2 ? "Stereo (2 ch)" : (s_ch == 1 ? "Mono (1 ch)" : "%d ch"), s_ch);
                fmt_bitrate(s_br, g_st.a_bitrate, sizeof(g_st.a_bitrate));
            }
            in_stream = false;
            continue;
        }
        if (!strcmp(line, "[FORMAT]")) { in_format = true; in_stream = false; continue; }
        if (!strcmp(line, "[/FORMAT]")) { in_format = false; continue; }
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        const char *k = line, *v = eq + 1;
        if (in_stream) {
            if (!strcmp(k, "codec_type")) snprintf(s_type, sizeof(s_type), "%s", v);
            else if (!strcmp(k, "codec_name")) snprintf(s_codec, sizeof(s_codec), "%s", v);
            else if (!strcmp(k, "profile")) snprintf(s_prof, sizeof(s_prof), "%s", v);
            else if (!strcmp(k, "width")) s_w = atoi(v);
            else if (!strcmp(k, "height")) s_h = atoi(v);
            else if (!strcmp(k, "pix_fmt")) snprintf(s_pix, sizeof(s_pix), "%s", v);
            else if (!strcmp(k, "color_space")) snprintf(s_cs, sizeof(s_cs), "%s", v);
            else if (!strcmp(k, "color_range")) snprintf(s_cr, sizeof(s_cr), "%s", v);
            else if (!strcmp(k, "r_frame_rate")) snprintf(s_fps, sizeof(s_fps), "%s", v);
            else if (!strcmp(k, "sample_rate")) snprintf(s_sr, sizeof(s_sr), "%s", v);
            else if (!strcmp(k, "channels")) s_ch = atoi(v);
            else if (!strcmp(k, "bit_rate")) s_br = atoll(v);
        } else if (in_format) {
            if (!strcmp(k, "format_name")) {
                if (strstr(v, "mp4")) snprintf(g_st.v_container, sizeof(g_st.v_container), "MP4 (isom)");
                else if (strstr(v, "matroska")) snprintf(g_st.v_container, sizeof(g_st.v_container), "MKV / WebM");
                else if (strstr(v, "avi")) snprintf(g_st.v_container, sizeof(g_st.v_container), "AVI");
                else snprintf(g_st.v_container, sizeof(g_st.v_container), "%s", v);
            } else if (!strcmp(k, "duration")) {
                g_st.dur_sec = atof(v);
            } else if (!strcmp(k, "bit_rate")) {
                fmt_bitrate(atoll(v), g_st.v_total_br, sizeof(g_st.v_total_br));
            }
        }
    }
    fclose(fp);
    int st = 0; waitpid(pid, &st, 0);

    for (char *p = v_name; *p; p++) *p = (char)toupper((unsigned char)*p);
    for (char *p = a_name; *p; p++) *p = (char)toupper((unsigned char)*p);
    if (v_name[0]) {
        if (v_prof[0] && strcmp(v_prof, "unknown") != 0)
            snprintf(g_st.v_codec, sizeof(g_st.v_codec), "%s (%s)", v_name, v_prof);
        else snprintf(g_st.v_codec, sizeof(g_st.v_codec), "%s", v_name);
    }
    if (a_name[0]) {
        if (a_prof[0] && strcmp(a_prof, "unknown") != 0)
            snprintf(g_st.a_codec, sizeof(g_st.a_codec), "%s (%s)", a_name, a_prof);
        else snprintf(g_st.a_codec, sizeof(g_st.a_codec), "%s", a_name);
    }
    g_v_bt709 = (strstr(cspace, "601") == NULL && strstr(cspace, "170") == NULL && strstr(cspace, "470") == NULL);
    g_v_limited = (strcmp(crange, "pc") != 0 && strcmp(crange, "jpeg") != 0);
    snprintf(g_st.v_color, sizeof(g_st.v_color), "%s · %s",
             g_v_bt709 ? "BT.709" : "BT.601", g_v_limited ? "TV" : "Full");
    return g_st.src_w > 0 && g_st.src_h > 0;
}

static int cmp_str_ci(const void *a, const void *b) {
    return strcasecmp((const char *)a, (const char *)b);
}

static void scan_siblings(const char *path, bool want_video) {
    g_nfiles = 0;
    g_st.file_idx = 0;
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl) { if (sl == dir) dir[1] = 0; else *sl = 0; }
    else snprintf(dir, sizeof(dir), ".");
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) && g_nfiles < VIEW_MAX_FILES) {
        if (de->d_name[0] == '.') continue;
        bool ok = want_video ? is_video_ext(de->d_name) : is_image_ext(de->d_name);
        if (!ok) continue;
        if (!strcmp(dir, "/")) snprintf(g_files[g_nfiles], sizeof(g_files[0]), "/%s", de->d_name);
        else snprintf(g_files[g_nfiles], sizeof(g_files[0]), "%s/%s", dir, de->d_name);
        g_nfiles++;
    }
    closedir(d);
    if (g_nfiles > 1) qsort(g_files, (size_t)g_nfiles, sizeof(g_files[0]), cmp_str_ci);
    for (int i = 0; i < g_nfiles; i++) {
        if (!strcmp(g_files[i], path)) { g_st.file_idx = i; break; }
    }
    g_st.file_count = g_nfiles > 0 ? g_nfiles : 1;
}

static void update_top_meta(void) {
    if (!g_st.is_video) {
        snprintf(g_st.top_meta, sizeof(g_st.top_meta), "%d × %d  ·  %s  ·  %s  ·  %s%.0f%%  ·  %d / %d",
                 g_st.src_w, g_st.src_h, g_st.img_fmt, g_st.img_size,
                 g_st.fit_mode ? "Fit " : "", g_st.zoom_pct,
                 g_st.file_idx + 1, g_st.file_count > 0 ? g_st.file_count : 1);
    } else {
        snprintf(g_st.top_meta, sizeof(g_st.top_meta), "%d × %d  ·  %.2f fps  ·  %s  ·  %s  ·  %s",
                 g_st.src_w, g_st.src_h, g_st.fps,
                 g_st.v_codec[0] ? g_st.v_codec : "Video",
                 g_st.has_audio ? g_st.a_codec : "No Audio",
                 g_st.img_size);
    }
}

static void open_media(const char *path) {
    stop_video_threads();
    if (g_st.media_surf) { cairo_surface_destroy(g_st.media_surf); g_st.media_surf = NULL; }

    char real[1024];
    if (realpath(path, real)) snprintf(g_cur_path, sizeof(g_cur_path), "%s", real);
    else snprintf(g_cur_path, sizeof(g_cur_path), "%s", path);

    const char *sl = strrchr(g_cur_path, '/');
    snprintf(g_st.filename, sizeof(g_st.filename), "%s", sl ? sl + 1 : g_cur_path);
    if (sl) {
        size_t dl = (size_t)(sl - g_cur_path);
        if (dl > 22) snprintf(g_st.img_folder, sizeof(g_st.img_folder), "...%s", g_cur_path + dl - 20);
        else { snprintf(g_st.img_folder, sizeof(g_st.img_folder), "%.*s", (int)(dl ? dl : 1), g_cur_path); }
        g_st.img_folder[dl > 22 ? 23 : (dl ? dl : 1)] = 0;
    }

    struct stat sb;
    if (stat(g_cur_path, &sb) == 0) {
        fmt_bytes(sb.st_size, g_st.img_size, sizeof(g_st.img_size));
        struct tm *tm = localtime(&sb.st_mtime);
        strftime(g_st.img_mtime, sizeof(g_st.img_mtime), "%Y-%m-%d %H:%M", tm);
    } else {
        snprintf(g_st.img_size, sizeof(g_st.img_size), "-");
        snprintf(g_st.img_mtime, sizeof(g_st.img_mtime), "-");
    }

    g_st.is_video = is_video_ext(g_cur_path);
    g_st.pan_x = g_st.pan_y = 0.0;
    g_st.rotate_deg = 0;
    g_st.flip_h = false;
    g_st.fit_mode = true;
    g_st.pos_sec = 0.0;
    g_st.buf_sec = 0.0;
    scan_siblings(g_cur_path, g_st.is_video);

    if (g_toplevel) xdg_toplevel_set_title(g_toplevel, g_st.filename);

    if (!g_st.is_video) {
        g_st.media_surf = load_image_any(g_cur_path, g_st.img_fmt, sizeof(g_st.img_fmt),
                                         g_st.img_color, sizeof(g_st.img_color));
        if (g_st.media_surf) {
            g_st.src_w = cairo_image_surface_get_width(g_st.media_surf);
            g_st.src_h = cairo_image_surface_get_height(g_st.media_surf);
        } else {
            g_st.src_w = g_st.src_h = 0;
        }
        g_st.playing = false;
        update_top_meta();
    } else {
        bool ok = probe_video_meta(g_cur_path);
        update_top_meta();
        if (ok && g_ffmpeg_bin[0]) {
            g_st.playing = true;
            g_st.buf_sec = g_st.dur_sec;
            g_play_base_pos = 0.0;
            g_play_base_wall = now_sec();
            atomic_store(&g_v_stop, false);
            atomic_store(&g_a_stop, false);
            atomic_store(&g_v_eof, false);
            atomic_fetch_add(&g_v_gen, 1);
            if (g_st.has_audio) {
                atomic_store(&g_vol_gain, g_st.muted ? 0.0f : (float)g_st.volume);
                pw_audio_init();
                if (pthread_create(&g_a_thread, NULL, audio_thread_main, NULL) == 0) g_a_started = true;
            }
            if (pthread_create(&g_v_thread, NULL, video_thread_main, NULL) == 0) g_v_started = true;
        } else {
            show_toast("ffmpeg not available", 3.0);
        }
    }
    touch_hud();
    g_dirty = true;
}

static void nav_sibling(int dir) {
    if (g_nfiles <= 1) return;
    int nxt = (g_st.file_idx + dir + g_nfiles) % g_nfiles;
    open_media(g_files[nxt]);
}

static void spawn_detached(char *const argv[]) {
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); close(dn); }
        execvp(argv[0], argv);
        _exit(127);
    }
}

static void copy_path_clip(void) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0) return;
    pid_t pid = fork();
    if (pid == 0) {
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]); close(pfd[1]);
        char *av[] = { "wl-copy", NULL };
        execvp(av[0], av);
        _exit(127);
    }
    close(pfd[0]);
    ssize_t n = write(pfd[1], g_cur_path, strlen(g_cur_path));
    (void)n;
    close(pfd[1]);
    show_toast("Path copied", 1.8);
}

static void open_in_fm(void) {
    char dir[1024];
    snprintf(dir, sizeof(dir), "%s", g_cur_path);
    char *sl = strrchr(dir, '/');
    if (sl) { if (sl == dir) dir[1] = 0; else *sl = 0; }
    char *av[] = { "fioren-fm", dir, NULL };
    spawn_detached(av);
}

static void toggle_fullscreen(void) {
    if (!g_toplevel) return;
    g_st.fullscreen = !g_st.fullscreen;
    if (g_st.fullscreen) xdg_toplevel_set_fullscreen(g_toplevel, NULL);
    else xdg_toplevel_unset_fullscreen(g_toplevel);
    touch_hud();
    g_dirty = true;
}

static void zoom_step(double factor) {
    if (g_st.is_video || !g_st.media_surf) return;
    double nz = g_st.zoom_pct * factor;
    if (nz < 5.0) nz = 5.0;
    if (nz > 1600.0) nz = 1600.0;
    g_st.fit_mode = false;
    g_st.zoom_pct = nz;
    update_top_meta();
    touch_hud();
    g_dirty = true;
}

static void set_volume(double v) {
    if (v < 0.0) v = 0.0;
    if (v > 1.0) v = 1.0;
    g_st.volume = v;
    if (v > 0.001) g_st.muted = false;
    atomic_store(&g_vol_gain, g_st.muted ? 0.0f : (float)g_st.volume);
    g_dirty = true;
}

static VHitKind hit_at(double x, double y, const VHitBox **out_hb) {
    for (int i = g_st.nhits - 1; i >= 0; i--) {
        const VHitBox *hb = &g_st.hits[i];
        if (x >= hb->x && x <= hb->x + hb->w && y >= hb->y && y <= hb->y + hb->h) {
            if (out_hb) *out_hb = hb;
            return hb->kind;
        }
    }
    return VHIT_NONE;
}

static void do_seek_at_x(double x, const VHitBox *hb) {
    if (!hb || g_st.dur_sec <= 0.0) return;
    double frac = (x - (hb->x + 6.0)) / fmax(1.0, hb->w - 12.0);
    if (frac < 0.0) frac = 0.0;
    if (frac > 1.0) frac = 1.0;
    vid_seek(frac * g_st.dur_sec);
}

static void do_vol_at_x(double x, const VHitBox *hb) {
    if (!hb) return;
    double frac = (x - (hb->x + 6.0)) / fmax(1.0, hb->w - 12.0);
    set_volume(frac);
}

/* Wayland SHM */
static void shm_destroy(ShmBuf *b) {
    if (b->buf) wl_buffer_destroy(b->buf);
    if (b->data && b->size) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool shm_ensure(ShmBuf *b, int w, int h) {
    if (b->buf && b->w == w && b->h == h) return true;
    shm_destroy(b);
    int stride = w * 4;
    size_t sz = (size_t)stride * (size_t)h;
    int fd = memfd_create("fioren-view-shm", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)sz) != 0) { close(fd); return false; }
    void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)sz);
    b->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    b->data = data; b->size = sz; b->w = w; b->h = h;
    return true;
}

static void render_frame(void) {
    if (!g_configured || !g_surf || !g_shm || g_surf_w <= 0 || g_surf_h <= 0) return;
    double sc = g_frac_scale > 0.0 ? g_frac_scale : 1.0;
    int bw = (int)lround(g_surf_w * sc);
    int bh = (int)lround(g_surf_h * sc);
    if (bw < 1) bw = 1;
    if (bh < 1) bh = 1;

    ShmBuf *b = &g_bufs[g_cur_buf];
    g_cur_buf ^= 1;
    if (!shm_ensure(b, bw, bh)) return;

    g_st.win_w = (double)g_surf_w;
    g_st.win_h = (double)g_surf_h;
    if (!g_st.is_video) update_top_meta();

    cairo_surface_t *cs = cairo_image_surface_create_for_data(b->data, CAIRO_FORMAT_ARGB32, bw, bh, bw * 4);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)bw / (double)g_surf_w, (double)bh / (double)g_surf_h);
    v_render(cr, &g_st, &g_pal);
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    if (g_viewport) {
        wl_surface_set_buffer_scale(g_surf, 1);
        wp_viewport_set_destination(g_viewport, g_surf_w, g_surf_h);
    } else {
        wl_surface_set_buffer_scale(g_surf, (int32_t)lround(sc));
    }
    wl_surface_attach(g_surf, b->buf, 0, 0);
    wl_surface_damage_buffer(g_surf, 0, 0, bw, bh);
    wl_surface_commit(g_surf);
    g_dirty = false;
}

/* Pointer callbacks */
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)s; (void)sf;
    g_px = wl_fixed_to_double(x); g_py = wl_fixed_to_double(y);
    touch_hud();
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)p; (void)s; (void)sf;
    g_st.show_hover_ts = false;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t t, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)t;
    g_px = wl_fixed_to_double(x); g_py = wl_fixed_to_double(y);
    touch_hud();

    const VHitBox *hb = NULL;
    VHitKind hk = hit_at(g_px, g_py, &hb);

    if (g_seek_drag && g_st.is_video) {
        for (int i = g_st.nhits - 1; i >= 0; i--) {
            if (g_st.hits[i].kind == VHIT_SEEK_BAR) { do_seek_at_x(g_px, &g_st.hits[i]); break; }
        }
        return;
    }
    if (g_vol_drag && g_st.is_video) {
        for (int i = g_st.nhits - 1; i >= 0; i--) {
            if (g_st.hits[i].kind == VHIT_VOL_BAR) { do_vol_at_x(g_px, &g_st.hits[i]); break; }
        }
        return;
    }
    if (g_pan_drag && !g_st.is_video && !g_st.fit_mode) {
        g_st.pan_x = g_pan_x0 + (g_px - g_drag_x0);
        g_st.pan_y = g_pan_y0 + (g_py - g_drag_y0);
        g_dirty = true;
        return;
    }
    if (g_st.is_video && hk == VHIT_SEEK_BAR && hb && g_st.dur_sec > 0.0) {
        double frac = (g_px - (hb->x + 6.0)) / fmax(1.0, hb->w - 12.0);
        if (frac < 0.0) frac = 0.0;
        if (frac > 1.0) frac = 1.0;
        g_st.show_hover_ts = true;
        g_st.hov_x = g_px;
        g_st.hov_sec = frac * g_st.dur_sec;
        g_dirty = true;
    } else if (g_st.show_hover_ts) {
        g_st.show_hover_ts = false;
        g_dirty = true;
    }
}

static void ptr_button(void *d, struct wl_pointer *p, uint32_t s, uint32_t t, uint32_t btn, uint32_t state) {
    (void)d; (void)p; (void)s; (void)t;
    touch_hud();
    if (btn != BTN_LEFT) return;
    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        g_btn_down = false; g_pan_drag = false; g_seek_drag = false; g_vol_drag = false;
        return;
    }
    g_btn_down = true;
    const VHitBox *hb = NULL;
    VHitKind hk = hit_at(g_px, g_py, &hb);
    switch (hk) {
    case VHIT_CLOSE: g_running = false; break;
    case VHIT_INFO: g_st.info_open = !g_st.info_open; g_dirty = true; break;
    case VHIT_PREV: nav_sibling(-1); break;
    case VHIT_NEXT: nav_sibling(+1); break;
    case VHIT_ZOOM_OUT: zoom_step(1.0 / 1.25); break;
    case VHIT_ZOOM_IN: zoom_step(1.25); break;
    case VHIT_FIT: g_st.fit_mode = true; g_st.pan_x = g_st.pan_y = 0.0; g_dirty = true; break;
    case VHIT_ACTUAL: g_st.fit_mode = false; g_st.zoom_pct = 100.0; g_st.pan_x = g_st.pan_y = 0.0; g_dirty = true; break;
    case VHIT_ROTATE: g_st.rotate_deg = (g_st.rotate_deg + 90) % 360; g_dirty = true; break;
    case VHIT_FLIP: g_st.flip_h = !g_st.flip_h; g_dirty = true; break;
    case VHIT_FULLSCREEN: toggle_fullscreen(); break;
    case VHIT_SEEK_BAR: g_seek_drag = true; do_seek_at_x(g_px, hb); break;
    case VHIT_VOL_BAR: g_vol_drag = true; do_vol_at_x(g_px, hb); break;
    case VHIT_SKIP_BACK: vid_seek(g_st.pos_sec - 5.0); break;
    case VHIT_SKIP_FWD: vid_seek(g_st.pos_sec + 5.0); break;
    case VHIT_PLAY_PAUSE: vid_toggle_play(); break;
    case VHIT_STEP_BACK: vid_step_frame(-1); break;
    case VHIT_STEP_FWD: vid_step_frame(+1); break;
    case VHIT_MUTE:
        g_st.muted = !g_st.muted;
        atomic_store(&g_vol_gain, g_st.muted ? 0.0f : (float)g_st.volume);
        g_dirty = true;
        break;
    case VHIT_SPEED: {
        static const double spds[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0 };
        int cur = 2;
        for (int i = 0; i < 6; i++) if (fabs(g_st.speed - spds[i]) < 0.05) cur = i;
        vid_set_speed(spds[(cur + 1) % 6]);
        break;
    }
    case VHIT_LOOP: g_st.loop = !g_st.loop; g_dirty = true; break;
    case VHIT_COPY_PATH: copy_path_clip(); break;
    case VHIT_SHOW_FM: open_in_fm(); break;
    case VHIT_HUD_BG:
    case VHIT_DRAWER_BG:
        break;
    case VHIT_NONE: {
        double now = now_sec();
        if (now - g_last_click_t < 0.30) {
            toggle_fullscreen();
            g_last_click_t = 0.0;
        } else {
            g_last_click_t = now;
            if (g_st.is_video) vid_toggle_play();
            else if (!g_st.fit_mode) {
                g_pan_drag = true;
                g_drag_x0 = g_px; g_drag_y0 = g_py;
                g_pan_x0 = g_st.pan_x; g_pan_y0 = g_st.pan_y;
            }
        }
        break;
    }
    }
}

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t t, uint32_t axis, wl_fixed_t val) {
    (void)d; (void)p; (void)t;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double dv = wl_fixed_to_double(val);
    if (!g_st.is_video) zoom_step(dv < 0 ? 1.15 : (1.0 / 1.15));
    else set_volume(g_st.volume + (dv < 0 ? 0.05 : -0.05));
    touch_hud();
}
static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_src(void *d, struct wl_pointer *p, uint32_t s) { (void)d; (void)p; (void)s; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_disc(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_v120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_rel(void *d, struct wl_pointer *p, uint32_t a, uint32_t v) { (void)d; (void)p; (void)a; (void)v; }

static const struct wl_pointer_listener g_ptr_listener = {
    .enter = ptr_enter, .leave = ptr_leave, .motion = ptr_motion, .button = ptr_button,
    .axis = ptr_axis, .frame = ptr_frame, .axis_source = ptr_axis_src,
    .axis_stop = ptr_axis_stop, .axis_discrete = ptr_axis_disc,
    .axis_value120 = ptr_axis_v120, .axis_relative_direction = ptr_axis_rel,
};

/* Keyboard callbacks */
static void kbd_keymap(void *d, struct wl_keyboard *k, uint32_t fmt, int32_t fd, uint32_t sz) {
    (void)d; (void)k;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *m = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, fd, 0);
    if (m != MAP_FAILED) {
        if (g_xkb_state) xkb_state_unref(g_xkb_state);
        if (g_xkb_map) xkb_keymap_unref(g_xkb_map);
        g_xkb_map = xkb_keymap_new_from_string(g_xkb_ctx, m, XKB_KEYMAP_FORMAT_TEXT_V1, 0);
        g_xkb_state = g_xkb_map ? xkb_state_new(g_xkb_map) : NULL;
        munmap(m, sz);
    }
    close(fd);
}
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) { (void)d;(void)k;(void)s;(void)sf;(void)keys; }
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) { (void)d;(void)k;(void)s;(void)sf; }
static void kbd_modifiers(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)d; (void)k; (void)s;
    if (g_xkb_state) xkb_state_update_mask(g_xkb_state, dep, lat, lock, 0, 0, grp);
}
static void kbd_repeat(void *d, struct wl_keyboard *k, int32_t r, int32_t dl) { (void)d;(void)k;(void)r;(void)dl; }

static void kbd_key(void *d, struct wl_keyboard *k, uint32_t s, uint32_t t, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)s; (void)t;
    if (!g_xkb_state || state != WL_KEYBOARD_KEY_STATE_PRESSED) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, key + 8);
    touch_hud();
    switch (sym) {
    case XKB_KEY_Escape:
    case XKB_KEY_q:
    case XKB_KEY_Q:
        g_running = false;
        break;
    case XKB_KEY_f:
    case XKB_KEY_F:
        toggle_fullscreen();
        break;
    case XKB_KEY_i:
    case XKB_KEY_I:
        g_st.info_open = !g_st.info_open;
        g_dirty = true;
        break;
    case XKB_KEY_Left:
        if (g_st.is_video) vid_seek(g_st.pos_sec - 5.0);
        else nav_sibling(-1);
        break;
    case XKB_KEY_Right:
        if (g_st.is_video) vid_seek(g_st.pos_sec + 5.0);
        else nav_sibling(+1);
        break;
    case XKB_KEY_space:
        if (g_st.is_video) vid_toggle_play();
        else nav_sibling(+1);
        break;
    case XKB_KEY_plus:
    case XKB_KEY_equal:
    case XKB_KEY_KP_Add:
        zoom_step(1.25);
        break;
    case XKB_KEY_minus:
    case XKB_KEY_KP_Subtract:
        zoom_step(1.0 / 1.25);
        break;
    case XKB_KEY_0:
        if (!g_st.is_video) { g_st.fit_mode = true; g_st.pan_x = g_st.pan_y = 0.0; g_dirty = true; }
        else vid_seek(0.0);
        break;
    case XKB_KEY_1:
        if (!g_st.is_video) { g_st.fit_mode = false; g_st.zoom_pct = 100.0; g_st.pan_x = g_st.pan_y = 0.0; g_dirty = true; }
        else vid_set_speed(1.0);
        break;
    case XKB_KEY_r:
    case XKB_KEY_R:
        if (!g_st.is_video) { g_st.rotate_deg = (g_st.rotate_deg + 90) % 360; g_dirty = true; }
        break;
    case XKB_KEY_h:
    case XKB_KEY_H:
        if (!g_st.is_video) { g_st.flip_h = !g_st.flip_h; g_dirty = true; }
        break;
    case XKB_KEY_comma:
        if (g_st.is_video) vid_step_frame(-1);
        break;
    case XKB_KEY_period:
        if (g_st.is_video) vid_step_frame(+1);
        break;
    case XKB_KEY_bracketleft:
        if (g_st.is_video) {
            static const double spds[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0 };
            int cur = 2; for (int i = 0; i < 6; i++) if (fabs(g_st.speed - spds[i]) < 0.05) cur = i;
            if (cur > 0) vid_set_speed(spds[cur - 1]);
        }
        break;
    case XKB_KEY_bracketright:
        if (g_st.is_video) {
            static const double spds[] = { 0.5, 0.75, 1.0, 1.25, 1.5, 2.0 };
            int cur = 2; for (int i = 0; i < 6; i++) if (fabs(g_st.speed - spds[i]) < 0.05) cur = i;
            if (cur < 5) vid_set_speed(spds[cur + 1]);
        }
        break;
    case XKB_KEY_Up:
        if (g_st.is_video) set_volume(g_st.volume + 0.05);
        break;
    case XKB_KEY_Down:
        if (g_st.is_video) set_volume(g_st.volume - 0.05);
        break;
    case XKB_KEY_m:
    case XKB_KEY_M:
        if (g_st.is_video) { g_st.muted = !g_st.muted; atomic_store(&g_vol_gain, g_st.muted ? 0.0f : (float)g_st.volume); g_dirty = true; }
        break;
    case XKB_KEY_l:
    case XKB_KEY_L:
        if (g_st.is_video) { g_st.loop = !g_st.loop; g_dirty = true; }
        break;
    case XKB_KEY_n:
    case XKB_KEY_N:
        nav_sibling(+1);
        break;
    case XKB_KEY_p:
    case XKB_KEY_P:
        nav_sibling(-1);
        break;
    case XKB_KEY_c:
    case XKB_KEY_C:
        copy_path_clip();
        break;
    default: break;
    }
}

static const struct wl_keyboard_listener g_kbd_listener = {
    .keymap = kbd_keymap, .enter = kbd_enter, .leave = kbd_leave,
    .key = kbd_key, .modifiers = kbd_modifiers, .repeat_info = kbd_repeat,
};

static void seat_caps(void *d, struct wl_seat *seat, uint32_t caps) {
    (void)d;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_ptr) {
        g_ptr = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_ptr, &g_ptr_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_KEYBOARD) && !g_kbd) {
        g_kbd = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(g_kbd, &g_kbd_listener, NULL);
    }
}
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d;(void)s;(void)n; }
static const struct wl_seat_listener g_seat_listener = { .capabilities = seat_caps, .name = seat_name };

static void wm_ping(void *d, struct xdg_wm_base *wm, uint32_t s) { (void)d; xdg_wm_base_pong(wm, s); }
static const struct xdg_wm_base_listener g_wm_listener = { .ping = wm_ping };

static void xdg_cfg(void *d, struct xdg_surface *xs, uint32_t s) {
    (void)d; xdg_surface_ack_configure(xs, s); g_configured = true; g_dirty = true;
}
static const struct xdg_surface_listener g_xdg_listener = { .configure = xdg_cfg };

static void tl_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)tl; (void)st;
    if (w > 0 && h > 0 && (w != g_surf_w || h != g_surf_h)) {
        g_surf_w = w; g_surf_h = h; g_dirty = true;
    }
}
static void tl_close(void *d, struct xdg_toplevel *tl) { (void)d; (void)tl; g_running = false; }
static void tl_bounds(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h) { (void)d;(void)tl;(void)w;(void)h; }
static void tl_caps(void *d, struct xdg_toplevel *tl, struct wl_array *c) { (void)d;(void)tl;(void)c; }
static const struct xdg_toplevel_listener g_tl_listener = {
    .configure = tl_cfg, .close = tl_close, .configure_bounds = tl_bounds, .wm_capabilities = tl_caps,
};

static void frac_pref(void *d, struct wp_fractional_scale_v1 *fs, uint32_t sc) {
    (void)d; (void)fs; g_frac_scale = (double)sc / 120.0; g_dirty = true;
}
static const struct wp_fractional_scale_v1_listener g_frac_listener = { .preferred_scale = frac_pref };

static void reg_global(void *d, struct wl_registry *reg, uint32_t name, const char *iface, uint32_t ver) {
    (void)d; (void)ver;
    if (!strcmp(iface, wl_compositor_interface.name))
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    else if (!strcmp(iface, wl_shm_interface.name))
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (!strcmp(iface, xdg_wm_base_interface.name)) {
        g_wm = wl_registry_bind(reg, name, &xdg_wm_base_interface, ver >= 2 ? 2 : 1);
        xdg_wm_base_add_listener(g_wm, &g_wm_listener, NULL);
    } else if (!strcmp(iface, wl_seat_interface.name)) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, ver >= 5 ? 5 : ver);
        wl_seat_add_listener(g_seat, &g_seat_listener, NULL);
    } else if (!strcmp(iface, wp_viewporter_interface.name))
        g_viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name))
        g_frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d;(void)r;(void)n; }
static const struct wl_registry_listener g_reg_listener = { .global = reg_global, .global_remove = reg_remove };

static void on_sig(int s) { (void)s; g_running = false; }

static void pump_video_frame(void) {
    if (!g_st.is_video) return;
    double now = now_sec();
    if (g_st.playing) {
        double target_pos = g_play_base_pos + (now - g_play_base_wall) * g_st.speed;
        if (g_st.dur_sec > 0.0 && target_pos > g_st.dur_sec) target_pos = g_st.dur_sec;
        if (fabs(target_pos - g_st.pos_sec) >= 0.015) {
            g_st.pos_sec = target_pos;
            g_dirty = true;
        }
    }

    bool swapped = false;
    pthread_mutex_lock(&g_v_mtx);
    while (g_vr_count > 0) {
        VidFrame *f = &g_vring[g_vr_head];
        if (!f->valid) { g_vr_head = (g_vr_head + 1) % VID_RING_SLOTS; g_vr_count--; continue; }
        if (g_st.playing && f->pts > g_st.pos_sec + 0.008 && g_st.media_surf != NULL) break;

        if (!g_st.media_surf || cairo_image_surface_get_width(g_st.media_surf) != f->w ||
            cairo_image_surface_get_height(g_st.media_surf) != f->h) {
            if (g_st.media_surf) cairo_surface_destroy(g_st.media_surf);
            g_st.media_surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, f->w, f->h);
        }
        uint8_t *dst = cairo_image_surface_get_data(g_st.media_surf);
        int ds = cairo_image_surface_get_stride(g_st.media_surf);
        size_t row_b = (size_t)f->w * 4;
        for (int y = 0; y < f->h; y++)
            memcpy(dst + (size_t)y * (size_t)ds, f->bgra + (size_t)y * (size_t)f->stride, row_b);
        cairo_surface_mark_dirty(g_st.media_surf);
        f->valid = false;
        g_vr_head = (g_vr_head + 1) % VID_RING_SLOTS;
        g_vr_count--;
        swapped = true;
        if (!g_st.playing) break;
    }
    bool empty_eof = (g_vr_count == 0 && atomic_load(&g_v_eof));
    pthread_mutex_unlock(&g_v_mtx);

    if (swapped) g_dirty = true;
    if (empty_eof && g_st.playing) {
        if (g_st.loop) {
            vid_seek(0.0);
        } else {
            g_st.playing = false;
            g_st.pos_sec = g_st.dur_sec;
            touch_hud();
            g_dirty = true;
        }
    }
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: fioren-view [--probe] <image-or-video>\n");
        return 1;
    }
    find_tool_bin("ffmpeg", g_ffmpeg_bin, sizeof(g_ffmpeg_bin));
    find_tool_bin("ffprobe", g_ffprobe_bin, sizeof(g_ffprobe_bin));

    if (!strcmp(argv[1], "--probe") && argc >= 3) {
        const char *p = argv[2];
        if (is_video_ext(p)) {
            bool ok = probe_video_meta(p);
            printf("VIDEO ok=%d ffmpeg=%s ffprobe=%s %dx%d fps=%.2f dur=%.2f codec=%s pix=%s color=%s audio=%d(%s %s %s)\n",
                   ok, g_ffmpeg_bin, g_ffprobe_bin, g_st.src_w, g_st.src_h, g_st.fps, g_st.dur_sec,
                   g_st.v_codec, g_st.v_pix_fmt, g_st.v_color, g_st.has_audio, g_st.a_codec, g_st.a_rate, g_st.a_chan);
            return ok ? 0 : 1;
        } else {
            cairo_surface_t *sf = load_image_any(p, g_st.img_fmt, sizeof(g_st.img_fmt), g_st.img_color, sizeof(g_st.img_color));
            if (!sf) { printf("IMAGE FAIL %s\n", p); return 1; }
            printf("IMAGE OK %dx%d fmt=%s color=%s\n",
                   cairo_image_surface_get_width(sf), cairo_image_surface_get_height(sf),
                   g_st.img_fmt, g_st.img_color);
            cairo_surface_destroy(sf);
            return 0;
        }
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    memset(&g_st, 0, sizeof(g_st));
    g_st.volume = 0.85;
    g_st.speed = 1.0;
    g_st.fit_mode = true;
    g_st.hud_active = true;
    g_st.hud_alpha = 1.0;
    g_pal = v_load_pal(&g_pal_stamp);

    if (pipe2(g_wake_fd, O_NONBLOCK | O_CLOEXEC) != 0) { perror("pipe2"); return 1; }
    g_xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) { fprintf(stderr, "fioren-view: cannot connect to Wayland\n"); return 1; }
    g_reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(g_reg, &g_reg_listener, NULL);
    wl_display_roundtrip(g_dpy);
    if (!g_comp || !g_shm || !g_wm) { fprintf(stderr, "fioren-view: missing Wayland globals\n"); return 1; }

    g_surf = wl_compositor_create_surface(g_comp);
    if (g_viewporter) g_viewport = wp_viewporter_get_viewport(g_viewporter, g_surf);
    if (g_frac_mgr) {
        g_frac_obj = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_surf);
        wp_fractional_scale_v1_add_listener(g_frac_obj, &g_frac_listener, NULL);
    }
    g_xdg_surf = xdg_wm_base_get_xdg_surface(g_wm, g_surf);
    xdg_surface_add_listener(g_xdg_surf, &g_xdg_listener, NULL);
    g_toplevel = xdg_surface_get_toplevel(g_xdg_surf);
    xdg_toplevel_add_listener(g_toplevel, &g_tl_listener, NULL);
    xdg_toplevel_set_app_id(g_toplevel, "fioren-view");
    xdg_toplevel_set_min_size(g_toplevel, 480, 320);
    wl_surface_commit(g_surf);

    open_media(argv[1]);
    wl_display_roundtrip(g_dpy);

    double last_pal = now_sec();
    double last_tick = now_sec();
    while (g_running) {
        char drain[64];
        while (read(g_wake_fd[0], drain, sizeof(drain)) > 0) {}

        double t = now_sec();
        double dt = t - last_tick;
        last_tick = t;
        if (dt > 0.1) dt = 0.1;

        pump_video_frame();

        bool keep_hud = g_st.info_open || g_seek_drag || g_vol_drag || (g_st.is_video && !g_st.playing);
        if (!keep_hud && (t - g_last_input_t) > HUD_HIDE_SEC) g_st.hud_active = false;
        double target_a = (keep_hud || g_st.hud_active) ? 1.0 : 0.0;
        if (fabs(g_st.hud_alpha - target_a) > 0.01) {
            double rate = target_a > g_st.hud_alpha ? 7.5 : 3.2;
            g_st.hud_alpha += (target_a > g_st.hud_alpha ? 1.0 : -1.0) * rate * dt;
            if (g_st.hud_alpha < 0.0) g_st.hud_alpha = 0.0;
            if (g_st.hud_alpha > 1.0) g_st.hud_alpha = 1.0;
            g_dirty = true;
        }
        if (g_st.toast_on && t >= g_toast_until) { g_st.toast_on = false; g_dirty = true; }
        if (t - last_pal >= 0.5) {
            last_pal = t;
            VStamp st = v_stat_stamp(VIEW_THEME_COLORS);
            if (!v_stamp_eq(st, g_pal_stamp)) { g_pal = v_load_pal(&g_pal_stamp); g_dirty = true; }
        }

        if (g_dirty) render_frame();

        while (wl_display_prepare_read(g_dpy) != 0) wl_display_dispatch_pending(g_dpy);
        if (wl_display_flush(g_dpy) < 0 && errno != EAGAIN) { wl_display_cancel_read(g_dpy); break; }

        int timeout = (g_st.is_video && g_st.playing) ? 8 : (fabs(g_st.hud_alpha - target_a) > 0.01 ? 16 : 250);
        struct pollfd pfds[2] = {
            { .fd = wl_display_get_fd(g_dpy), .events = POLLIN },
            { .fd = g_wake_fd[0], .events = POLLIN },
        };
        int pr = poll(pfds, 2, timeout);
        if (pr < 0) {
            wl_display_cancel_read(g_dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) { wl_display_cancel_read(g_dpy); break; }
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(g_dpy) < 0) break;
            if (wl_display_dispatch_pending(g_dpy) < 0) break;
        } else {
            wl_display_cancel_read(g_dpy);
        }
    }

    stop_video_threads();
    if (g_st.media_surf) cairo_surface_destroy(g_st.media_surf);
    shm_destroy(&g_bufs[0]);
    shm_destroy(&g_bufs[1]);
    if (g_wake_fd[0] >= 0) close(g_wake_fd[0]);
    if (g_wake_fd[1] >= 0) close(g_wake_fd[1]);
    if (g_xkb_state) xkb_state_unref(g_xkb_state);
    if (g_xkb_map) xkb_keymap_unref(g_xkb_map);
    if (g_xkb_ctx) xkb_context_unref(g_xkb_ctx);
    if (g_toplevel) xdg_toplevel_destroy(g_toplevel);
    if (g_xdg_surf) xdg_surface_destroy(g_xdg_surf);
    if (g_frac_obj) wp_fractional_scale_v1_destroy(g_frac_obj);
    if (g_viewport) wp_viewport_destroy(g_viewport);
    if (g_surf) wl_surface_destroy(g_surf);
    if (g_dpy) wl_display_disconnect(g_dpy);
    return 0;
}

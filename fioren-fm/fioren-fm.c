#define _GNU_SOURCE
#include <cairo/cairo.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/inotify.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "xdg-shell-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"

#include "config.h"
#include "zip_ops.h"
#include "img_ops.h"
#include "fs_ops.h"
#include "render.h"

#define FM_DRAG_THRESH 6.0
#define FM_DBLCLICK_MS 380.0
#define FM_MAX_JOBS 64

typedef struct {
    struct wl_buffer *buf;
    void *data;
    size_t size;
    int w, h;
    bool busy;
} ShmBuf;

typedef struct FmOffer {
    struct wl_data_offer *offer;
    bool has_gnome;
    bool has_uri;
    struct FmOffer *next;
} FmOffer;

typedef enum {
    JOB_NONE = 0,
    JOB_THUMB,
    JOB_COPY,
    JOB_MOVE,
    JOB_TRASH,
    JOB_DELETE,
    JOB_EMPTY_TRASH,
    JOB_ZIP,
    JOB_TAR,
    JOB_EXTRACT,
    JOB_IMG_COMPRESS,
} JobKind;

typedef struct {
    JobKind kind;
    uint64_t gen;
    int entry_idx;
    int thumb_max;
    int img_fmt;
    int img_qual;
    int img_max;
    bool extract_to_dir;
    char dst_dir[1024];
    char out_path[1024];
    char base_dir[1024];
    char **paths;
    int npaths;
} FmJob;

typedef struct {
    JobKind kind;
    uint64_t gen;
    int entry_idx;
    bool ok;
    char msg[192];
    unsigned char *thumb_px;
    int thumb_w;
    int thumb_h;
    int thumb_stride;
    int img_w;
    int img_h;
} FmJobResult;

/* Globals */
static volatile sig_atomic_t g_running = 1;
static int g_exit_code = 0;
static FmState g_st;
static _Atomic uint64_t g_nav_gen = 1;
static char g_ffmpeg_path[512] = "";
static bool g_ffmpeg_checked = false;
static pthread_mutex_t g_ff_mtx = PTHREAD_MUTEX_INITIALIZER;
static int g_inotify_fd = -1;
static int g_inotify_wd = -1;
static char g_inotify_path[1024] = "";
static bool g_dir_reload_pending = false;
static bool g_dir_self_gone = false;
static double g_dir_reload_at = 0.0;

/* Wayland state */
static struct wl_display *g_dpy = NULL;
static struct wl_registry *g_reg = NULL;
static struct wl_compositor *g_comp = NULL;
static struct wl_shm *g_shm = NULL;
static struct xdg_wm_base *g_wm = NULL;
static struct wp_viewporter *g_viewporter = NULL;
static struct wp_viewport *g_viewport = NULL;
static struct wp_fractional_scale_manager_v1 *g_frac_mgr = NULL;
static struct wp_fractional_scale_v1 *g_frac_obj = NULL;
static struct wl_seat *g_seat = NULL;
static struct wl_pointer *g_ptr = NULL;
static struct wl_keyboard *g_kbd = NULL;
static struct wl_data_device_manager *g_ddm = NULL;
static struct wl_data_device *g_dd = NULL;
static struct wl_surface *g_surf = NULL;
static struct xdg_surface *g_xdg_surf = NULL;
static struct xdg_toplevel *g_toplevel = NULL;
static struct wl_surface *g_drag_surf = NULL;
static ShmBuf g_drag_shm = {0};

static ShmBuf g_bufs[2];
static int g_cur_buf = 0;
static bool g_configured = false;
static bool g_dirty = true;
static int g_output_scale = 1;
static double g_frac_scale = 0.0;
static int g_surf_w = 0, g_surf_h = 0;

static inline double fm_ui_scale(void) {
    double s = g_cfg.ui_scale;
    if (s < 0.75) return 0.75;
    if (s > 2.5) return 2.5;
    return s;
}

static void sync_ui_size(void) {
    if (g_surf_w <= 0 || g_surf_h <= 0) return;
    double s = fm_ui_scale();
    g_st.win_w = (int)lround((double)g_surf_w / s);
    g_st.win_h = (int)lround((double)g_surf_h / s);
    if (g_st.win_w < 320) g_st.win_w = 320;
    if (g_st.win_h < 240) g_st.win_h = 240;
}

/* Keyboard / XKB */
static struct xkb_context *g_xkb_ctx = NULL;
static struct xkb_keymap *g_xkb_map = NULL;
static struct xkb_state *g_xkb_state = NULL;
static bool g_mod_ctrl = false, g_mod_shift = false, g_mod_alt = false;
static int32_t g_rep_rate = 30, g_rep_delay = 400;
static uint32_t g_rep_key = 0;
static double g_rep_next = 0.0;

/* Pointer */
static double g_px = 0.0, g_py = 0.0;
static uint32_t g_last_serial = 0;
static uint32_t g_enter_serial = 0;
static bool g_btn_down = false;
static double g_down_x = 0.0, g_down_y = 0.0;
static int g_down_entry = -1;
static double g_last_click_ts = 0.0;
static double g_last_click_x = 0.0, g_last_click_y = 0.0;
static int g_last_click_entry = -1;

/* Selection & Drag-and-Drop */
static struct wl_data_source *g_clip_src = NULL;
static char **g_clip_paths = NULL;
static int g_clip_n = 0;
static bool g_clip_is_cut = false;

static struct wl_data_source *g_drag_src = NULL;
static char **g_drag_paths = NULL;
static int g_drag_n = 0;

static FmOffer *g_offers = NULL;
static FmOffer *g_sel_offer = NULL;
static FmOffer *g_dnd_offer = NULL;
static uint32_t g_dnd_enter_serial = 0;
static double g_dnd_x = 0.0, g_dnd_y = 0.0;

/* Background worker */
static pthread_t g_worker;
static bool g_worker_started = false;
static pthread_mutex_t g_jq_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_jq_cond = PTHREAD_COND_INITIALIZER;
static bool g_worker_stop = false;
static int g_active_jobs = 0;
static FmJob g_jobs[FM_MAX_JOBS];
static int g_jq_head = 0, g_jq_tail = 0, g_jq_cnt = 0;
static FmJobResult g_res[FM_MAX_JOBS * 4];
static int g_rq_head = 0, g_rq_tail = 0, g_rq_cnt = 0;
static int g_wake_fd[2] = { -1, -1 };
static _Atomic uint64_t g_tmp_seq = 0;
static bool g_thumb_cache_pruned = false;

/* Pending modal context */
static char g_rename_target[1024];
static char **g_pending_paths = NULL;
static int g_pending_npaths = 0;

static double now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static void set_status(const char *msg, double dur_sec) {
    snprintf(g_st.status_msg, sizeof(g_st.status_msg), "%s", msg);
    g_st.status_until = now_sec() + dur_sec;
    g_dirty = true;
}

static void free_str_list(char **arr, int n) {
    if (!arr) return;
    for (int i = 0; i < n; i++) free(arr[i]);
    free(arr);
}

static char **dup_selected_paths(int *out_n) {
    int cnt = 0;
    for (int i = 0; i < g_st.nentries; i++)
        if (g_st.entries[i].selected) cnt++;
    if (cnt == 0) { *out_n = 0; return NULL; }
    char **arr = calloc((size_t)cnt, sizeof(char *));
    if (!arr) { *out_n = 0; return NULL; }
    int k = 0;
    for (int i = 0; i < g_st.nentries; i++) {
        if (!g_st.entries[i].selected) continue;
        char *s = strdup(g_st.entries[i].full);
        if (!s) {
            free_str_list(arr, k);
            *out_n = 0;
            return NULL;
        }
        arr[k++] = s;
    }
    *out_n = k;
    return arr;
}

static void clear_selection(void) {
    for (int i = 0; i < g_st.nentries; i++) g_st.entries[i].selected = false;
}

static int count_selected(void) {
    int c = 0;
    for (int i = 0; i < g_st.nentries; i++) if (g_st.entries[i].selected) c++;
    return c;
}

static void free_job(FmJob *j) {
    free_str_list(j->paths, j->npaths);
    memset(j, 0, sizeof(*j));
}

static bool enqueue_job(const FmJob *j) {
    pthread_mutex_lock(&g_jq_mtx);
    if (g_jq_cnt >= FM_MAX_JOBS) {
        pthread_mutex_unlock(&g_jq_mtx);
        return false;
    }
    g_jobs[g_jq_tail] = *j;
    g_jq_tail = (g_jq_tail + 1) % FM_MAX_JOBS;
    g_jq_cnt++;
    if (j->kind != JOB_THUMB) {
        g_active_jobs++;
        g_st.job_busy = true;
    }
    pthread_cond_signal(&g_jq_cond);
    pthread_mutex_unlock(&g_jq_mtx);
    return true;
}

static void push_result(const FmJobResult *r) {
    pthread_mutex_lock(&g_jq_mtx);
    if (g_rq_cnt < FM_MAX_JOBS * 4) {
        g_res[g_rq_tail] = *r;
        g_rq_tail = (g_rq_tail + 1) % (FM_MAX_JOBS * 4);
        g_rq_cnt++;
    } else {
        free(r->thumb_px);
    }
    pthread_mutex_unlock(&g_jq_mtx);
    if (g_wake_fd[1] >= 0) {
        char b = 1;
        ssize_t unused = write(g_wake_fd[1], &b, 1);
        (void)unused;
    }
}

static const char *get_ffmpeg_bin(void) {
    pthread_mutex_lock(&g_ff_mtx);
    if (!g_ffmpeg_checked) {
        g_ffmpeg_checked = true;
        const char *path = getenv("PATH");
        if (path) {
            char buf[4096];
            snprintf(buf, sizeof(buf), "%s", path);
            char *save = NULL;
            for (char *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
                char cand[1024];
                snprintf(cand, sizeof(cand), "%s/ffmpeg", d);
                if (access(cand, X_OK) == 0) {
                    snprintf(g_ffmpeg_path, sizeof(g_ffmpeg_path), "%s", cand);
                    break;
                }
            }
        }
        if (!g_ffmpeg_path[0]) {
            glob_t g = {0};
            if (glob("/nix/store/*ffmpeg*/bin/ffmpeg", 0, NULL, &g) == 0) {
                for (size_t i = 0; i < g.gl_pathc; i++) {
                    if (access(g.gl_pathv[i], X_OK) == 0) {
                        snprintf(g_ffmpeg_path, sizeof(g_ffmpeg_path), "%s", g.gl_pathv[i]);
                        break;
                    }
                }
            }
            globfree(&g);
        }
    }
    pthread_mutex_unlock(&g_ff_mtx);
    return g_ffmpeg_path[0] ? g_ffmpeg_path : NULL;
}

static uint64_t thumb_hash_key(const char *path, const struct stat *st) {
    uint64_t h = 14695981039346656037ULL;
    const unsigned char *p = (const unsigned char *)path;
    while (*p) { h ^= *p++; h *= 1099511628211ULL; }
    uint64_t meta[3] = { (uint64_t)st->st_mtim.tv_sec, (uint64_t)st->st_mtim.tv_nsec, (uint64_t)st->st_size };
    p = (const unsigned char *)meta;
    for (size_t i = 0; i < sizeof(meta); i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}

typedef struct {
    char name[256];
    time_t mtime;
} ThumbCacheEntry;

static int cmp_thumb_cache_mtime(const void *a, const void *b) {
    const ThumbCacheEntry *ta = (const ThumbCacheEntry *)a;
    const ThumbCacheEntry *tb = (const ThumbCacheEntry *)b;
    if (ta->mtime < tb->mtime) return -1;
    if (ta->mtime > tb->mtime) return 1;
    return 0;
}

/* Keep the disk thumbnail cache bounded so it never grows indefinitely over months of use. */
static void thumb_cache_prune_once(const char *dir) {
    if (g_thumb_cache_pruned) return;
    g_thumb_cache_pruned = true;
    DIR *d = opendir(dir);
    if (!d) return;
    size_t cap = 512, cnt = 0;
    ThumbCacheEntry *arr = malloc(cap * sizeof(*arr));
    if (!arr) { closedir(d); return; }
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX];
        int n = snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(full)) continue;
        struct stat st;
        if (lstat(full, &st) != 0 || !S_ISREG(st.st_mode)) continue;
        if (cnt >= cap) {
            size_t nc = cap * 2;
            ThumbCacheEntry *na = realloc(arr, nc * sizeof(*na));
            if (!na) break;
            arr = na;
            cap = nc;
        }
        snprintf(arr[cnt].name, sizeof(arr[cnt].name), "%s", de->d_name);
        arr[cnt].mtime = st.st_mtime;
        cnt++;
    }
    closedir(d);
    const size_t max_files = 512;
    if (cnt > max_files) {
        qsort(arr, cnt, sizeof(*arr), cmp_thumb_cache_mtime);
        size_t drop = cnt - max_files;
        for (size_t i = 0; i < drop; i++) {
            char full[PATH_MAX];
            snprintf(full, sizeof(full), "%s/%s", dir, arr[i].name);
            unlink(full);
        }
    }
    free(arr);
}

static bool thumb_cache_path(const char *path, const struct stat *st, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return false;
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/.cache/fioren-fm/thumbs", home);
    zip_mkdir_p(dir);
    thumb_cache_prune_once(dir);
    uint64_t h = thumb_hash_key(path, st);
    snprintf(out, cap, "%s/%016llx.jpg", dir, (unsigned long long)h);
    return true;
}

/* Low-CPU, nice+10, single-threaded ffmpeg frame extract with hard 4s timeout and atomic cache write. */
static bool extract_video_thumb_cache(const char *src, const char *cache_jpg, const char *seek_ss) {
    const char *ff = get_ffmpeg_bin();
    if (!ff) return false;
    char tmp[1088];
    uint64_t seq = atomic_fetch_add(&g_tmp_seq, 1);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%llu", cache_jpg, (long)getpid(), (unsigned long long)seq);
    unlink(tmp);

    pid_t pid = fork();
    if (pid < 0) return false;
    if (pid == 0) {
        setpriority(PRIO_PROCESS, 0, 10);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, 0);
            dup2(dn, 1);
            dup2(dn, 2);
            if (dn > 2) close(dn);
        }
        char *av[] = {
            (char *)ff, "-nostdin", "-hide_banner", "-loglevel", "error",
            "-threads", "1", "-ss", (char *)seek_ss, "-i", (char *)src,
            "-an", "-sn", "-dn", "-frames:v", "1",
            "-vf", "scale=200:200:force_original_aspect_ratio=decrease",
            "-q:v", "5", "-f", "image2", "-y", tmp, NULL
        };
        execv(ff, av);
        _exit(127);
    }

    int status = 0;
    double deadline = now_sec() + 4.0;
    bool done = false;
    while (now_sec() < deadline) {
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == pid) { done = true; break; }
        if (r < 0) {
            if (errno == EINTR) continue;
            done = true; status = 1; break;
        }
        usleep(12000);
    }
    if (!done) {
        kill(pid, SIGTERM);
        usleep(25000);
        pid_t r = waitpid(pid, &status, WNOHANG);
        if (r == 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
        unlink(tmp);
        return false;
    }

    struct stat tst;
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0 && stat(tmp, &tst) == 0 && tst.st_size > 128) {
        if (rename(tmp, cache_jpg) == 0) return true;
    }
    unlink(tmp);
    return false;
}

static bool rgba_to_thumb_argb(const unsigned char *raw, int iw, int ih, int max_side,
                               unsigned char **out_px, int *out_w, int *out_h, int *out_stride) {
    if (!raw || iw <= 0 || ih <= 0 || max_side <= 0) return false;
    int dw = iw, dh = ih;
    unsigned char *use = (unsigned char *)raw;
    bool free_use = false;
    if (iw > max_side || ih > max_side) {
        double f = (double)max_side / (double)(iw > ih ? iw : ih);
        dw = (int)fmax(1.0, lround(iw * f));
        dh = (int)fmax(1.0, lround(ih * f));
        unsigned char *rs = img_box_resize(raw, iw, ih, 4, dw, dh);
        if (!rs) return false;
        use = rs;
        free_use = true;
    }
    int stride = cairo_format_stride_for_width(CAIRO_FORMAT_ARGB32, dw);
    if (stride <= 0) {
        if (free_use) free(use);
        return false;
    }
    unsigned char *dst = calloc((size_t)stride * (size_t)dh, 1);
    if (!dst) {
        if (free_use) free(use);
        return false;
    }
    for (int y = 0; y < dh; y++) {
        uint32_t *row = (uint32_t *)(dst + (size_t)y * (size_t)stride);
        const unsigned char *sp = use + (size_t)y * (size_t)dw * 4u;
        for (int x = 0; x < dw; x++) {
            uint32_t r = sp[x * 4 + 0], g = sp[x * 4 + 1], b = sp[x * 4 + 2], a = sp[x * 4 + 3];
            if (a == 255) row[x] = 0xFF000000u | (r << 16) | (g << 8) | b;
            else if (a > 0) {
                r = (r * a + 127) / 255; g = (g * a + 127) / 255; b = (b * a + 127) / 255;
                row[x] = (a << 24) | (r << 16) | (g << 8) | b;
            }
        }
    }
    if (free_use) free(use);
    *out_px = dst;
    *out_w = dw;
    *out_h = dh;
    *out_stride = stride;
    return true;
}

static bool decode_thumb_buf(const char *path, int max_side,
                             unsigned char **out_px, int *out_w, int *out_h,
                             int *out_stride, int *orig_w, int *orig_h) {
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0) return false;
    bool is_vid = fs_is_video(path);
    int max_mb = atomic_load(&g_thumb_max_mb);
    if (!is_vid && st.st_size > (off_t)max_mb * 1024 * 1024) return false;

    char cpath[1024] = "";
    bool have_cache = thumb_cache_path(path, &st, cpath, sizeof(cpath));
    if (have_cache && access(cpath, R_OK) == 0) {
        int cw = 0, ch = 0, cc = 0;
        unsigned char *cr = stbi_load(cpath, &cw, &ch, &cc, 4);
        if (cr && cw > 0 && ch > 0) {
            /* Cached JPEG is downscaled to <=200px, so leave orig_w/h=0 for Properties to query real dimensions. */
            *orig_w = 0; *orig_h = 0;
            bool ok = rgba_to_thumb_argb(cr, cw, ch, max_side, out_px, out_w, out_h, out_stride);
            stbi_image_free(cr);
            if (ok) return true;
        }
        if (cr) stbi_image_free(cr);
    }

    if (is_vid) {
        if (!have_cache) return false;
        if (!extract_video_thumb_cache(path, cpath, "1") &&
            !extract_video_thumb_cache(path, cpath, "0"))
            return false;
        int cw = 0, ch = 0, cc = 0;
        unsigned char *cr = stbi_load(cpath, &cw, &ch, &cc, 4);
        if (!cr || cw <= 0 || ch <= 0) { if (cr) stbi_image_free(cr); return false; }
        *orig_w = 0; *orig_h = 0;
        bool ok = rgba_to_thumb_argb(cr, cw, ch, max_side, out_px, out_w, out_h, out_stride);
        stbi_image_free(cr);
        return ok;
    }

    int iw = 0, ih = 0, comp = 0;
    unsigned char *raw = stbi_load(path, &iw, &ih, &comp, 4);
    if (!raw || iw <= 0 || ih <= 0 || iw > 32767 || ih > 32767) {
        if (raw) stbi_image_free(raw);
        return false;
    }
    *orig_w = iw;
    *orig_h = ih;
#if FIOREN_HAVE_JPEG
    /* Save opaque scaled RGB JPEG thumbnail to disk cache for instant subsequent opens */
    if (have_cache && comp == 3 && (iw > 320 || ih > 320)) {
        double f = 200.0 / (double)(iw > ih ? iw : ih);
        int cw = (int)fmax(1.0, lround(iw * f));
        int ch = (int)fmax(1.0, lround(ih * f));
        unsigned char *crs = img_box_resize(raw, iw, ih, 4, cw, ch);
        unsigned char *rgb = crs ? malloc((size_t)cw * (size_t)ch * 3u) : NULL;
        if (crs && rgb) {
            for (size_t i = 0; i < (size_t)cw * (size_t)ch; i++) {
                rgb[i * 3 + 0] = crs[i * 4 + 0];
                rgb[i * 3 + 1] = crs[i * 4 + 1];
                rgb[i * 3 + 2] = crs[i * 4 + 2];
            }
            char tmp[1088];
            uint64_t seq = atomic_fetch_add(&g_tmp_seq, 1);
            snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%llu", cpath, (long)getpid(), (unsigned long long)seq);
            if (img_write_jpeg(tmp, rgb, cw, ch, 82)) rename(tmp, cpath);
            else unlink(tmp);
        }
        free(rgb);
        free(crs);
    }
#endif
    bool ok = rgba_to_thumb_argb(raw, iw, ih, max_side, out_px, out_w, out_h, out_stride);
    stbi_image_free(raw);
    return ok;
}

static void *worker_main(void *arg) {
    (void)arg;
    for (;;) {
        pthread_mutex_lock(&g_jq_mtx);
        while (g_jq_cnt == 0 && !g_worker_stop)
            pthread_cond_wait(&g_jq_cond, &g_jq_mtx);
        if (g_worker_stop) {
            pthread_mutex_unlock(&g_jq_mtx);
            break;
        }
        FmJob j = g_jobs[g_jq_head];
        memset(&g_jobs[g_jq_head], 0, sizeof(g_jobs[g_jq_head]));
        g_jq_head = (g_jq_head + 1) % FM_MAX_JOBS;
        g_jq_cnt--;
        pthread_mutex_unlock(&g_jq_mtx);

        FmJobResult res;
        memset(&res, 0, sizeof(res));
        res.kind = j.kind;
        res.gen = j.gen;
        res.entry_idx = j.entry_idx;

        char err[160] = "";
        switch (j.kind) {
        case JOB_THUMB:
            if (j.gen != atomic_load(&g_nav_gen)) { free_job(&j); continue; }
            res.ok = decode_thumb_buf(j.out_path, j.thumb_max, &res.thumb_px,
                                      &res.thumb_w, &res.thumb_h, &res.thumb_stride,
                                      &res.img_w, &res.img_h);
            break;
        case JOB_COPY: {
            int okc = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                if (fs_copy_to_dir(j.paths[i], j.dst_dir, err, sizeof(err))) okc++;
                else res.ok = false;
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Copied %d item(s)", okc);
            else snprintf(res.msg, sizeof(res.msg), "Copy error: %s", err[0] ? err : "failed");
            break;
        }
        case JOB_MOVE: {
            int okc = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                if (fs_move_to_dir(j.paths[i], j.dst_dir, err, sizeof(err))) okc++;
                else res.ok = false;
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Moved %d item(s)", okc);
            else snprintf(res.msg, sizeof(res.msg), "Move error: %s", err[0] ? err : "failed");
            break;
        }
        case JOB_TRASH: {
            int okc = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                if (fs_trash_path(j.paths[i], err, sizeof(err))) okc++;
                else res.ok = false;
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Moved %d item(s) to Trash", okc);
            else snprintf(res.msg, sizeof(res.msg), "Trash error: %s", err[0] ? err : "failed");
            break;
        }
        case JOB_DELETE: {
            int okc = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                if (fs_delete_recursive(j.paths[i], err, sizeof(err))) okc++;
                else res.ok = false;
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Deleted %d item(s)", okc);
            else snprintf(res.msg, sizeof(res.msg), "Delete error: %s", err[0] ? err : "failed");
            break;
        }
        case JOB_EMPTY_TRASH:
            res.ok = fs_empty_trash(err, sizeof(err));
            snprintf(res.msg, sizeof(res.msg), "%s", res.ok ? "Trash emptied" : (err[0] ? err : "Empty trash failed"));
            break;
        case JOB_ZIP: {
            int files = 0;
            res.ok = zip_create(j.out_path, (const char *const *)j.paths, j.npaths, &files, err, sizeof(err));
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "ZIP created: %s (%d files)", fs_basename_ptr(j.out_path), files);
            else snprintf(res.msg, sizeof(res.msg), "%s", err[0] ? err : "ZIP failed");
            break;
        }
        case JOB_TAR: {
            const char **rels = calloc((size_t)j.npaths, sizeof(char *));
            if (rels) {
                for (int i = 0; i < j.npaths; i++) rels[i] = fs_basename_ptr(j.paths[i]);
                res.ok = fs_create_tar(j.out_path, j.base_dir, rels, j.npaths, false, err, sizeof(err));
                free(rels);
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Archive created: %s", fs_basename_ptr(j.out_path));
            else snprintf(res.msg, sizeof(res.msg), "%s", err[0] ? err : "tar failed");
            break;
        }
        case JOB_EXTRACT: {
            int files = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                char dest[1024];
                if (j.extract_to_dir) {
                    char stem[512];
                    fs_strip_archive_ext(fs_basename_ptr(j.paths[i]), stem, sizeof(stem));
                    fs_unique_path(j.dst_dir, stem, dest, sizeof(dest));
                } else {
                    snprintf(dest, sizeof(dest), "%s", j.dst_dir);
                }
                int f1 = 0;
                if (fs_extract_archive(j.paths[i], dest, &f1, err, sizeof(err))) files += f1;
                else res.ok = false;
            }
            if (res.ok) snprintf(res.msg, sizeof(res.msg), "Extracted %d file(s)", files);
            else snprintf(res.msg, sizeof(res.msg), "%s", err[0] ? err : "Extract failed");
            break;
        }
        case JOB_IMG_COMPRESS: {
            off_t old_tot = 0, new_tot = 0;
            int okc = 0;
            res.ok = true;
            for (int i = 0; i < j.npaths; i++) {
                const char *src = j.paths[i];
                const char *base = fs_basename_ptr(src);
                char dir[1024], stem[512], outname[640], dst[1024];
                fs_parent_dir(src, dir, sizeof(dir));
                snprintf(stem, sizeof(stem), "%s", base);
                char *dot = strrchr(stem, '.');
                if (dot && dot != stem) *dot = 0;
                snprintf(outname, sizeof(outname), "%s_compressed.%s", stem, j.img_fmt == IMG_FMT_JPEG ? "jpg" : "png");
                fs_unique_path(dir, outname, dst, sizeof(dst));
                off_t osz = 0, nsz = 0;
                if (img_compress_file(src, dst, j.img_fmt, j.img_qual, j.img_max, &osz, &nsz, err, sizeof(err))) {
                    old_tot += osz;
                    new_tot += nsz;
                    okc++;
                } else {
                    res.ok = false;
                }
            }
            if (res.ok) {
                char osb[32], nsb[32];
                fs_fmt_size(old_tot, osb, sizeof(osb));
                fs_fmt_size(new_tot, nsb, sizeof(nsb));
                snprintf(res.msg, sizeof(res.msg), "Compressed %d image(s): %s -> %s", okc, osb, nsb);
            } else {
                snprintf(res.msg, sizeof(res.msg), "%s", err[0] ? err : "Compress failed");
            }
            break;
        }
        default:
            break;
        }
        free_job(&j);
        push_result(&res);
    }
    return NULL;
}

static void queue_visible_thumbs(void) {
    if (!g_cfg.show_thumbnails || g_st.in_apps || g_st.nentries <= 0) return;
    if (g_st.view_mode != VIEW_THUMB && g_st.view_mode != VIEW_ICON) return;

    int cols = 1;
    double row_h = 120.0, top_pad = 16.0;
    fm_grid_metrics(&g_st, NULL, &cols, &row_h, &top_pad);
    double vh = g_st.view_h > 10.0 ? g_st.view_h : (double)g_st.win_h;
    int r0 = (int)fmax(0.0, floor((g_st.scroll_y - top_pad) / fmax(1.0, row_h)) - 2);
    int r1 = (int)ceil((g_st.scroll_y + vh - top_pad) / fmax(1.0, row_h)) + 2;
    int i_start = r0 * cols;
    int i_end = (r1 + 1) * cols;
    if (i_start < 0) i_start = 0;
    if (i_end > g_st.nentries) i_end = g_st.nentries;

    /* Evict off-screen RAM thumbnails when a large media directory has >128 cached bitmaps. */
    int cached = 0, inflight = 0;
    for (int i = 0; i < g_st.nentries; i++) {
        FmEntry *e = &g_st.entries[i];
        if (e->thumb_px) cached++;
        if (e->thumb_queued && !e->thumb_px && !e->thumb_failed) inflight++;
    }
    if (cached > 128) {
        int keep_lo = i_start - cols * 4;
        int keep_hi = i_end + cols * 4;
        for (int i = 0; i < g_st.nentries && cached > 96; i++) {
            if (i >= keep_lo && i < keep_hi) continue;
            FmEntry *e = &g_st.entries[i];
            if (e->thumb_px) {
                free(e->thumb_px);
                e->thumb_px = NULL;
                e->thumb_queued = false;
                cached--;
            }
        }
    }

    /* Keep at most 2 thumbnail jobs in flight and only decode the visible viewport window. */
    if (inflight >= 2) return;

    int max_side = (g_st.view_mode == VIEW_THUMB) ? g_cfg.thumb_size : g_cfg.icon_size;
    uint64_t gen = atomic_load(&g_nav_gen);
    int budget = 2 - inflight;
    for (int i = i_start; i < i_end && budget > 0; i++) {
        FmEntry *e = &g_st.entries[i];
        if (e->is_dir || e->thumb_px || e->thumb_queued || e->thumb_failed) continue;
        if (!fs_is_stbi_image(e->name) && !fs_is_video(e->name)) continue;
        FmJob j = {0};
        j.kind = JOB_THUMB;
        j.gen = gen;
        j.entry_idx = i;
        j.thumb_max = max_side;
        snprintf(j.out_path, sizeof(j.out_path), "%s", e->full);
        if (enqueue_job(&j)) {
            e->thumb_queued = true;
            budget--;
        }
    }
}

/* Re-sort current entries safely without corrupting in-flight thumbnail indices or selection focus. */
static void resort_entries(void) {
    char focus_name[256] = "", anchor_name[256] = "";
    if (g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries)
        snprintf(focus_name, sizeof(focus_name), "%s", g_st.entries[g_st.focus_idx].name);
    if (g_st.anchor_idx >= 0 && g_st.anchor_idx < g_st.nentries)
        snprintf(anchor_name, sizeof(anchor_name), "%s", g_st.entries[g_st.anchor_idx].name);

    atomic_fetch_add(&g_nav_gen, 1);
    for (int i = 0; i < g_st.nentries; i++) {
        if (!g_st.entries[i].thumb_px) g_st.entries[i].thumb_queued = false;
    }
    fs_sort_entries(g_st.entries, g_st.nentries, g_st.sort_col, g_st.sort_asc, g_st.folders_first);

    g_st.focus_idx = -1;
    g_st.anchor_idx = -1;
    for (int i = 0; i < g_st.nentries; i++) {
        if (focus_name[0] && !strcmp(g_st.entries[i].name, focus_name)) g_st.focus_idx = i;
        if (anchor_name[0] && !strcmp(g_st.entries[i].name, anchor_name)) g_st.anchor_idx = i;
    }
    queue_visible_thumbs();
}

static void refresh_fs_stats(void) {
    g_st.fs_free = g_st.fs_total = 0;
    struct statvfs vfs;
    if (!g_st.in_apps && statvfs(g_st.cwd, &vfs) == 0) {
        g_st.fs_free = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
        g_st.fs_total = (uint64_t)vfs.f_blocks * (uint64_t)vfs.f_frsize;
    }
}

static void reload_dir(bool keep_sel) {
    char saved_sel[1024] = "";
    if (keep_sel && g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries)
        snprintf(saved_sel, sizeof(saved_sel), "%s", g_st.entries[g_st.focus_idx].name);

    atomic_fetch_add(&g_nav_gen, 1);
    fs_free_entries_thumbs(g_st.entries, g_st.nentries);
    g_st.nentries = 0;
    g_st.hidden_cnt = 0;
    g_st.ndevs = fs_scan_devices(g_st.devs, FM_MAX_DEVS);

    if (g_st.in_apps) {
        g_st.nentries = fs_scan_applications(g_st.entries, FM_MAX_ENTRIES, g_st.filter_buf);
    } else {
        int n = fs_scan_dir(g_st.cwd, g_st.entries, FM_MAX_ENTRIES,
                            g_st.show_hidden, g_st.sort_col, g_st.sort_asc,
                            g_st.folders_first, g_st.filter_buf, &g_st.hidden_cnt);
        if (n < 0) {
            char msg[128];
            snprintf(msg, sizeof(msg), "Cannot open: %s", strerror(errno));
            set_status(msg, 4.0);
        } else {
            g_st.nentries = n;
        }
    }

    g_st.focus_idx = -1;
    g_st.anchor_idx = -1;
    if (saved_sel[0]) {
        for (int i = 0; i < g_st.nentries; i++) {
            if (!strcmp(g_st.entries[i].name, saved_sel)) {
                g_st.focus_idx = i;
                g_st.entries[i].selected = true;
                break;
            }
        }
    }
    refresh_fs_stats();
    if (g_toplevel) {
        char title[1088];
        if (g_st.pick_mode && g_st.pick_title[0]) snprintf(title, sizeof(title), "%s — fioren-fm", g_st.pick_title);
        else if (g_st.in_apps) snprintf(title, sizeof(title), "Applications — fioren-fm");
        else if (g_st.in_trash) snprintf(title, sizeof(title), "Trash — fioren-fm");
        else snprintf(title, sizeof(title), "%s — fioren-fm", g_st.cwd);
        xdg_toplevel_set_title(g_toplevel, title);
    }
    queue_visible_thumbs();
    g_dirty = true;
}

static void dir_watch_close_watch(void) {
    if (g_inotify_fd >= 0 && g_inotify_wd >= 0) {
        inotify_rm_watch(g_inotify_fd, g_inotify_wd);
    }
    g_inotify_wd = -1;
    g_inotify_path[0] = 0;
}

static void dir_watch_sync(void) {
    if (g_inotify_fd < 0)
        g_inotify_fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (g_inotify_fd < 0) return;

    if (g_st.in_apps || !g_st.cwd[0]) {
        dir_watch_close_watch();
        return;
    }
    if (g_inotify_wd >= 0 && strcmp(g_inotify_path, g_st.cwd) == 0)
        return;

    dir_watch_close_watch();
    uint32_t mask = IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                    IN_CLOSE_WRITE | IN_ATTRIB | IN_DELETE_SELF | IN_MOVE_SELF;
    int wd = inotify_add_watch(g_inotify_fd, g_st.cwd, mask);
    if (wd >= 0) {
        g_inotify_wd = wd;
        snprintf(g_inotify_path, sizeof(g_inotify_path), "%s", g_st.cwd);
    }
}

static void dir_watch_drain(void) {
    if (g_inotify_fd < 0) return;
    char buf[4096] __attribute__((aligned(__alignof__(struct inotify_event))));
    bool trigger = false;
    for (;;) {
        ssize_t n = read(g_inotify_fd, buf, sizeof(buf));
        if (n <= 0) break;
        for (char *p = buf; p < buf + n; ) {
            const struct inotify_event *ev = (const struct inotify_event *)p;
            p += sizeof(*ev) + ev->len;
            if (ev->mask & IN_Q_OVERFLOW) {
                trigger = true;
                continue;
            }
            if (ev->mask & (IN_DELETE_SELF | IN_MOVE_SELF)) {
                g_dir_self_gone = true;
                trigger = true;
                continue;
            }
            if (ev->wd != g_inotify_wd) continue;
            if (ev->len > 0 && ev->name[0] == '.' && !g_st.show_hidden) continue;
            if (ev->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO |
                            IN_CLOSE_WRITE | IN_ATTRIB))
                trigger = true;
        }
    }
    if (trigger) {
        g_dir_reload_pending = true;
        g_dir_reload_at = now_sec() + 0.18;
    }
}

static bool navigate_to(const char *path, bool push_hist, bool apps_mode) {
    g_st.ctx_open = false;
    if (apps_mode) {
        g_st.in_apps = true;
        g_st.in_trash = false;
        g_st.scroll_y = 0;
    } else {
        char clean[1024];
        fs_clean_path(path, clean, sizeof(clean));
        struct stat st;
        if (stat(clean, &st) != 0 || !S_ISDIR(st.st_mode)) {
            set_status("Directory not found", 3.0);
            return false;
        }
        g_st.in_apps = false;
        g_st.scroll_y = 0;
        snprintf(g_st.cwd, sizeof(g_st.cwd), "%s", clean);
        g_st.in_trash = !strcmp(clean, g_st.trash_files);
        snprintf(g_st.path_buf, sizeof(g_st.path_buf), "%s", clean);
        if (push_hist) {
            if (g_st.hist_pos + 1 < g_st.hist_len) g_st.hist_len = g_st.hist_pos + 1;
            if (g_st.hist_len == 0 || strcmp(g_st.hist[g_st.hist_len - 1], clean) != 0) {
                if (g_st.hist_len < FM_MAX_HIST) {
                    snprintf(g_st.hist[g_st.hist_len], sizeof(g_st.hist[0]), "%s", clean);
                    g_st.hist_pos = g_st.hist_len++;
                } else {
                    memmove(g_st.hist[0], g_st.hist[1], (FM_MAX_HIST - 1) * sizeof(g_st.hist[0]));
                    snprintf(g_st.hist[FM_MAX_HIST - 1], sizeof(g_st.hist[0]), "%s", clean);
                    g_st.hist_pos = FM_MAX_HIST - 1;
                }
            }
        }
    }
    reload_dir(false);
    g_dir_reload_pending = false;
    g_dir_self_gone = false;
    dir_watch_sync();
    return true;
}

static void navigate_hist(int delta) {
    int nxt = g_st.hist_pos + delta;
    if (nxt < 0 || nxt >= g_st.hist_len) return;
    if (navigate_to(g_st.hist[nxt], false, false))
        g_st.hist_pos = nxt;
}

static void drain_worker_results(void) {
    char buf[64];
    while (g_wake_fd[0] >= 0 && read(g_wake_fd[0], buf, sizeof(buf)) > 0) {}

    bool need_reload = false;
    for (;;) {
        pthread_mutex_lock(&g_jq_mtx);
        if (g_rq_cnt == 0) {
            g_st.job_busy = (g_active_jobs > 0);
            pthread_mutex_unlock(&g_jq_mtx);
            break;
        }
        FmJobResult r = g_res[g_rq_head];
        g_rq_head = (g_rq_head + 1) % (FM_MAX_JOBS * 4);
        g_rq_cnt--;
        if (r.kind != JOB_THUMB && g_active_jobs > 0) g_active_jobs--;
        g_st.job_busy = (g_active_jobs > 0);
        pthread_mutex_unlock(&g_jq_mtx);

        if (r.kind == JOB_THUMB) {
            if (r.gen == atomic_load(&g_nav_gen) && r.entry_idx >= 0 && r.entry_idx < g_st.nentries) {
                FmEntry *e = &g_st.entries[r.entry_idx];
                if (r.ok && r.thumb_px) {
                    free(e->thumb_px);
                    e->thumb_px = r.thumb_px;
                    e->thumb_w = r.thumb_w;
                    e->thumb_h = r.thumb_h;
                    e->thumb_stride = r.thumb_stride;
                    if (r.img_w > 0 && r.img_h > 0) {
                        e->img_w = r.img_w;
                        e->img_h = r.img_h;
                    }
                    r.thumb_px = NULL;
                } else {
                    e->thumb_failed = true;
                }
                g_dirty = true;
            }
            free(r.thumb_px);
        } else {
            if (r.msg[0]) set_status(r.msg, 4.5);
            need_reload = true;
        }
    }
    if (need_reload) reload_dir(true);
    queue_visible_thumbs();
}

/* Wayland data source (clipboard + outgoing drag) */
static void send_paths_to_fd(int fd, const char *mime, char **paths, int n, bool cut) {
    if (!paths || n <= 0) { close(fd); return; }
    char *payload = NULL;
    if (!strcmp(mime, "x-special/gnome-copied-files")) {
        payload = fs_build_uri_list((const char *const *)paths, n, cut ? "cut" : "copy");
    } else if (!strcmp(mime, "text/uri-list")) {
        payload = fs_build_uri_list((const char *const *)paths, n, NULL);
    } else {
        size_t cap = (size_t)n * 1100u + 16u;
        payload = malloc(cap);
        if (payload) {
            size_t off = 0;
            for (int i = 0; i < n; i++)
                off += (size_t)snprintf(payload + off, cap - off, "%s%s", paths[i], i + 1 < n ? "\n" : "");
        }
    }
    if (payload) {
        size_t len = strlen(payload), off = 0;
        while (off < len) {
            ssize_t w = write(fd, payload + off, len - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        free(payload);
    }
    close(fd);
}

static void clip_src_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void clip_src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
    (void)d; (void)s;
    send_paths_to_fd(fd, mime, g_clip_paths, g_clip_n, g_clip_is_cut);
}
static void clip_src_cancelled(void *d, struct wl_data_source *s) {
    (void)d;
    if (s == g_clip_src) {
        wl_data_source_destroy(g_clip_src);
        g_clip_src = NULL;
        free_str_list(g_clip_paths, g_clip_n);
        g_clip_paths = NULL;
        g_clip_n = 0;
        g_st.clip_count = 0;
        g_dirty = true;
    }
}
static void clip_src_dnd_drop(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void clip_src_dnd_fin(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void clip_src_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener g_clip_src_listener = {
    .target = clip_src_target,
    .send = clip_src_send,
    .cancelled = clip_src_cancelled,
    .dnd_drop_performed = clip_src_dnd_drop,
    .dnd_finished = clip_src_dnd_fin,
    .action = clip_src_action,
};

static void drag_src_target(void *d, struct wl_data_source *s, const char *m) { (void)d; (void)s; (void)m; }
static void drag_src_send(void *d, struct wl_data_source *s, const char *mime, int32_t fd) {
    (void)d; (void)s;
    send_paths_to_fd(fd, mime, g_drag_paths, g_drag_n, false);
}
static void drag_src_cancelled(void *d, struct wl_data_source *s) {
    (void)d;
    if (s == g_drag_src) {
        wl_data_source_destroy(g_drag_src);
        g_drag_src = NULL;
    }
    free_str_list(g_drag_paths, g_drag_n);
    g_drag_paths = NULL;
    g_drag_n = 0;
    g_st.dnd_active = false;
    g_st.dnd_hov_entry = -1;
    g_st.dnd_hov_place = -1;
    g_st.dnd_hov_dev = -1;
    g_st.dnd_hov_bm = -1;
    g_st.dnd_hov_bg = false;
    g_dirty = true;
}
static void drag_src_dnd_drop_performed(void *d, struct wl_data_source *s) { (void)d; (void)s; }
static void drag_src_dnd_finished(void *d, struct wl_data_source *s) {
    drag_src_cancelled(d, s);
}
static void drag_src_action(void *d, struct wl_data_source *s, uint32_t a) { (void)d; (void)s; (void)a; }
static const struct wl_data_source_listener g_drag_src_listener = {
    .target = drag_src_target,
    .send = drag_src_send,
    .cancelled = drag_src_cancelled,
    .dnd_drop_performed = drag_src_dnd_drop_performed,
    .dnd_finished = drag_src_dnd_finished,
    .action = drag_src_action,
};

static void set_clipboard_files(bool cut) {
    int n = 0;
    char **paths = dup_selected_paths(&n);
    if (!paths || n == 0) { set_status("Nothing selected", 2.0); return; }
    free_str_list(g_clip_paths, g_clip_n);
    g_clip_paths = paths;
    g_clip_n = n;
    g_clip_is_cut = cut;
    g_st.clip_count = n;
    g_st.clip_cut = cut;

    if (g_ddm && g_dd) {
        if (g_clip_src) wl_data_source_destroy(g_clip_src);
        g_clip_src = wl_data_device_manager_create_data_source(g_ddm);
        wl_data_source_add_listener(g_clip_src, &g_clip_src_listener, NULL);
        wl_data_source_offer(g_clip_src, "x-special/gnome-copied-files");
        wl_data_source_offer(g_clip_src, "text/uri-list");
        wl_data_source_offer(g_clip_src, "text/plain;charset=utf-8");
        wl_data_source_offer(g_clip_src, "text/plain");
        wl_data_device_set_selection(g_dd, g_clip_src, g_last_serial);
    }
    char msg[64];
    snprintf(msg, sizeof(msg), "%s %d item(s)", cut ? "Cut" : "Copied", n);
    set_status(msg, 2.5);
}

static void copy_path_to_clipboard(const char *path) {
    char *s = strdup(path);
    char **arr = s ? calloc(1, sizeof(char *)) : NULL;
    if (!arr) { free(s); return; }
    arr[0] = s;
    free_str_list(g_clip_paths, g_clip_n);
    g_clip_paths = arr;
    g_clip_n = 1;
    g_clip_is_cut = false;
    g_st.clip_count = 0;
    if (g_ddm && g_dd) {
        if (g_clip_src) wl_data_source_destroy(g_clip_src);
        g_clip_src = wl_data_device_manager_create_data_source(g_ddm);
        if (g_clip_src) {
            wl_data_source_add_listener(g_clip_src, &g_clip_src_listener, NULL);
            wl_data_source_offer(g_clip_src, "text/plain;charset=utf-8");
            wl_data_source_offer(g_clip_src, "text/plain");
            wl_data_device_set_selection(g_dd, g_clip_src, g_last_serial);
        }
    }
    set_status("Path copied", 2.0);
}

static int read_offer_to_paths(struct wl_data_offer *offer, const char *mime,
                               char out_paths[][1024], int max_paths, bool *out_cut) {
    int pfd[2];
    if (pipe(pfd) != 0) return 0;
    wl_data_offer_receive(offer, mime, pfd[1]);
    close(pfd[1]);
    wl_display_flush(g_dpy);

    char *buf = malloc(65536);
    if (!buf) { close(pfd[0]); return 0; }
    size_t len = 0;
    struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
    double deadline = now_sec() + 0.5;
    while (len < 65535 && now_sec() < deadline) {
        int r = poll(&pf, 1, 100);
        if (r <= 0) continue;
        ssize_t n = read(pfd[0], buf + len, 65535 - len);
        if (n <= 0) break;
        len += (size_t)n;
    }
    close(pfd[0]);
    buf[len] = 0;
    int cnt = fs_parse_uri_list(buf, len, out_paths, max_paths, out_cut);
    free(buf);
    return cnt;
}

static void submit_transfer(JobKind kind, char **paths, int npaths, const char *dst_dir, const char *label) {
    if (!paths || npaths <= 0 || !dst_dir || !dst_dir[0]) {
        free_str_list(paths, npaths);
        return;
    }
    FmJob j = {0};
    j.kind = kind;
    j.paths = paths;
    j.npaths = npaths;
    snprintf(j.dst_dir, sizeof(j.dst_dir), "%s", dst_dir);
    snprintf(g_st.job_label, sizeof(g_st.job_label), "%s", label);
    if (!enqueue_job(&j)) free_str_list(paths, npaths);
    g_dirty = true;
}

static void paste_files(void) {
    if (g_st.in_apps) return;
    if (g_clip_src && g_clip_paths && g_clip_n > 0) {
        char **dup = calloc((size_t)g_clip_n, sizeof(char *));
        if (!dup) return;
        int n = 0;
        for (int i = 0; i < g_clip_n; i++) {
            dup[n] = strdup(g_clip_paths[i]);
            if (!dup[n]) { free_str_list(dup, n); return; }
            n++;
        }
        bool cut = g_clip_is_cut;
        if (cut) {
            free_str_list(g_clip_paths, g_clip_n);
            g_clip_paths = NULL;
            g_clip_n = 0;
            g_clip_is_cut = false;
            g_st.clip_count = 0;
        }
        submit_transfer(cut ? JOB_MOVE : JOB_COPY, dup, n, g_st.cwd,
                        cut ? "Moving items..." : "Copying items...");
        return;
    }
    if (g_sel_offer && (g_sel_offer->has_gnome || g_sel_offer->has_uri)) {
        char (*tmp)[1024] = calloc(FM_MAX_SEL_PATHS, sizeof(*tmp));
        if (!tmp) return;
        bool cut = false;
        int n = read_offer_to_paths(g_sel_offer->offer,
                                    g_sel_offer->has_gnome ? "x-special/gnome-copied-files" : "text/uri-list",
                                    tmp, FM_MAX_SEL_PATHS, &cut);
        if (n > 0) {
            char **dup = calloc((size_t)n, sizeof(char *));
            if (dup) {
                int k = 0;
                for (int i = 0; i < n; i++) {
                    dup[k] = strdup(tmp[i]);
                    if (dup[k]) k++;
                }
                if (k > 0)
                    submit_transfer(cut ? JOB_MOVE : JOB_COPY, dup, k, g_st.cwd,
                                    cut ? "Moving items..." : "Copying items...");
                else
                    free(dup);
            }
        } else {
            set_status("Clipboard has no files", 2.0);
        }
        free(tmp);
    } else {
        set_status("Clipboard is empty", 2.0);
    }
}

/* Per-offer Wayland tracking: MIME events arrive between data_offer and enter/selection. */
static FmOffer *fm_offer_find(struct wl_data_offer *offer) {
    for (FmOffer *fo = g_offers; fo; fo = fo->next)
        if (fo->offer == offer) return fo;
    return NULL;
}

static void fm_offer_destroy(FmOffer *fo) {
    if (!fo) return;
    if (g_sel_offer == fo) g_sel_offer = NULL;
    if (g_dnd_offer == fo) g_dnd_offer = NULL;
    FmOffer **pp = &g_offers;
    while (*pp) {
        if (*pp == fo) { *pp = fo->next; break; }
        pp = &(*pp)->next;
    }
    if (fo->offer) wl_data_offer_destroy(fo->offer);
    free(fo);
}

/* Data offer & device listeners */
static void offer_offer(void *data, struct wl_data_offer *offer, const char *mime) {
    (void)offer;
    FmOffer *fo = (FmOffer *)data;
    if (!fo || !mime) return;
    if (!strcmp(mime, "x-special/gnome-copied-files")) fo->has_gnome = true;
    else if (!strcmp(mime, "text/uri-list")) fo->has_uri = true;
}
static void offer_source_actions(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static void offer_action(void *d, struct wl_data_offer *o, uint32_t a) { (void)d; (void)o; (void)a; }
static const struct wl_data_offer_listener g_offer_listener = {
    .offer = offer_offer,
    .source_actions = offer_source_actions,
    .action = offer_action,
};

static const FmHitBox *hit_test(double x, double y, bool skip_modal_bg) {
    for (int i = g_st.nhits - 1; i >= 0; i--) {
        const FmHitBox *hb = &g_st.hits[i];
        if (skip_modal_bg && hb->kind == HIT_MODAL_BG) continue;
        if (x >= hb->x && x <= hb->x + hb->w && y >= hb->y && y <= hb->y + hb->h)
            return hb;
    }
    return NULL;
}

static void update_dnd_target(double x, double y) {
    g_st.dnd_hov_entry = -1;
    g_st.dnd_hov_place = -1;
    g_st.dnd_hov_dev = -1;
    g_st.dnd_hov_bm = -1;
    g_st.dnd_hov_bg = false;
    const FmHitBox *hb = hit_test(x, y, true);
    if (!hb) {
        if (y >= g_st.view_top_y && x >= fm_sidebar_w(g_st.win_w) && !g_st.in_apps)
            g_st.dnd_hov_bg = true;
        g_dirty = true;
        return;
    }
    if (hb->kind == HIT_ENTRY && hb->arg >= 0 && hb->arg < g_st.nentries && g_st.entries[hb->arg].is_dir)
        g_st.dnd_hov_entry = hb->arg;
    else if (hb->kind == HIT_SB_PLACE && hb->arg != PLACE_APPS)
        g_st.dnd_hov_place = hb->arg;
    else if (hb->kind == HIT_SB_DEVICE)
        g_st.dnd_hov_dev = hb->arg;
    else if (hb->kind == HIT_SB_BOOKMARK)
        g_st.dnd_hov_bm = hb->arg;
    else if (y >= g_st.view_top_y && x >= fm_sidebar_w(g_st.win_w) && !g_st.in_apps)
        g_st.dnd_hov_bg = true;
    g_dirty = true;
}

static void resolve_dnd_dest(char *dst, size_t cap, bool *to_trash) {
    dst[0] = 0;
    *to_trash = false;
    if (g_st.dnd_hov_entry >= 0 && g_st.dnd_hov_entry < g_st.nentries && g_st.entries[g_st.dnd_hov_entry].is_dir) {
        snprintf(dst, cap, "%s", g_st.entries[g_st.dnd_hov_entry].full);
    } else if (g_st.dnd_hov_place == PLACE_HOME) {
        snprintf(dst, cap, "%s", g_st.home);
    } else if (g_st.dnd_hov_place == PLACE_DESKTOP) {
        snprintf(dst, cap, "%s/Desktop", g_st.home);
    } else if (g_st.dnd_hov_place == PLACE_COMPUTER) {
        snprintf(dst, cap, "/");
    } else if (g_st.dnd_hov_place == PLACE_TRASH) {
        *to_trash = true;
    } else if (g_st.dnd_hov_dev >= 0 && g_st.dnd_hov_dev < g_st.ndevs) {
        snprintf(dst, cap, "%s", g_st.devs[g_st.dnd_hov_dev].mount);
    } else if (g_st.dnd_hov_bm >= 0 && g_st.dnd_hov_bm < g_cfg.nbookmarks) {
        snprintf(dst, cap, "%s", g_cfg.bookmarks[g_st.dnd_hov_bm].path);
    } else if (g_st.dnd_hov_bg && !g_st.in_apps) {
        snprintf(dst, cap, "%s", g_st.cwd);
    }
}

static void dd_data_offer(void *d, struct wl_data_device *dd, struct wl_data_offer *offer) {
    (void)d; (void)dd;
    FmOffer *fo = calloc(1, sizeof(*fo));
    if (!fo) {
        wl_data_offer_destroy(offer);
        return;
    }
    fo->offer = offer;
    fo->next = g_offers;
    g_offers = fo;
    wl_data_offer_add_listener(offer, &g_offer_listener, fo);
}

static void dd_enter(void *d, struct wl_data_device *dd, uint32_t serial,
                     struct wl_surface *surf, wl_fixed_t x, wl_fixed_t y,
                     struct wl_data_offer *offer) {
    (void)d; (void)dd; (void)surf;
    FmOffer *fo = offer ? fm_offer_find(offer) : NULL;
    if (g_dnd_offer && g_dnd_offer != fo) fm_offer_destroy(g_dnd_offer);
    g_dnd_offer = fo;
    g_dnd_enter_serial = serial;
    g_dnd_x = wl_fixed_to_double(x) / fm_ui_scale();
    g_dnd_y = wl_fixed_to_double(y) / fm_ui_scale();
    g_st.dnd_active = true;
    g_st.dnd_external = (g_drag_src == NULL);
    update_dnd_target(g_dnd_x, g_dnd_y);
    if (fo) {
        const char *mime = fo->has_uri ? "text/uri-list"
                         : (fo->has_gnome ? "x-special/gnome-copied-files" : NULL);
        wl_data_offer_accept(fo->offer, serial, mime);
        wl_data_offer_set_actions(fo->offer,
            WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE,
            g_mod_ctrl ? WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY : WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);
    }
}

static void dd_leave(void *d, struct wl_data_device *dd) {
    (void)d; (void)dd;
    if (g_dnd_offer) fm_offer_destroy(g_dnd_offer);
    g_st.dnd_active = false;
    g_st.dnd_hov_entry = -1;
    g_st.dnd_hov_place = -1;
    g_st.dnd_hov_dev = -1;
    g_st.dnd_hov_bm = -1;
    g_st.dnd_hov_bg = false;
    g_dirty = true;
}

static void dd_motion(void *d, struct wl_data_device *dd, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)dd; (void)time;
    g_dnd_x = wl_fixed_to_double(x) / fm_ui_scale();
    g_dnd_y = wl_fixed_to_double(y) / fm_ui_scale();
    update_dnd_target(g_dnd_x, g_dnd_y);
    if (g_dnd_offer) {
        const char *mime = g_dnd_offer->has_uri ? "text/uri-list"
                         : (g_dnd_offer->has_gnome ? "x-special/gnome-copied-files" : NULL);
        wl_data_offer_accept(g_dnd_offer->offer, g_dnd_enter_serial, mime);
    }
}

static void dd_drop(void *d, struct wl_data_device *dd) {
    (void)d; (void)dd;
    char dst[1024];
    bool to_trash = false;
    resolve_dnd_dest(dst, sizeof(dst), &to_trash);

    if (g_drag_src && g_drag_paths && g_drag_n > 0) {
        /* Internal drag: handle directly without blocking on self pipe */
        char **dup = calloc((size_t)g_drag_n, sizeof(char *));
        int k = 0;
        if (dup) {
            for (int i = 0; i < g_drag_n; i++) {
                dup[k] = strdup(g_drag_paths[i]);
                if (dup[k]) k++;
            }
            if (k > 0 && to_trash) submit_transfer(JOB_TRASH, dup, k, g_st.cwd, "Moving to Trash...");
            else if (k > 0 && dst[0]) submit_transfer(g_mod_ctrl ? JOB_COPY : JOB_MOVE, dup, k, dst,
                                                      g_mod_ctrl ? "Copying dropped items..." : "Moving dropped items...");
            else free_str_list(dup, k);
        }
    } else if (g_dnd_offer && (g_dnd_offer->has_uri || g_dnd_offer->has_gnome) && (dst[0] || to_trash)) {
        char (*tmp)[1024] = calloc(FM_MAX_SEL_PATHS, sizeof(*tmp));
        if (tmp) {
            bool cut = false;
            int n = read_offer_to_paths(g_dnd_offer->offer,
                                        g_dnd_offer->has_uri ? "text/uri-list" : "x-special/gnome-copied-files",
                                        tmp, FM_MAX_SEL_PATHS, &cut);
            if (n > 0) {
                char **dup = calloc((size_t)n, sizeof(char *));
                if (dup) {
                    int k = 0;
                    for (int i = 0; i < n; i++) {
                        dup[k] = strdup(tmp[i]);
                        if (dup[k]) k++;
                    }
                    if (k > 0 && to_trash) submit_transfer(JOB_TRASH, dup, k, g_st.cwd, "Moving to Trash...");
                    else if (k > 0) submit_transfer(cut ? JOB_MOVE : JOB_COPY, dup, k, dst,
                                                    cut ? "Moving dropped items..." : "Copying dropped items...");
                    else free(dup);
                }
            }
            free(tmp);
        }
        wl_data_offer_finish(g_dnd_offer->offer);
    }

    if (g_dnd_offer) fm_offer_destroy(g_dnd_offer);
    g_st.dnd_active = false;
    g_st.dnd_hov_entry = -1;
    g_st.dnd_hov_place = -1;
    g_st.dnd_hov_dev = -1;
    g_st.dnd_hov_bm = -1;
    g_st.dnd_hov_bg = false;
    g_dirty = true;
}

static void dd_selection(void *d, struct wl_data_device *dd, struct wl_data_offer *offer) {
    (void)d; (void)dd;
    FmOffer *fo = offer ? fm_offer_find(offer) : NULL;
    if (g_sel_offer && g_sel_offer != fo) fm_offer_destroy(g_sel_offer);
    g_sel_offer = fo;
}

static const struct wl_data_device_listener g_dd_listener = {
    .data_offer = dd_data_offer,
    .enter = dd_enter,
    .leave = dd_leave,
    .motion = dd_motion,
    .drop = dd_drop,
    .selection = dd_selection,
};

static void shm_buf_release(void *data, struct wl_buffer *buf) {
    (void)buf;
    ShmBuf *b = (ShmBuf *)data;
    if (b) b->busy = false;
}
static const struct wl_buffer_listener g_shm_buf_listener = {
    .release = shm_buf_release,
};

/* SHM helpers */
static int create_shm_fd(size_t size) {
    int fd = memfd_create("fioren-fm-shm", MFD_CLOEXEC);
    if (fd < 0) return -1;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return -1; }
    return fd;
}

static void shm_destroy(ShmBuf *b) {
    if (b->buf) wl_buffer_destroy(b->buf);
    if (b->data && b->size) munmap(b->data, b->size);
    memset(b, 0, sizeof(*b));
}

static bool shm_ensure(ShmBuf *b, int w, int h) {
    if (w <= 0 || h <= 0) return false;
    if (b->buf && b->w == w && b->h == h) return true;
    uint64_t sz64 = (uint64_t)w * (uint64_t)h * 4u;
    if (sz64 == 0 || sz64 > (uint64_t)INT32_MAX) return false;
    shm_destroy(b);
    int stride = w * 4;
    size_t sz = (size_t)sz64;
    int fd = create_shm_fd(sz);
    if (fd < 0) return false;
    void *data = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)sz);
    close(fd);
    if (!pool) { munmap(data, sz); return false; }
    b->buf = wl_shm_pool_create_buffer(pool, 0, w, h, stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    if (!b->buf) { munmap(data, sz); return false; }
    wl_buffer_add_listener(b->buf, &g_shm_buf_listener, b);
    b->data = data;
    b->size = sz;
    b->w = w;
    b->h = h;
    b->busy = false;
    return true;
}

static double current_scale(void) {
    if (g_frac_scale > 0.0) return g_frac_scale;
    return g_output_scale > 0 ? (double)g_output_scale : 1.0;
}

static void render_frame(void) {
    if (!g_configured || !g_surf || !g_shm || g_surf_w <= 0 || g_surf_h <= 0) return;
    sync_ui_size();
    double sc = current_scale();
    int bw, bh, int_sc = 1;
    if (g_viewport) {
        bw = (int)lround(g_surf_w * sc);
        bh = (int)lround(g_surf_h * sc);
    } else {
        int_sc = (int)lround(sc);
        if (int_sc < 1) int_sc = 1;
        bw = g_surf_w * int_sc;
        bh = g_surf_h * int_sc;
    }
    if (bw < 1) bw = 1;
    if (bh < 1) bh = 1;

    int pick = !g_bufs[g_cur_buf].busy ? g_cur_buf : (!g_bufs[g_cur_buf ^ 1].busy ? (g_cur_buf ^ 1) : -1);
    if (pick < 0) return; /* wait for compositor buffer release before overwriting */
    ShmBuf *b = &g_bufs[pick];
    g_cur_buf = pick ^ 1;
    if (!shm_ensure(b, bw, bh)) return;

    cairo_surface_t *cs = cairo_image_surface_create_for_data(
        b->data, CAIRO_FORMAT_ARGB32, bw, bh, bw * 4);
    cairo_t *cr = cairo_create(cs);
    cairo_scale(cr, (double)bw / (double)g_st.win_w, (double)bh / (double)g_st.win_h);
    fm_render(cr, &g_st, now_sec());
    cairo_destroy(cr);
    cairo_surface_destroy(cs);

    if (g_viewport) {
        wl_surface_set_buffer_scale(g_surf, 1);
        wp_viewport_set_destination(g_viewport, g_surf_w, g_surf_h);
    } else {
        wl_surface_set_buffer_scale(g_surf, int_sc);
    }
    b->busy = true;
    wl_surface_attach(g_surf, b->buf, 0, 0);
    wl_surface_damage_buffer(g_surf, 0, 0, bw, bh);
    wl_surface_commit(g_surf);
    g_dirty = false;
}

static void start_outgoing_drag(void) {
    if (!g_ddm || !g_dd || !g_comp || g_st.in_apps) return;
    int n = 0;
    char **paths = dup_selected_paths(&n);
    if (!paths || n == 0) return;

    if (g_drag_src) wl_data_source_destroy(g_drag_src);
    free_str_list(g_drag_paths, g_drag_n);
    g_drag_paths = paths;
    g_drag_n = n;

    g_drag_src = wl_data_device_manager_create_data_source(g_ddm);
    wl_data_source_add_listener(g_drag_src, &g_drag_src_listener, NULL);
    wl_data_source_offer(g_drag_src, "text/uri-list");
    wl_data_source_offer(g_drag_src, "x-special/gnome-copied-files");
    wl_data_source_offer(g_drag_src, "text/plain;charset=utf-8");
    wl_data_source_offer(g_drag_src, "text/plain");
    wl_data_source_set_actions(g_drag_src,
        WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY | WL_DATA_DEVICE_MANAGER_DND_ACTION_MOVE);

    /* Render translucent drag icon */
    if (!g_drag_surf) g_drag_surf = wl_compositor_create_surface(g_comp);
    int dw = 200, dh = 44;
    if (shm_ensure(&g_drag_shm, dw, dh)) {
        bool is_dir = false;
        const char *lbl = fs_basename_ptr(paths[0]);
        struct stat st;
        if (stat(paths[0], &st) == 0) is_dir = S_ISDIR(st.st_mode);
        cairo_surface_t *cs = cairo_image_surface_create_for_data(
            g_drag_shm.data, CAIRO_FORMAT_ARGB32, dw, dh, dw * 4);
        cairo_t *cr = cairo_create(cs);
        fm_render_drag_icon(cr, dw, dh, n, is_dir, lbl, &g_cfg.pal);
        cairo_destroy(cr);
        cairo_surface_destroy(cs);
        wl_surface_attach(g_drag_surf, g_drag_shm.buf, 0, 0);
        wl_surface_damage_buffer(g_drag_surf, 0, 0, dw, dh);
        wl_surface_commit(g_drag_surf);
    }

    g_st.dnd_active = true;
    g_st.dnd_external = false;
    g_st.dnd_count = n;
    wl_data_device_start_drag(g_dd, g_drag_src, g_surf, g_drag_surf, g_last_serial);
    wl_display_flush(g_dpy);
}

/* Modal helpers */
static void open_prompt_modal(FmModalKind kind, const char *title, const char *msg, const char *init) {
    g_st.ctx_open = false;
    g_st.modal = kind;
    g_st.modal_btn_focus = 0;
    snprintf(g_st.modal_title, sizeof(g_st.modal_title), "%s", title);
    snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "%s", msg ? msg : "");
    snprintf(g_st.modal_input, sizeof(g_st.modal_input), "%s", init ? init : "");
    g_st.modal_cur = (int)strlen(g_st.modal_input);
    g_st.blink_t0 = now_sec();
    g_st.blink_on = true;
    g_dirty = true;
}

static void open_compress_img_modal(void) {
    free_str_list(g_pending_paths, g_pending_npaths);
    g_pending_paths = NULL;
    g_pending_npaths = 0;

    int cap = g_st.nentries;
    char **imgs = calloc((size_t)(cap > 0 ? cap : 1), sizeof(char *));
    if (!imgs) return;
    int k = 0;
    for (int i = 0; i < g_st.nentries; i++) {
        if (g_st.entries[i].selected && !g_st.entries[i].is_dir && fs_is_stbi_image(g_st.entries[i].name)) {
            char *s = strdup(g_st.entries[i].full);
            if (s) imgs[k++] = s;
        }
    }
    if (k == 0) { free(imgs); set_status("No image selected", 2.5); return; }
    g_pending_paths = imgs;
    g_pending_npaths = k;
    g_st.ctx_open = false;
    g_st.modal = MODAL_COMPRESS_IMG;
    g_st.modal_img_fmt = FIOREN_HAVE_JPEG ? IMG_FMT_JPEG : IMG_FMT_PNG;
    g_st.modal_img_qual = g_cfg.jpeg_quality;
    g_st.modal_img_max = 1280;
    snprintf(g_st.modal_title, sizeof(g_st.modal_title), "Compress Image");
    if (k == 1)
        snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "Output: *_compressed.%s (original kept)",
                 g_st.modal_img_fmt == 0 ? "jpg" : "png");
    else
        snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "Batch: %d images -> *_compressed.%s",
                 k, g_st.modal_img_fmt == 0 ? "jpg" : "png");
    g_dirty = true;
}

static void open_confirm_delete(bool perm) {
    if (g_st.in_apps) return;
    int n = 0;
    char **paths = dup_selected_paths(&n);
    if (!paths || n == 0) return;
    free_str_list(g_pending_paths, g_pending_npaths);
    g_pending_paths = paths;
    g_pending_npaths = n;
    g_st.ctx_open = false;
    g_st.modal = MODAL_CONFIRM_DEL;
    g_st.modal_del_perm = perm;
    g_st.modal_btn_focus = 0;
    snprintf(g_st.modal_title, sizeof(g_st.modal_title), "%s", perm ? "Delete Permanently" : "Move to Trash");
    if (n == 1)
        snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "%s \"%s\"?",
                 perm ? "Permanently delete" : "Move to Trash", fs_basename_ptr(paths[0]));
    else
        snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "%s %d selected item(s)?",
                 perm ? "Permanently delete" : "Move to Trash", n);
    g_dirty = true;
}

static void open_props_modal(int idx) {
    g_st.ctx_open = false;
    g_st.modal = MODAL_PROPS;
    g_st.modal_props_idx = idx;
    g_st.modal_props_dims[0] = 0;
    snprintf(g_st.modal_title, sizeof(g_st.modal_title), "Properties");
    if (idx >= 0 && idx < g_st.nentries) {
        FmEntry *e = &g_st.entries[idx];
        if (!e->is_dir && fs_is_stbi_image(e->name)) {
            int w = e->img_w, h = e->img_h, c = 0;
            if (w <= 0) stbi_info(e->full, &w, &h, &c);
            if (w > 0 && h > 0) snprintf(g_st.modal_props_dims, sizeof(g_st.modal_props_dims), "%dx%d", w, h);
        }
    }
    g_dirty = true;
}

static bool is_valid_entry_name(const char *s) {
    if (!s || !s[0] || !strcmp(s, ".") || !strcmp(s, "..")) return false;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c == '/' || c < 0x20) return false;
    }
    return true;
}

static void confirm_modal(void) {
    FmModalKind m = g_st.modal;
    g_st.modal = MODAL_NONE;
    if (m == MODAL_PROMPT_MKDIR) {
        if (!is_valid_entry_name(g_st.modal_input)) {
            set_status("Invalid folder name", 3.0);
        } else {
            char dst[1024];
            fs_join_path(g_st.cwd, g_st.modal_input, dst, sizeof(dst));
            if (mkdir(dst, 0755) == 0) { set_status("Folder created", 2.0); reload_dir(false); }
            else set_status(strerror(errno), 3.0);
        }
    } else if (m == MODAL_PROMPT_NEWFILE) {
        if (!is_valid_entry_name(g_st.modal_input)) {
            set_status("Invalid file name", 3.0);
        } else {
            char dst[1024];
            fs_join_path(g_st.cwd, g_st.modal_input, dst, sizeof(dst));
            int fd = open(dst, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
            if (fd >= 0) { close(fd); set_status("File created", 2.0); reload_dir(false); }
            else set_status(strerror(errno), 3.0);
        }
    } else if (m == MODAL_PROMPT_RENAME) {
        if (!is_valid_entry_name(g_st.modal_input) || !g_rename_target[0]) {
            set_status("Invalid name", 3.0);
        } else {
            char dir[1024], dst[1024];
            fs_parent_dir(g_rename_target, dir, sizeof(dir));
            fs_join_path(dir, g_st.modal_input, dst, sizeof(dst));
            struct stat st;
            if (strcmp(g_rename_target, dst) != 0 && lstat(dst, &st) == 0) {
                set_status("Target name already exists", 3.0);
            } else if (rename(g_rename_target, dst) == 0) {
                set_status("Renamed", 2.0);
                reload_dir(false);
            } else {
                set_status(strerror(errno), 3.0);
            }
        }
    } else if (m == MODAL_PROMPT_ZIP || m == MODAL_PROMPT_TAR) {
        if (is_valid_entry_name(g_st.modal_input) && g_pending_paths && g_pending_npaths > 0) {
            char name[576], outp[1024];
            snprintf(name, sizeof(name), "%s", g_st.modal_input);
            if (m == MODAL_PROMPT_ZIP && !fs_is_zip(name))
                snprintf(name, sizeof(name), "%s.zip", g_st.modal_input);
            if (m == MODAL_PROMPT_TAR && !fs_is_tar_archive(name))
                snprintf(name, sizeof(name), "%s.tar.gz", g_st.modal_input);
            fs_unique_path(g_st.cwd, name, outp, sizeof(outp));
            bool self_nested = false;
            for (int i = 0; i < g_pending_npaths; i++) {
                if (fs_is_same_or_subpath(g_pending_paths[i], outp)) { self_nested = true; break; }
            }
            if (self_nested) {
                free_str_list(g_pending_paths, g_pending_npaths);
                g_pending_paths = NULL;
                g_pending_npaths = 0;
                set_status("Cannot create archive inside selected folder", 3.0);
            } else {
                FmJob j = {0};
                j.kind = (m == MODAL_PROMPT_ZIP) ? JOB_ZIP : JOB_TAR;
                j.paths = g_pending_paths;
                j.npaths = g_pending_npaths;
                g_pending_paths = NULL;
                g_pending_npaths = 0;
                snprintf(j.out_path, sizeof(j.out_path), "%s", outp);
                snprintf(j.base_dir, sizeof(j.base_dir), "%s", g_st.cwd);
                snprintf(g_st.job_label, sizeof(g_st.job_label),
                         m == MODAL_PROMPT_ZIP ? "Creating ZIP..." : "Creating tar.gz...");
                if (!enqueue_job(&j)) free_job(&j);
            }
        } else {
            if (!is_valid_entry_name(g_st.modal_input)) set_status("Invalid archive name", 3.0);
            free_str_list(g_pending_paths, g_pending_npaths);
            g_pending_paths = NULL;
            g_pending_npaths = 0;
        }
    } else if (m == MODAL_COMPRESS_IMG) {
        if (g_pending_paths && g_pending_npaths > 0) {
            FmJob j = {0};
            j.kind = JOB_IMG_COMPRESS;
            j.paths = g_pending_paths;
            j.npaths = g_pending_npaths;
            j.img_fmt = g_st.modal_img_fmt;
            j.img_qual = g_st.modal_img_qual;
            j.img_max = g_st.modal_img_max;
            g_pending_paths = NULL;
            g_pending_npaths = 0;
            snprintf(g_st.job_label, sizeof(g_st.job_label), "Compressing image(s)...");
            if (!enqueue_job(&j)) free_job(&j);
        }
    } else if (m == MODAL_CONFIRM_DEL) {
        if (g_pending_paths && g_pending_npaths > 0) {
            char **p = g_pending_paths;
            int n = g_pending_npaths;
            g_pending_paths = NULL;
            g_pending_npaths = 0;
            submit_transfer(g_st.modal_del_perm ? JOB_DELETE : JOB_TRASH, p, n, g_st.cwd,
                            g_st.modal_del_perm ? "Deleting..." : "Moving to Trash...");
        }
    }
    g_dirty = true;
}

static void add_ctx(FmCtxAction act, const char *icon, const char *label, const char *key, bool sep) {
    if (g_st.nctx >= FM_MAX_CTX) return;
    FmCtxItem *it = &g_st.ctx_items[g_st.nctx++];
    it->act = act;
    it->icon = icon;
    snprintf(it->label, sizeof(it->label), "%s", label);
    it->key = key;
    it->sep_before = sep;
}

static void open_entry_ctx_menu(double x, double y, int entry_idx) {
    g_st.nctx = 0;
    g_st.ctx_x = x;
    g_st.ctx_y = y;
    g_st.ctx_hov = -1;
    if (entry_idx >= 0 && entry_idx < g_st.nentries) {
        if (!g_st.entries[entry_idx].selected) {
            clear_selection();
            g_st.entries[entry_idx].selected = true;
            g_st.focus_idx = entry_idx;
            g_st.anchor_idx = entry_idx;
        }
        int sel = count_selected();
        int n_img = 0, n_arc = 0;
        for (int i = 0; i < g_st.nentries; i++) {
            if (!g_st.entries[i].selected) continue;
            if (!g_st.entries[i].is_dir && fs_is_stbi_image(g_st.entries[i].name)) n_img++;
            if (!g_st.entries[i].is_dir && (fs_is_zip(g_st.entries[i].name) || fs_is_tar_archive(g_st.entries[i].name))) n_arc++;
        }
        const FmEntry *e = &g_st.entries[entry_idx];
        add_ctx(CTX_OPEN, "\uf07c", "Open", "Enter", false);
        if (e->is_dir && sel == 1)
            add_ctx(CTX_TERM, "\uf120", "Open in Terminal", "F4", false);
        if (!g_st.in_apps) {
            if (n_img > 0) {
                char lb[48];
                if (n_img == 1) snprintf(lb, sizeof(lb), "Compress Image...");
                else snprintf(lb, sizeof(lb), "Compress %d Images...", n_img);
                add_ctx(CTX_COMPRESS_IMG, "\uf03e", lb, "", true);
            }
            if (n_arc > 0) {
                add_ctx(CTX_EXTRACT_HERE, "\uf1c6", "Extract Here", "", n_img == 0);
                add_ctx(CTX_EXTRACT_DIR, "\uf07c", "Extract to Folder", "", false);
            }
            add_ctx(CTX_ZIP, "\uf1c6", sel > 1 ? "Compress to ZIP..." : "Create ZIP...", "", true);
            add_ctx(CTX_TAR_GZ, "\uf1c6", "Create tar.gz...", "", false);
            add_ctx(CTX_COPY, "\uf0c5", "Copy", "Ctrl+C", true);
            add_ctx(CTX_CUT, "\uf0c4", "Cut", "Ctrl+X", false);
            add_ctx(CTX_COPY_PATH, "\uf0ea", "Copy Path", "", false);
            if (sel == 1) add_ctx(CTX_RENAME, "\uf040", "Rename", "F2", true);
            add_ctx(CTX_TRASH, "\uf1f8", "Move to Trash", "Del", sel != 1);
            add_ctx(CTX_DELETE, "\uf00d", "Delete Permanently", "Shift+Del", false);
            add_ctx(CTX_PROPS, "\uf05a", "Properties", "", true);
        }
    } else {
        if (!g_st.in_apps) {
            add_ctx(CTX_NEW_DIR, "\U000f0257", "New Folder", "Ctrl+N", false);
            add_ctx(CTX_NEW_FILE, "\uf15b", "New File", "Ctrl+Shift+N", false);
            add_ctx(CTX_PASTE, "\uf0ea", "Paste", "Ctrl+V", true);
            add_ctx(CTX_TERM, "\uf120", "Open in Terminal", "F4", false);
            add_ctx(CTX_SELECT_ALL, "\uf00a", "Select All", "Ctrl+A", true);
            add_ctx(CTX_TOGGLE_HIDDEN, g_st.show_hidden ? "\uf06e" : "\uf070", "Show Hidden", "Ctrl+H", false);
            if (g_st.in_trash) add_ctx(CTX_EMPTY_TRASH, "\uf1f8", "Empty Trash", "", true);
            add_ctx(CTX_PROPS, "\uf05a", "Properties", "", true);
        }
    }
    g_st.ctx_open = (g_st.nctx > 0);
    g_dirty = true;
}

static void open_overflow_menu(void) {
    g_st.nctx = 0;
    g_st.ctx_x = g_st.win_w - 236.0;
    g_st.ctx_y = 44.0;
    g_st.ctx_hov = -1;
    if (!g_st.in_apps) {
        add_ctx(CTX_NEW_DIR, "\U000f0257", "New Folder", "Ctrl+N", false);
        add_ctx(CTX_NEW_FILE, "\uf15b", "New File", "Ctrl+Shift+N", false);
        add_ctx(CTX_TERM, "\uf120", "Open in Terminal", "F4", false);
    }
    add_ctx(CTX_FILTER, "\uf002", "Filter / Search", "Ctrl+F", true);
    add_ctx(CTX_TOGGLE_HIDDEN, g_st.show_hidden ? "\uf00c" : " ", "Show Hidden", "Ctrl+H", false);
    add_ctx(CTX_SORT_NAME, g_st.sort_col == SORT_NAME ? "\uf00c" : " ", "Sort: Name", "", true);
    add_ctx(CTX_SORT_SIZE, g_st.sort_col == SORT_SIZE ? "\uf00c" : " ", "Sort: Size", "", false);
    add_ctx(CTX_SORT_TYPE, g_st.sort_col == SORT_TYPE ? "\uf00c" : " ", "Sort: Type", "", false);
    add_ctx(CTX_SORT_MTIME, g_st.sort_col == SORT_MTIME ? "\uf00c" : " ", "Sort: Modified", "", false);
    add_ctx(CTX_SORT_ASC, g_st.sort_asc ? "\uf062" : "\uf063", "Toggle Sort Order", "", false);
    add_ctx(CTX_FOLDERS_FIRST, g_st.folders_first ? "\uf00c" : " ", "Folders First", "", false);
    if (g_st.in_trash) add_ctx(CTX_EMPTY_TRASH, "\uf1f8", "Empty Trash", "", true);
    add_ctx(CTX_QUIT, "\uf011", "Quit", "Ctrl+Q", true);
    g_st.ctx_open = true;
    g_dirty = true;
}

static void picker_write_and_quit(const char *const *paths, int n) {
    FILE *f = stdout;
    if (g_st.pick_out[0]) {
        f = fopen(g_st.pick_out, "w");
        if (!f) { set_status("Cannot write output file", 3.0); return; }
    }
    for (int i = 0; i < n; i++)
        fprintf(f, "%s\n", paths[i]);
    fflush(f);
    if (g_st.pick_out[0]) fclose(f);
    g_exit_code = 0;
    g_running = 0;
}

static void picker_confirm(void) {
    if (g_st.pick_mode == 4) {
        char nm[256];
        snprintf(nm, sizeof(nm), "%s", g_st.pick_name);
        size_t nl = strlen(nm);
        while (nl > 0 && (nm[nl - 1] == ' ' || nm[nl - 1] == '\n' || nm[nl - 1] == '\r')) nm[--nl] = 0;
        if (!nm[0]) { set_status("Enter a file name", 2.5); g_st.pick_name_focus = true; g_dirty = true; return; }
        char full[1024];
        if (nm[0] == '/') snprintf(full, sizeof(full), "%s", nm);
        else fs_join_path(g_st.cwd, nm, full, sizeof(full));
        const char *one[1] = { full };
        picker_write_and_quit(one, 1);
        return;
    }
    if (g_st.pick_mode == 3) {
        const char *pick = g_st.cwd;
        int dsel = 0;
        for (int i = 0; i < g_st.nentries; i++) {
            if (g_st.entries[i].selected && g_st.entries[i].is_dir) {
                pick = g_st.entries[i].full;
                dsel++;
            }
        }
        if (dsel != 1) pick = g_st.cwd;
        const char *one[1] = { pick };
        picker_write_and_quit(one, 1);
        return;
    }
    const char *sel[FM_MAX_SEL_PATHS];
    int nsel = 0;
    for (int i = 0; i < g_st.nentries && nsel < FM_MAX_SEL_PATHS; i++) {
        if (g_st.entries[i].selected && !g_st.entries[i].is_dir)
            sel[nsel++] = g_st.entries[i].full;
    }
    if (nsel == 0 && g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries) {
        FmEntry *fe = &g_st.entries[g_st.focus_idx];
        if (fe->is_dir) { navigate_to(fe->full, true, false); return; }
        sel[nsel++] = fe->full;
    }
    if (nsel == 0) { set_status("Select a file first", 2.5); return; }
    if (g_st.pick_mode == 1) nsel = 1;
    picker_write_and_quit(sel, nsel);
}

static void activate_entry(int idx) {
    if (idx < 0 || idx >= g_st.nentries) {
        if (g_st.pick_mode) picker_confirm();
        return;
    }
    FmEntry *e = &g_st.entries[idx];
    if (g_st.pick_mode) {
        if (e->is_dir) { navigate_to(e->full, true, false); return; }
        if (g_st.pick_mode == 3) return;
        if (g_st.pick_mode == 4) {
            snprintf(g_st.pick_name, sizeof(g_st.pick_name), "%s", e->name);
            picker_confirm();
            return;
        }
        if (!e->selected) { clear_selection(); e->selected = true; }
        picker_confirm();
        return;
    }
    if (e->is_desktop) {
        fs_spawn_desktop_exec(e->exec_cmd, g_st.home);
        set_status("Launched app", 2.0);
    } else if (e->is_dir) {
        navigate_to(e->full, true, false);
    } else {
        fs_open_default(e->full);
    }
}

static void exec_ctx_action(FmCtxAction act) {
    g_st.ctx_open = false;
    switch (act) {
    case CTX_OPEN:
        activate_entry(g_st.focus_idx);
        break;
    case CTX_TERM:
        if (g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries && g_st.entries[g_st.focus_idx].is_dir)
            fs_open_terminal(g_st.entries[g_st.focus_idx].full, g_cfg.terminal);
        else
            fs_open_terminal(g_st.cwd, g_cfg.terminal);
        break;
    case CTX_NEW_DIR:
        if (!g_st.in_apps)
            open_prompt_modal(MODAL_PROMPT_MKDIR, "New Folder", "Folder name:", "New Folder");
        break;
    case CTX_NEW_FILE:
        if (!g_st.in_apps)
            open_prompt_modal(MODAL_PROMPT_NEWFILE, "New File", "File name:", "untitled.txt");
        break;
    case CTX_RENAME:
        if (!g_st.in_apps && g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries) {
            snprintf(g_rename_target, sizeof(g_rename_target), "%s", g_st.entries[g_st.focus_idx].full);
            open_prompt_modal(MODAL_PROMPT_RENAME, "Rename", "New name:", g_st.entries[g_st.focus_idx].name);
        }
        break;
    case CTX_COPY: set_clipboard_files(false); break;
    case CTX_CUT: set_clipboard_files(true); break;
    case CTX_PASTE: paste_files(); break;
    case CTX_COPY_PATH:
        if (g_st.focus_idx >= 0 && g_st.focus_idx < g_st.nentries)
            copy_path_to_clipboard(g_st.entries[g_st.focus_idx].full);
        else
            copy_path_to_clipboard(g_st.cwd);
        break;
    case CTX_COMPRESS_IMG: open_compress_img_modal(); break;
    case CTX_ZIP:
    case CTX_TAR_GZ: {
        int n = 0;
        char **paths = dup_selected_paths(&n);
        if (!paths || n == 0) break;
        free_str_list(g_pending_paths, g_pending_npaths);
        g_pending_paths = paths;
        g_pending_npaths = n;
        char def[256];
        if (n == 1) snprintf(def, sizeof(def), "%s%s", fs_basename_ptr(paths[0]), act == CTX_ZIP ? ".zip" : ".tar.gz");
        else snprintf(def, sizeof(def), "archive%s", act == CTX_ZIP ? ".zip" : ".tar.gz");
        open_prompt_modal(act == CTX_ZIP ? MODAL_PROMPT_ZIP : MODAL_PROMPT_TAR,
                          act == CTX_ZIP ? "Create ZIP Archive" : "Create tar.gz Archive",
                          "Archive name:", def);
        break;
    }
    case CTX_EXTRACT_HERE:
    case CTX_EXTRACT_DIR: {
        int n = 0;
        char **paths = calloc((size_t)(g_st.nentries > 0 ? g_st.nentries : 1), sizeof(char *));
        if (!paths) break;
        for (int i = 0; i < g_st.nentries; i++) {
            if (g_st.entries[i].selected && (fs_is_zip(g_st.entries[i].name) || fs_is_tar_archive(g_st.entries[i].name))) {
                char *s = strdup(g_st.entries[i].full);
                if (s) paths[n++] = s;
            }
        }
        if (n > 0) {
            FmJob j = {0};
            j.kind = JOB_EXTRACT;
            j.paths = paths;
            j.npaths = n;
            j.extract_to_dir = (act == CTX_EXTRACT_DIR);
            snprintf(j.dst_dir, sizeof(j.dst_dir), "%s", g_st.cwd);
            snprintf(g_st.job_label, sizeof(g_st.job_label), "Extracting archive...");
            if (!enqueue_job(&j)) free_job(&j);
        } else {
            free(paths);
        }
        break;
    }
    case CTX_TRASH:
        if (g_cfg.use_trash) {
            if (g_cfg.confirm_delete) open_confirm_delete(false);
            else {
                int n = 0;
                char **p = dup_selected_paths(&n);
                if (p && n > 0) submit_transfer(JOB_TRASH, p, n, g_st.cwd, "Moving to Trash...");
            }
        } else {
            open_confirm_delete(true);
        }
        break;
    case CTX_DELETE:
        open_confirm_delete(true);
        break;
    case CTX_EMPTY_TRASH: {
        FmJob j = {0};
        j.kind = JOB_EMPTY_TRASH;
        snprintf(g_st.job_label, sizeof(g_st.job_label), "Emptying Trash...");
        enqueue_job(&j);
        break;
    }
    case CTX_SELECT_ALL:
        for (int i = 0; i < g_st.nentries; i++) g_st.entries[i].selected = true;
        break;
    case CTX_TOGGLE_HIDDEN:
        g_st.show_hidden = !g_st.show_hidden;
        reload_dir(true);
        break;
    case CTX_FILTER:
        g_st.filter_open = true;
        g_st.path_editing = false;
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        break;
    case CTX_SORT_NAME: g_st.sort_col = SORT_NAME; resort_entries(); break;
    case CTX_SORT_SIZE: g_st.sort_col = SORT_SIZE; resort_entries(); break;
    case CTX_SORT_TYPE: g_st.sort_col = SORT_TYPE; resort_entries(); break;
    case CTX_SORT_MTIME: g_st.sort_col = SORT_MTIME; resort_entries(); break;
    case CTX_SORT_ASC: g_st.sort_asc = !g_st.sort_asc; resort_entries(); break;
    case CTX_FOLDERS_FIRST: g_st.folders_first = !g_st.folders_first; resort_entries(); break;
    case CTX_PROPS: open_props_modal(g_st.focus_idx); break;
    case CTX_QUIT: g_running = 0; break;
    default: break;
    }
    g_dirty = true;
}

/* Pointer listener */
static void ptr_enter(void *d, struct wl_pointer *p, uint32_t serial,
                      struct wl_surface *s, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)s;
    g_enter_serial = serial;
    g_last_serial = serial;
    g_px = wl_fixed_to_double(x) / fm_ui_scale();
    g_py = wl_fixed_to_double(y) / fm_ui_scale();
}
static void ptr_leave(void *d, struct wl_pointer *p, uint32_t serial, struct wl_surface *s) {
    (void)d; (void)p; (void)serial; (void)s;
    g_st.hov_idx = -1;
    g_st.hov_kind = HIT_NONE;
    g_st.ctx_hov = -1;
    g_dirty = true;
}
static void ptr_motion(void *d, struct wl_pointer *p, uint32_t time, wl_fixed_t x, wl_fixed_t y) {
    (void)d; (void)p; (void)time;
    g_px = wl_fixed_to_double(x) / fm_ui_scale();
    g_py = wl_fixed_to_double(y) / fm_ui_scale();

    if (g_st.scroll_dragging) {
        double max_sc = fmax(0.0, g_st.content_h - g_st.view_h);
        double tr_y = g_st.view_top_y + (g_st.view_mode == VIEW_DETAIL ? 30.0 : 4.0);
        double tr_h = g_st.view_h - (g_st.view_mode == VIEW_DETAIL ? 34.0 : 8.0);
        double th = tr_h * fmax(0.08, fmin(1.0, g_st.view_h / g_st.content_h));
        double denom = fmax(1.0, tr_h - th);
        double f = (g_py - g_st.scroll_drag_off - tr_y) / denom;
        g_st.scroll_y = fmax(0.0, fmin(max_sc, f * max_sc));
        g_dirty = true;
        return;
    }

    if (g_btn_down && g_st.modal == MODAL_NONE && !g_st.ctx_open) {
        double dist = hypot(g_px - g_down_x, g_py - g_down_y);
        if (g_down_entry >= 0 && dist > FM_DRAG_THRESH && !g_st.rb_active) {
            g_btn_down = false;
            start_outgoing_drag();
            return;
        }
        if (g_st.rb_active) {
            g_st.rb_x1 = g_px;
            g_st.rb_y1 = g_py;
            double rx0 = fmin(g_st.rb_x0, g_st.rb_x1), rx1 = fmax(g_st.rb_x0, g_st.rb_x1);
            double ry0 = fmin(g_st.rb_y0, g_st.rb_y1), ry1 = fmax(g_st.rb_y0, g_st.rb_y1);
            if (!g_mod_ctrl) clear_selection();
            for (int i = 0; i < g_st.nhits; i++) {
                FmHitBox *hb = &g_st.hits[i];
                if (hb->kind != HIT_ENTRY) continue;
                bool inter = !(hb->x + hb->w < rx0 || hb->x > rx1 || hb->y + hb->h < ry0 || hb->y > ry1);
                if (inter && hb->arg >= 0 && hb->arg < g_st.nentries)
                    g_st.entries[hb->arg].selected = true;
            }
            g_dirty = true;
            return;
        }
    }

    const FmHitBox *hb = hit_test(g_px, g_py, false);
    FmHitKind nk = hb ? hb->kind : HIT_NONE;
    int na = hb ? hb->arg : -1;
    int n_hov = (nk == HIT_ENTRY) ? na : -1;
    int n_ctx = (nk == HIT_CTX_ITEM) ? na : -1;
    if (nk != g_st.hov_kind || na != g_st.hov_arg || n_hov != g_st.hov_idx || n_ctx != g_st.ctx_hov) {
        g_st.hov_kind = nk;
        g_st.hov_arg = na;
        g_st.hov_idx = n_hov;
        g_st.ctx_hov = n_ctx;
        g_dirty = true;
    }
}

static void ptr_button(void *d, struct wl_pointer *p, uint32_t serial,
                       uint32_t time, uint32_t button, uint32_t state) {
    (void)d; (void)p; (void)time;
    g_last_serial = serial;

    if (state == WL_POINTER_BUTTON_STATE_RELEASED) {
        g_btn_down = false;
        g_down_entry = -1;
        g_st.scroll_dragging = false;
        if (g_st.rb_active) {
            g_st.rb_active = false;
            g_dirty = true;
        }
        return;
    }

    if (button == BTN_SIDE) {
        navigate_hist(-1);
        return;
    }
    if (button == BTN_EXTRA) {
        navigate_hist(+1);
        return;
    }

    const FmHitBox *hb = hit_test(g_px, g_py, false);
    double footer_h = g_st.pick_mode ? 46.0 : 26.0;

    if (button == BTN_RIGHT) {
        if (g_st.modal != MODAL_NONE) return;
        int eidx = (hb && hb->kind == HIT_ENTRY) ? hb->arg : -1;
        if (g_px >= fm_sidebar_w(g_st.win_w) && g_py >= g_st.view_top_y && g_py <= g_st.win_h - footer_h)
            open_entry_ctx_menu(g_px, g_py, eidx);
        return;
    }

    if (button != BTN_LEFT) return;

    if (g_st.ctx_open) {
        if (hb && hb->kind == HIT_CTX_ITEM && hb->arg >= 0 && hb->arg < g_st.nctx) {
            exec_ctx_action(g_st.ctx_items[hb->arg].act);
            return;
        }
        g_st.ctx_open = false;
        g_dirty = true;
        return;
    }

    if (g_st.modal != MODAL_NONE) {
        if (!hb || hb->kind == HIT_MODAL_BG || hb->kind == HIT_MODAL_CANCEL) {
            g_st.modal = MODAL_NONE;
            free_str_list(g_pending_paths, g_pending_npaths);
            g_pending_paths = NULL;
            g_pending_npaths = 0;
        } else if (hb->kind == HIT_MODAL_OK) {
            confirm_modal();
        } else if (hb->kind == HIT_MODAL_FMT) {
            if (hb->arg == 0 && !FIOREN_HAVE_JPEG) {
                set_status("JPEG encoder not compiled (use PNG)", 2.5);
            } else {
                g_st.modal_img_fmt = hb->arg;
                if (g_pending_npaths == 1)
                    snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "Output: *_compressed.%s (original kept)",
                             hb->arg == 0 ? "jpg" : "png");
                else
                    snprintf(g_st.modal_msg, sizeof(g_st.modal_msg), "Batch: %d images -> *_compressed.%s",
                             g_pending_npaths, hb->arg == 0 ? "jpg" : "png");
            }
        } else if (hb->kind == HIT_MODAL_QUAL && g_st.modal_img_fmt == 0) {
            g_st.modal_img_qual = hb->arg;
        } else if (hb->kind == HIT_MODAL_SIZE) {
            g_st.modal_img_max = hb->arg;
        } else if (hb->kind == HIT_MODAL_COPY_PATH) {
            if (g_st.modal_props_idx >= 0 && g_st.modal_props_idx < g_st.nentries)
                copy_path_to_clipboard(g_st.entries[g_st.modal_props_idx].full);
            else
                copy_path_to_clipboard(g_st.cwd);
        }
        g_dirty = true;
        return;
    }

    if (hb && hb->kind == HIT_PICK_INPUT) {
        g_st.pick_name_focus = true;
        g_st.path_editing = false;
        g_st.filter_open = false;
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        g_dirty = true;
        return;
    }
    if (hb && hb->kind == HIT_PICK_OK) {
        picker_confirm();
        return;
    }
    if (hb && hb->kind == HIT_PICK_CANCEL) {
        g_exit_code = 1;
        g_running = 0;
        return;
    }
    if (g_st.pick_mode == 4 && g_st.pick_name_focus && (!hb || hb->kind != HIT_PICK_INPUT))
        g_st.pick_name_focus = false;
    if (hb && hb->kind == HIT_PATH_BAR) {
        g_st.path_editing = true;
        snprintf(g_st.path_buf, sizeof(g_st.path_buf), "%s", g_st.cwd);
        g_st.path_cur = (int)strlen(g_st.path_buf);
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        g_dirty = true;
        return;
    }
    if (g_st.path_editing) { g_st.path_editing = false; g_dirty = true; }

    if (!hb) {
        if (g_px >= fm_sidebar_w(g_st.win_w) && g_py >= g_st.view_top_y && g_py <= g_st.win_h - footer_h) {
            if (!g_mod_ctrl) clear_selection();
            g_btn_down = true;
            g_down_entry = -1;
            g_st.rb_active = true;
            g_st.rb_x0 = g_st.rb_x1 = g_px;
            g_st.rb_y0 = g_st.rb_y1 = g_py;
            g_dirty = true;
        }
        return;
    }

    switch (hb->kind) {
    case HIT_NEW_DIR:
        if (!g_st.in_apps)
            open_prompt_modal(MODAL_PROMPT_MKDIR, "New Folder", "Folder name:", "New Folder");
        break;
    case HIT_BACK:
        navigate_hist(-1);
        break;
    case HIT_FWD:
        navigate_hist(+1);
        break;
    case HIT_UP: {
        char par[1024];
        fs_parent_dir(g_st.cwd, par, sizeof(par));
        if (strcmp(par, g_st.cwd) != 0) navigate_to(par, true, false);
        break;
    }
    case HIT_RELOAD: reload_dir(true); break;
    case HIT_VIEW_MODE:
        g_st.view_mode = (FmViewMode)hb->arg;
        g_st.scroll_y = 0;
        queue_visible_thumbs();
        g_dirty = true;
        break;
    case HIT_HIDDEN_BTN:
        g_st.show_hidden = !g_st.show_hidden;
        reload_dir(true);
        break;
    case HIT_MENU_BTN: open_overflow_menu(); break;
    case HIT_FILTER_CLEAR:
        g_st.filter_buf[0] = 0;
        g_st.filter_open = false;
        reload_dir(false);
        break;
    case HIT_SB_PLACE:
        if (hb->arg == PLACE_HOME) navigate_to(g_st.home, true, false);
        else if (hb->arg == PLACE_DESKTOP) {
            char dsk[600]; snprintf(dsk, sizeof(dsk), "%s/Desktop", g_st.home);
            navigate_to(dsk, true, false);
        } else if (hb->arg == PLACE_COMPUTER) navigate_to("/", true, false);
        else if (hb->arg == PLACE_APPS) navigate_to("", false, true);
        else if (hb->arg == PLACE_TRASH) {
            zip_mkdir_p(g_st.trash_files);
            navigate_to(g_st.trash_files, true, false);
        }
        break;
    case HIT_SB_DEVICE:
        if (hb->arg >= 0 && hb->arg < g_st.ndevs) navigate_to(g_st.devs[hb->arg].mount, true, false);
        break;
    case HIT_SB_BOOKMARK:
        if (hb->arg >= 0 && hb->arg < g_cfg.nbookmarks) navigate_to(g_cfg.bookmarks[hb->arg].path, true, false);
        break;
    case HIT_SORT_COL:
        if (g_st.sort_col == (FmSortCol)hb->arg) g_st.sort_asc = !g_st.sort_asc;
        else { g_st.sort_col = (FmSortCol)hb->arg; g_st.sort_asc = true; }
        resort_entries();
        g_dirty = true;
        break;
    case HIT_SCROLL_THUMB:
        g_st.scroll_dragging = true;
        g_st.scroll_drag_off = g_py - hb->y;
        break;
    case HIT_SCROLL_TRACK: {
        double frac = (g_py - hb->y) / fmax(1.0, hb->h);
        g_st.scroll_y = fmax(0.0, fmin(g_st.content_h - g_st.view_h, frac * (g_st.content_h - g_st.view_h)));
        g_dirty = true;
        break;
    }
    case HIT_ENTRY: {
        int idx = hb->arg;
        if (idx < 0 || idx >= g_st.nentries) break;
        if (g_mod_shift && g_st.anchor_idx >= 0) {
            int lo = idx < g_st.anchor_idx ? idx : g_st.anchor_idx;
            int hi = idx > g_st.anchor_idx ? idx : g_st.anchor_idx;
            clear_selection();
            for (int i = lo; i <= hi; i++) g_st.entries[i].selected = true;
        } else if (g_mod_ctrl) {
            g_st.entries[idx].selected = !g_st.entries[idx].selected;
            g_st.anchor_idx = idx;
        } else if (!g_st.entries[idx].selected) {
            clear_selection();
            g_st.entries[idx].selected = true;
            g_st.anchor_idx = idx;
        }
        g_st.focus_idx = idx;
        if (g_st.pick_mode == 4 && !g_st.entries[idx].is_dir)
            snprintf(g_st.pick_name, sizeof(g_st.pick_name), "%s", g_st.entries[idx].name);
        g_btn_down = true;
        g_down_x = g_px;
        g_down_y = g_py;
        g_down_entry = idx;

        double now = now_sec() * 1000.0;
        if (g_cfg.single_click) {
            activate_entry(idx);
        } else if (idx == g_last_click_entry && (now - g_last_click_ts) <= FM_DBLCLICK_MS &&
                   hypot(g_px - g_last_click_x, g_py - g_last_click_y) <= 8.0) {
            g_last_click_ts = 0;
            g_btn_down = false;
            g_down_entry = -1;
            activate_entry(idx);
        } else {
            g_last_click_ts = now;
            g_last_click_x = g_px;
            g_last_click_y = g_py;
            g_last_click_entry = idx;
        }
        g_dirty = true;
        break;
    }
    default: break;
    }
}

static void ptr_axis(void *d, struct wl_pointer *p, uint32_t time, uint32_t axis, wl_fixed_t val) {
    (void)d; (void)p; (void)time;
    if (axis != WL_POINTER_AXIS_VERTICAL_SCROLL) return;
    double max_sc = fmax(0.0, g_st.content_h - g_st.view_h);
    if (max_sc <= 0.0) return;
    double delta = (wl_fixed_to_double(val) / fm_ui_scale()) * 3.8;
    g_st.scroll_y = fmax(0.0, fmin(max_sc, g_st.scroll_y + delta));
    queue_visible_thumbs();
    g_dirty = true;
}

static void ptr_frame(void *d, struct wl_pointer *p) { (void)d; (void)p; }
static void ptr_axis_source(void *d, struct wl_pointer *p, uint32_t src) { (void)d; (void)p; (void)src; }
static void ptr_axis_stop(void *d, struct wl_pointer *p, uint32_t t, uint32_t a) { (void)d; (void)p; (void)t; (void)a; }
static void ptr_axis_discrete(void *d, struct wl_pointer *p, uint32_t a, int32_t dsc) { (void)d; (void)p; (void)a; (void)dsc; }
static void ptr_axis_value120(void *d, struct wl_pointer *p, uint32_t a, int32_t v) { (void)d; (void)p; (void)a; (void)v; }
static void ptr_axis_reldir(void *d, struct wl_pointer *p, uint32_t a, uint32_t rd) { (void)d; (void)p; (void)a; (void)rd; }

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
    .axis_value120 = ptr_axis_value120,
    .axis_relative_direction = ptr_axis_reldir,
};

/* Keyboard */
static void utf8_pop_back(char *s) {
    size_t l = strlen(s);
    if (l == 0) return;
    do { l--; } while (l > 0 && ((unsigned char)s[l] & 0xC0) == 0x80);
    s[l] = 0;
}

static void utf8_append(char *s, size_t cap, const char *add) {
    size_t l = strlen(s), al = strlen(add);
    if (l + al + 1 < cap) { memcpy(s + l, add, al + 1); }
}

static void handle_key_sym(xkb_keysym_t sym, const char *utf8) {
    if (g_st.modal == MODAL_CONFIRM_DEL) {
        if (sym == XKB_KEY_Escape) { g_st.modal = MODAL_NONE; free_str_list(g_pending_paths, g_pending_npaths); g_pending_paths = NULL; g_pending_npaths = 0; }
        else if (sym == XKB_KEY_Left || sym == XKB_KEY_Right || sym == XKB_KEY_Tab) g_st.modal_btn_focus ^= 1;
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (g_st.modal_btn_focus == 0) confirm_modal();
            else { g_st.modal = MODAL_NONE; free_str_list(g_pending_paths, g_pending_npaths); g_pending_paths = NULL; g_pending_npaths = 0; }
        }
        g_dirty = true;
        return;
    }

    if (g_st.modal == MODAL_PROMPT_MKDIR || g_st.modal == MODAL_PROMPT_NEWFILE ||
        g_st.modal == MODAL_PROMPT_RENAME || g_st.modal == MODAL_PROMPT_ZIP ||
        g_st.modal == MODAL_PROMPT_TAR) {
        if (sym == XKB_KEY_Escape) {
            g_st.modal = MODAL_NONE;
            free_str_list(g_pending_paths, g_pending_npaths);
            g_pending_paths = NULL; g_pending_npaths = 0;
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            confirm_modal();
        } else if (sym == XKB_KEY_BackSpace) {
            utf8_pop_back(g_st.modal_input);
        } else if (utf8 && utf8[0] && !g_mod_ctrl && (unsigned char)utf8[0] >= 0x20) {
            utf8_append(g_st.modal_input, sizeof(g_st.modal_input), utf8);
        }
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        g_dirty = true;
        return;
    }

    if (g_st.modal != MODAL_NONE) {
        if (sym == XKB_KEY_Escape) { g_st.modal = MODAL_NONE; free_str_list(g_pending_paths, g_pending_npaths); g_pending_paths = NULL; g_pending_npaths = 0; }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            if (g_st.modal == MODAL_COMPRESS_IMG) confirm_modal();
            else g_st.modal = MODAL_NONE;
        }
        g_dirty = true;
        return;
    }

    if (g_st.path_editing) {
        if (sym == XKB_KEY_Escape) { g_st.path_editing = false; }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            g_st.path_editing = false;
            navigate_to(g_st.path_buf, true, false);
        } else if (sym == XKB_KEY_BackSpace) {
            utf8_pop_back(g_st.path_buf);
        } else if (utf8 && utf8[0] && !g_mod_ctrl && (unsigned char)utf8[0] >= 0x20) {
            utf8_append(g_st.path_buf, sizeof(g_st.path_buf), utf8);
        }
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        g_dirty = true;
        return;
    }

    if (g_st.filter_open) {
        if (sym == XKB_KEY_Escape) {
            g_st.filter_open = false;
            g_st.filter_buf[0] = 0;
            reload_dir(false);
            return;
        } else if (sym == XKB_KEY_BackSpace) {
            utf8_pop_back(g_st.filter_buf);
            reload_dir(false);
            return;
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            g_st.filter_open = false;
            g_dirty = true;
            return;
        } else if (utf8 && utf8[0] && !g_mod_ctrl && (unsigned char)utf8[0] >= 0x20) {
            utf8_append(g_st.filter_buf, sizeof(g_st.filter_buf), utf8);
            reload_dir(false);
            return;
        }
    }

    if (g_st.pick_mode == 4 && g_st.pick_name_focus) {
        if (sym == XKB_KEY_Escape) { g_st.pick_name_focus = false; }
        else if (sym == XKB_KEY_Tab) { g_st.pick_name_focus = false; }
        else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { picker_confirm(); return; }
        else if (sym == XKB_KEY_BackSpace) { utf8_pop_back(g_st.pick_name); }
        else if (utf8 && utf8[0] && !g_mod_ctrl && (unsigned char)utf8[0] >= 0x20) {
            utf8_append(g_st.pick_name, sizeof(g_st.pick_name), utf8);
        }
        g_st.blink_t0 = now_sec();
        g_st.blink_on = true;
        g_dirty = true;
        return;
    }

    if (g_st.ctx_open && sym == XKB_KEY_Escape) { g_st.ctx_open = false; g_dirty = true; return; }

    if (g_mod_ctrl) {
        if (sym == XKB_KEY_q || sym == XKB_KEY_Q) {
            if (g_st.pick_mode) g_exit_code = 1;
            g_running = 0;
            return;
        }
        if (sym == XKB_KEY_l || sym == XKB_KEY_L) {
            g_st.path_editing = true;
            snprintf(g_st.path_buf, sizeof(g_st.path_buf), "%s", g_st.cwd);
            g_st.blink_t0 = now_sec(); g_st.blink_on = true; g_dirty = true; return;
        }
        if (sym == XKB_KEY_h || sym == XKB_KEY_H) { g_st.show_hidden = !g_st.show_hidden; reload_dir(true); return; }
        if (sym == XKB_KEY_f || sym == XKB_KEY_F) {
            g_st.filter_open = true; g_st.blink_t0 = now_sec(); g_st.blink_on = true; g_dirty = true; return;
        }
        if (sym == XKB_KEY_n || sym == XKB_KEY_N) {
            if (!g_st.in_apps) {
                if (g_mod_shift) open_prompt_modal(MODAL_PROMPT_NEWFILE, "New File", "File name:", "untitled.txt");
                else open_prompt_modal(MODAL_PROMPT_MKDIR, "New Folder", "Folder name:", "New Folder");
            }
            return;
        }
        if (sym == XKB_KEY_a || sym == XKB_KEY_A) {
            if (g_st.pick_mode == 1) return;
            for (int i = 0; i < g_st.nentries; i++) g_st.entries[i].selected = true;
            g_dirty = true; return;
        }
        if (sym == XKB_KEY_c || sym == XKB_KEY_C) { set_clipboard_files(false); return; }
        if (sym == XKB_KEY_x || sym == XKB_KEY_X) { set_clipboard_files(true); return; }
        if (sym == XKB_KEY_v || sym == XKB_KEY_V) { paste_files(); return; }
        if (sym == XKB_KEY_1) { g_st.view_mode = VIEW_ICON; g_st.scroll_y = 0; queue_visible_thumbs(); g_dirty = true; return; }
        if (sym == XKB_KEY_2) { g_st.view_mode = VIEW_THUMB; g_st.scroll_y = 0; queue_visible_thumbs(); g_dirty = true; return; }
        if (sym == XKB_KEY_3) { g_st.view_mode = VIEW_COMPACT; g_st.scroll_y = 0; g_dirty = true; return; }
        if (sym == XKB_KEY_4) { g_st.view_mode = VIEW_DETAIL; g_st.scroll_y = 0; g_dirty = true; return; }
    }

    if (g_mod_alt) {
        if (sym == XKB_KEY_Left) { navigate_hist(-1); return; }
        if (sym == XKB_KEY_Right) { navigate_hist(+1); return; }
        if (sym == XKB_KEY_Up) {
            char par[1024]; fs_parent_dir(g_st.cwd, par, sizeof(par));
            if (strcmp(par, g_st.cwd) != 0) navigate_to(par, true, false);
            return;
        }
    }

    switch (sym) {
    case XKB_KEY_F2: exec_ctx_action(CTX_RENAME); break;
    case XKB_KEY_F4: fs_open_terminal(g_st.cwd, g_cfg.terminal); break;
    case XKB_KEY_F5: reload_dir(true); break;
    case XKB_KEY_BackSpace: {
        char par[1024]; fs_parent_dir(g_st.cwd, par, sizeof(par));
        if (strcmp(par, g_st.cwd) != 0) navigate_to(par, true, false);
        break;
    }
    case XKB_KEY_Delete:
        open_confirm_delete(g_mod_shift || !g_cfg.use_trash);
        break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        activate_entry(g_st.focus_idx);
        break;
    case XKB_KEY_Escape:
        if (g_st.pick_mode) { g_exit_code = 1; g_running = 0; return; }
        clear_selection(); g_st.focus_idx = -1; g_dirty = true;
        break;
    case XKB_KEY_Right:
    case XKB_KEY_Down:
    case XKB_KEY_Left:
    case XKB_KEY_Up:
    case XKB_KEY_Home:
    case XKB_KEY_End:
    case XKB_KEY_Page_Up:
    case XKB_KEY_Page_Down: {
        if (g_st.nentries == 0) break;
        int cols = 1;
        double row_h = 29.0;
        fm_grid_metrics(&g_st, NULL, &cols, &row_h, NULL);
        int n = g_st.nentries;
        int nxt = g_st.focus_idx;
        if (nxt < 0) {
            nxt = (sym == XKB_KEY_End) ? n - 1 : 0;
        } else if (sym == XKB_KEY_Right) {
            nxt = nxt + 1 < n ? nxt + 1 : n - 1;
        } else if (sym == XKB_KEY_Left) {
            nxt = nxt - 1 >= 0 ? nxt - 1 : 0;
        } else if (sym == XKB_KEY_Down) {
            int row = nxt / cols;
            int last_row = (n - 1) / cols;
            if (row < last_row) nxt = (nxt + cols < n) ? (nxt + cols) : (n - 1);
        } else if (sym == XKB_KEY_Up) {
            if (nxt >= cols) nxt -= cols;
        } else if (sym == XKB_KEY_Home) {
            nxt = 0;
        } else if (sym == XKB_KEY_End) {
            nxt = n - 1;
        } else if (sym == XKB_KEY_Page_Down) {
            int page_rows = (int)fmax(1.0, floor(g_st.view_h / fmax(1.0, row_h)));
            int row = nxt / cols;
            int last_row = (n - 1) / cols;
            if (row < last_row) nxt = (nxt + page_rows * cols < n) ? (nxt + page_rows * cols) : (n - 1);
        } else if (sym == XKB_KEY_Page_Up) {
            int page_rows = (int)fmax(1.0, floor(g_st.view_h / fmax(1.0, row_h)));
            nxt = (nxt >= page_rows * cols) ? (nxt - page_rows * cols) : (nxt % cols);
        }
        if (g_mod_shift && g_st.anchor_idx >= 0) {
            int lo = nxt < g_st.anchor_idx ? nxt : g_st.anchor_idx;
            int hi = nxt > g_st.anchor_idx ? nxt : g_st.anchor_idx;
            clear_selection();
            for (int i = lo; i <= hi; i++) g_st.entries[i].selected = true;
        } else {
            clear_selection();
            g_st.entries[nxt].selected = true;
            g_st.anchor_idx = nxt;
        }
        g_st.focus_idx = nxt;
        fm_ensure_visible(&g_st, nxt);
        queue_visible_thumbs();
        g_dirty = true;
        break;
    }
    default: break;
    }
}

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
static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) {
    (void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
    g_rep_key = 0;
}
static void kbd_key(void *d, struct wl_keyboard *k, uint32_t serial, uint32_t time, uint32_t key, uint32_t state) {
    (void)d; (void)k; (void)time;
    g_last_serial = serial;
    if (!g_xkb_state) return;
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (key == g_rep_key) g_rep_key = 0;
        return;
    }
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, key + 8);
    char utf8[32] = "";
    xkb_state_key_get_utf8(g_xkb_state, key + 8, utf8, sizeof(utf8));
    handle_key_sym(sym, utf8);
    if (g_rep_rate > 0 && g_xkb_map && xkb_keymap_key_repeats(g_xkb_map, key + 8)) {
        g_rep_key = key;
        g_rep_next = now_sec() + (double)g_rep_delay / 1000.0;
    }
}
static void kbd_modifiers(void *d, struct wl_keyboard *k, uint32_t s, uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)d; (void)k; (void)s;
    if (!g_xkb_state) return;
    xkb_state_update_mask(g_xkb_state, dep, lat, lock, 0, 0, grp);
    g_mod_ctrl = xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_mod_shift = xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
    g_mod_alt = xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_ALT, XKB_STATE_MODS_EFFECTIVE) > 0;
}
static void kbd_repeat_info(void *d, struct wl_keyboard *k, int32_t rate, int32_t delay) {
    (void)d; (void)k;
    g_rep_rate = rate;
    g_rep_delay = delay;
}
static const struct wl_keyboard_listener g_kbd_listener = {
    .keymap = kbd_keymap,
    .enter = kbd_enter,
    .leave = kbd_leave,
    .key = kbd_key,
    .modifiers = kbd_modifiers,
    .repeat_info = kbd_repeat_info,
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
static void seat_name(void *d, struct wl_seat *s, const char *n) { (void)d; (void)s; (void)n; }
static const struct wl_seat_listener g_seat_listener = {
    .capabilities = seat_caps,
    .name = seat_name,
};

static void xdg_wm_ping(void *d, struct xdg_wm_base *wm, uint32_t serial) {
    (void)d; xdg_wm_base_pong(wm, serial);
}
static const struct xdg_wm_base_listener g_wm_listener = { .ping = xdg_wm_ping };

static void xdg_surf_cfg(void *d, struct xdg_surface *xs, uint32_t serial) {
    (void)d;
    xdg_surface_ack_configure(xs, serial);
    g_configured = true;
    g_dirty = true;
}
static const struct xdg_surface_listener g_xdg_surf_listener = { .configure = xdg_surf_cfg };

static void toplevel_cfg(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h, struct wl_array *st) {
    (void)d; (void)tl; (void)st;
    if (w > 0 && h > 0 && (w != g_surf_w || h != g_surf_h)) {
        g_surf_w = w;
        g_surf_h = h;
        sync_ui_size();
        g_dirty = true;
    }
}
static void toplevel_close(void *d, struct xdg_toplevel *tl) { (void)d; (void)tl; g_running = 0; }
static void toplevel_cfg_bounds(void *d, struct xdg_toplevel *tl, int32_t w, int32_t h) { (void)d; (void)tl; (void)w; (void)h; }
static void toplevel_wm_caps(void *d, struct xdg_toplevel *tl, struct wl_array *c) { (void)d; (void)tl; (void)c; }
static const struct xdg_toplevel_listener g_tl_listener = {
    .configure = toplevel_cfg,
    .close = toplevel_close,
    .configure_bounds = toplevel_cfg_bounds,
    .wm_capabilities = toplevel_wm_caps,
};

static void frac_preferred(void *d, struct wp_fractional_scale_v1 *fs, uint32_t scale) {
    (void)d; (void)fs;
    g_frac_scale = (double)scale / 120.0;
    g_dirty = true;
}
static const struct wp_fractional_scale_v1_listener g_frac_listener = {
    .preferred_scale = frac_preferred,
};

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
        uint32_t sv = ver >= 5 ? 5 : ver;
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, sv);
        wl_seat_add_listener(g_seat, &g_seat_listener, NULL);
    } else if (!strcmp(iface, wl_data_device_manager_interface.name)) {
        g_ddm = wl_registry_bind(reg, name, &wl_data_device_manager_interface, ver >= 3 ? 3 : ver);
    } else if (!strcmp(iface, wp_viewporter_interface.name)) {
        g_viewporter = wl_registry_bind(reg, name, &wp_viewporter_interface, 1);
    } else if (!strcmp(iface, wp_fractional_scale_manager_v1_interface.name)) {
        g_frac_mgr = wl_registry_bind(reg, name, &wp_fractional_scale_manager_v1_interface, 1);
    }
}
static void reg_remove(void *d, struct wl_registry *r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener g_reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static void on_sig(int sig) { (void)sig; g_running = 0; }

int main(int argc, char **argv) {
    if (argc > 1 && (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-v"))) {
        printf("fioren-fm 1.0 (jpeg=%d)\n", FIOREN_HAVE_JPEG);
        return 0;
    }

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    fm_cfg_load_all();
    memset(&g_st, 0, sizeof(g_st));
    const char *arg_start_dir = NULL;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--pick")) g_st.pick_mode = 1;
        else if (!strcmp(argv[i], "--pick-multi")) g_st.pick_mode = 2;
        else if (!strcmp(argv[i], "--pick-dir")) g_st.pick_mode = 3;
        else if (!strcmp(argv[i], "--pick-save")) { g_st.pick_mode = 4; g_st.pick_name_focus = true; }
        else if (!strcmp(argv[i], "--title") && i + 1 < argc) snprintf(g_st.pick_title, sizeof(g_st.pick_title), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--start-dir") && i + 1 < argc) arg_start_dir = argv[++i];
        else if (!strcmp(argv[i], "--save-name") && i + 1 < argc) snprintf(g_st.pick_name, sizeof(g_st.pick_name), "%s", argv[++i]);
        else if (!strcmp(argv[i], "--out") && i + 1 < argc) snprintf(g_st.pick_out, sizeof(g_st.pick_out), "%s", argv[++i]);
        else if (argv[i][0] != '-') arg_start_dir = argv[i];
    }
    if (g_st.pick_mode) g_exit_code = 1;
    g_surf_w = g_cfg.win_w;
    g_surf_h = g_cfg.win_h;
    sync_ui_size();
    g_st.view_mode = g_cfg.view_mode;
    g_st.sort_col = g_cfg.sort_col;
    g_st.sort_asc = g_cfg.sort_asc;
    g_st.folders_first = g_cfg.folders_first;
    g_st.show_hidden = g_cfg.show_hidden;
    g_st.focus_idx = g_st.anchor_idx = g_st.hov_idx = g_st.ctx_hov = -1;
    g_st.dnd_hov_entry = g_st.dnd_hov_place = g_st.dnd_hov_dev = g_st.dnd_hov_bm = -1;
    const char *home = getenv("HOME");
    snprintf(g_st.home, sizeof(g_st.home), "%s", (home && home[0]) ? home : "/");
    char trash_base[512];
    fm_expand_home("~/.local/share/Trash/files", trash_base, sizeof(trash_base));
    snprintf(g_st.trash_files, sizeof(g_st.trash_files), "%s", trash_base);

    g_xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    if (!g_xkb_ctx) {
        fprintf(stderr, "fioren-fm: failed to create xkb context\n");
        return 1;
    }
    if (pipe2(g_wake_fd, O_NONBLOCK | O_CLOEXEC) != 0) {
        perror("pipe2");
        xkb_context_unref(g_xkb_ctx);
        return 1;
    }

    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) {
        fprintf(stderr, "fioren-fm: cannot connect to Wayland display\n");
        return 1;
    }
    g_reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(g_reg, &g_reg_listener, NULL);
    wl_display_roundtrip(g_dpy);

    if (!g_comp || !g_shm || !g_wm) {
        fprintf(stderr, "fioren-fm: compositor missing required Wayland globals\n");
        return 1;
    }
    if (g_ddm && g_seat) {
        g_dd = wl_data_device_manager_get_data_device(g_ddm, g_seat);
        wl_data_device_add_listener(g_dd, &g_dd_listener, NULL);
    }

    g_surf = wl_compositor_create_surface(g_comp);
    if (g_viewporter) g_viewport = wp_viewporter_get_viewport(g_viewporter, g_surf);
    if (g_frac_mgr) {
        g_frac_obj = wp_fractional_scale_manager_v1_get_fractional_scale(g_frac_mgr, g_surf);
        wp_fractional_scale_v1_add_listener(g_frac_obj, &g_frac_listener, NULL);
    }
    g_xdg_surf = xdg_wm_base_get_xdg_surface(g_wm, g_surf);
    xdg_surface_add_listener(g_xdg_surf, &g_xdg_surf_listener, NULL);
    g_toplevel = xdg_surface_get_toplevel(g_xdg_surf);
    xdg_toplevel_add_listener(g_toplevel, &g_tl_listener, NULL);
    xdg_toplevel_set_app_id(g_toplevel, "fioren-fm");
    xdg_toplevel_set_min_size(g_toplevel, 640, 420);
    wl_surface_commit(g_surf);

    if (pthread_create(&g_worker, NULL, worker_main, NULL) == 0)
        g_worker_started = true;

    const char *start_dir = (arg_start_dir && arg_start_dir[0]) ? arg_start_dir : g_st.home;
    navigate_to(start_dir, true, false);
    wl_display_roundtrip(g_dpy);

    double last_poll = now_sec();
    while (g_running) {
        drain_worker_results();

        double t = now_sec();
        bool editing = g_st.path_editing || g_st.filter_open ||
                       (g_st.pick_mode == 4 && g_st.pick_name_focus) ||
                       (g_st.modal >= MODAL_PROMPT_MKDIR && g_st.modal <= MODAL_PROMPT_TAR);
        if (editing) {
            bool bon = ((int)((t - g_st.blink_t0) / 0.53) % 2) == 0;
            if (bon != g_st.blink_on) { g_st.blink_on = bon; g_dirty = true; }
        }
        if (g_st.status_msg[0] && t >= g_st.status_until) {
            g_st.status_msg[0] = 0;
            g_dirty = true;
        }
        if (g_rep_key && t >= g_rep_next && g_xkb_state) {
            xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, g_rep_key + 8);
            char utf8[32] = "";
            xkb_state_key_get_utf8(g_xkb_state, g_rep_key + 8, utf8, sizeof(utf8));
            handle_key_sym(sym, utf8);
            g_rep_next = t + 1.0 / fmax(1.0, (double)g_rep_rate);
        }
        if (g_dir_reload_pending && t >= g_dir_reload_at) {
            if (g_btn_down || g_drag_src || g_st.modal != MODAL_NONE || g_st.ctx_open) {
                g_dir_reload_at = t + 0.25;
            } else {
                bool gone = g_dir_self_gone;
                g_dir_reload_pending = false;
                g_dir_self_gone = false;
                if (gone && !g_st.in_apps && access(g_st.cwd, F_OK) != 0) {
                    char par[1024];
                    snprintf(par, sizeof(par), "%s", g_st.cwd);
                    while (access(par, F_OK) != 0 && strcmp(par, "/") != 0) {
                        char up[1024];
                        fs_parent_dir(par, up, sizeof(up));
                        if (!strcmp(up, par)) break;
                        snprintf(par, sizeof(par), "%s", up);
                    }
                    navigate_to(access(par, F_OK) == 0 ? par : g_st.home, true, false);
                } else if (!g_st.in_apps) {
                    reload_dir(true);
                    dir_watch_sync();
                }
            }
        }
        if (t - last_poll >= 0.5) {
            last_poll = t;
            char user_cfg[512], theme_path[512];
            fm_expand_home("~/.config/fioren-fm/config.conf", user_cfg, sizeof(user_cfg));
            fm_resolve_theme_colors(g_cfg.theme_colors, theme_path, sizeof(theme_path));
            FmStamp ps = fm_stat_stamp(theme_path);
            FmStamp cs = fm_stat_stamp(FM_SYS_CONF);
            FmStamp us = fm_stat_stamp(user_cfg);
            if (!fm_stamp_eq(ps, g_pal_stamp)) { fm_load_palette(); g_dirty = true; }
            if (!fm_stamp_eq(cs, g_cfg_stamp) || !fm_stamp_eq(us, g_user_cfg_stamp)) {
                fm_cfg_load_all();
                sync_ui_size();
                g_dirty = true;
            }
        }

        if (g_dirty) render_frame();

        bool dpy_err = false;
        while (wl_display_prepare_read(g_dpy) != 0) {
            if (wl_display_dispatch_pending(g_dpy) < 0) { dpy_err = true; break; }
        }
        if (dpy_err) break;
        bool need_flush = false;
        if (wl_display_flush(g_dpy) < 0) {
            if (errno == EAGAIN) need_flush = true;
            else { wl_display_cancel_read(g_dpy); break; }
        }

        int timeout = (editing || g_rep_key) ? 60 : (g_st.status_msg[0] ? 200 : 500);
        if (g_dir_reload_pending) {
            int rem = (int)ceil((g_dir_reload_at - t) * 1000.0);
            if (rem < 10) rem = 10;
            if (rem < timeout) timeout = rem;
        }
        struct pollfd pfds[3] = {
            { .fd = wl_display_get_fd(g_dpy), .events = (short)(POLLIN | (need_flush ? POLLOUT : 0)) },
            { .fd = g_wake_fd[0], .events = POLLIN },
            { .fd = g_inotify_fd, .events = POLLIN },
        };
        int nfds = (g_inotify_fd >= 0) ? 3 : 2;
        int pr = poll(pfds, (nfds_t)nfds, timeout);
        if (pr < 0) {
            wl_display_cancel_read(g_dpy);
            if (errno == EINTR) continue;
            break;
        }
        if (pfds[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
            wl_display_cancel_read(g_dpy);
            break;
        }
        if (pr > 0 && nfds > 2 && (pfds[2].revents & POLLIN))
            dir_watch_drain();
        if (pr > 0 && (pfds[0].revents & POLLIN)) {
            if (wl_display_read_events(g_dpy) < 0) break;
            if (wl_display_dispatch_pending(g_dpy) < 0) break;
        } else {
            wl_display_cancel_read(g_dpy);
        }
    }

    if (g_worker_started) {
        pthread_mutex_lock(&g_jq_mtx);
        g_worker_stop = true;
        pthread_cond_signal(&g_jq_cond);
        pthread_mutex_unlock(&g_jq_mtx);
        pthread_join(g_worker, NULL);
    }

    /* Drain any queued jobs/results left behind at shutdown so heap memory is released cleanly. */
    while (g_jq_cnt > 0) {
        free_job(&g_jobs[g_jq_head]);
        g_jq_head = (g_jq_head + 1) % FM_MAX_JOBS;
        g_jq_cnt--;
    }
    while (g_rq_cnt > 0) {
        free(g_res[g_rq_head].thumb_px);
        g_res[g_rq_head].thumb_px = NULL;
        g_rq_head = (g_rq_head + 1) % (FM_MAX_JOBS * 4);
        g_rq_cnt--;
    }
    while (g_offers) fm_offer_destroy(g_offers);
    if (g_clip_src) wl_data_source_destroy(g_clip_src);
    if (g_drag_src) wl_data_source_destroy(g_drag_src);

    fs_free_entries_thumbs(g_st.entries, g_st.nentries);
    free_str_list(g_clip_paths, g_clip_n);
    free_str_list(g_drag_paths, g_drag_n);
    free_str_list(g_pending_paths, g_pending_npaths);
    shm_destroy(&g_bufs[0]);
    shm_destroy(&g_bufs[1]);
    shm_destroy(&g_drag_shm);
    if (g_wake_fd[0] >= 0) close(g_wake_fd[0]);
    if (g_wake_fd[1] >= 0) close(g_wake_fd[1]);
    dir_watch_close_watch();
    if (g_inotify_fd >= 0) close(g_inotify_fd);
    if (g_xkb_state) xkb_state_unref(g_xkb_state);
    if (g_xkb_map) xkb_keymap_unref(g_xkb_map);
    if (g_xkb_ctx) xkb_context_unref(g_xkb_ctx);
    if (g_toplevel) xdg_toplevel_destroy(g_toplevel);
    if (g_xdg_surf) xdg_surface_destroy(g_xdg_surf);
    if (g_frac_obj) wp_fractional_scale_v1_destroy(g_frac_obj);
    if (g_viewport) wp_viewport_destroy(g_viewport);
    if (g_drag_surf) wl_surface_destroy(g_drag_surf);
    if (g_surf) wl_surface_destroy(g_surf);
    if (g_dd) wl_data_device_destroy(g_dd);
    if (g_ptr) wl_pointer_destroy(g_ptr);
    if (g_kbd) wl_keyboard_destroy(g_kbd);
    if (g_seat) wl_seat_destroy(g_seat);
    if (g_ddm) wl_data_device_manager_destroy(g_ddm);
    if (g_frac_mgr) wp_fractional_scale_manager_v1_destroy(g_frac_mgr);
    if (g_viewporter) wp_viewporter_destroy(g_viewporter);
    if (g_wm) xdg_wm_base_destroy(g_wm);
    if (g_shm) wl_shm_destroy(g_shm);
    if (g_comp) wl_compositor_destroy(g_comp);
    if (g_reg) wl_registry_destroy(g_reg);
    if (g_dpy) wl_display_disconnect(g_dpy);
    return g_exit_code;
}

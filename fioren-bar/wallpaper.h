#ifndef FIOREN_WALLPAPER_H
#define FIOREN_WALLPAPER_H

#include <pthread.h>
#include <sys/stat.h>

#define WP_MAX_ITEMS 64
#define WP_THUMB_W 180
#define WP_THUMB_H 108
#define WP_CACHE_MAGIC 0x46575431u
#define WP_PANEL_W 648.0
#define WP_PANEL_H 184.0
#define WP_STATE_FILE "/etc/fioren-wallpaper"

enum {
    WP_EMPTY = 0,
    WP_READY,
    WP_FAILED,
};

typedef struct {
    char name[160];
    char label[160];
    char path[512];
    int64_t fsize;
    int64_t fmtime;
    int state;
    uint32_t *px;               /* ARGB32 owned by loader until freed on main thread */
    cairo_surface_t *surf;      /* created/destroyed on main thread only */
} WpItem;

typedef struct {
    uint32_t magic;
    uint32_t w;
    uint32_t h;
    int64_t fsize;
    int64_t fmtime;
} WpCacheHdr;

static WpItem g_wp_items[WP_MAX_ITEMS];
static int g_wp_count = 0;
static int g_wp_sel = 0;
static AnimScalar g_wp_scroll = {0};
static pthread_mutex_t g_wp_lock = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_wp_gen = 0;
static _Atomic int g_wp_active_threads = 0;
static bool g_wp_need_free = false;
static char g_wp_pending_pal_path[512] = "";
static bool g_wp_pending_pal_ready = false;

typedef struct {
    char path[512];
    int64_t fsize;
    int64_t fmtime;
} WpTaskItem;

typedef struct {
    uint64_t gen;
    int start_idx;
    int count;
    WpTaskItem items[];
} WpLoaderTask;

static uint64_t wp_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

static bool wp_is_image(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return !strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".jpeg") ||
           !strcasecmp(dot, ".png") || !strcasecmp(dot, ".bmp");
}

static void wp_strip_ext(const char *name, char *out, size_t cap) {
    if (cap == 0) return;
    snprintf(out, cap, "%.*s", (int)(cap - 1), name);
    char *dot = strrchr(out, '.');
    if (dot && dot != out) {
        if (!strcasecmp(dot, ".jpeg")) {
            *dot = 0;
            char *dot2 = strrchr(out, '.');
            if (dot2 && !strcasecmp(dot2, ".jpg")) *dot2 = 0;
        } else if (!strcasecmp(dot, ".jpg") || !strcasecmp(dot, ".png") || !strcasecmp(dot, ".bmp")) {
            *dot = 0;
        }
    }
}

static int wp_cmp_item(const void *a, const void *b) {
    const WpItem *ia = a, *ib = b;
    return strcasecmp(ia->name, ib->name);
}

static void wp_cache_path(const char *img_path, char *out, size_t cap) {
    char dir[256];
    bar_thumb_cache_dir(dir, sizeof(dir));
    snprintf(out, cap, "%s/%016llx.raw", dir,
             (unsigned long long)wp_fnv1a(img_path));
}

static uint32_t *wp_load_thumb_cache(const char *img_path, int64_t fsize, int64_t fmtime) {
    char cp[320];
    wp_cache_path(img_path, cp, sizeof(cp));
    int fd = open(cp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    WpCacheHdr hdr;
    size_t npx = (size_t)WP_THUMB_W * (size_t)WP_THUMB_H;
    uint32_t *px = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        hdr.magic == WP_CACHE_MAGIC &&
        hdr.w == WP_THUMB_W && hdr.h == WP_THUMB_H &&
        hdr.fsize == fsize && hdr.fmtime == fmtime) {
        px = malloc(npx * sizeof(uint32_t));
        if (px && fread(px, sizeof(uint32_t), npx, f) != npx) {
            free(px);
            px = NULL;
        }
    }
    fclose(f);
    return px;
}

static void wp_save_thumb_cache(const char *img_path, int64_t fsize, int64_t fmtime, const uint32_t *px) {
    static _Atomic uint64_t seq = 0;
    char dir[256], cp[320], tmp[368];
    bar_thumb_cache_dir(dir, sizeof(dir));
    mkdir(dir, 0700);
    wp_cache_path(img_path, cp, sizeof(cp));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%llu", cp, (long)getpid(),
             (unsigned long long)atomic_fetch_add(&seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp); return; }
    WpCacheHdr hdr = { WP_CACHE_MAGIC, WP_THUMB_W, WP_THUMB_H, fsize, fmtime };
    size_t npx = (size_t)WP_THUMB_W * (size_t)WP_THUMB_H;
    bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1 &&
               fwrite(px, sizeof(uint32_t), npx, f) == npx &&
               fflush(f) == 0 && !ferror(f));
    if (fclose(f) != 0) ok = false;
    if (ok) {
        if (rename(tmp, cp) != 0) unlink(tmp);
    } else {
        unlink(tmp);
    }
}

static uint32_t *wp_decode_thumb(const char *path) {
    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info(path, &iw, &ih, &comp) ||
        iw <= 0 || ih <= 0 || iw > 16384 || ih > 16384 ||
        (uint64_t)iw * (uint64_t)ih > 67108864ULL) {
        return NULL;
    }
    unsigned char *src = stbi_load(path, &iw, &ih, &comp, 4);
    if (!src || iw <= 0 || ih <= 0) {
        if (src) stbi_image_free(src);
        return NULL;
    }
    uint32_t *dst = malloc((size_t)WP_THUMB_W * (size_t)WP_THUMB_H * sizeof(uint32_t));
    if (!dst) {
        stbi_image_free(src);
        return NULL;
    }
    double scale = fmax((double)WP_THUMB_W / (double)iw, (double)WP_THUMB_H / (double)ih);
    double ox = (iw - WP_THUMB_W / scale) * 0.5;
    double oy = (ih - WP_THUMB_H / scale) * 0.42;

    for (int y = 0; y < WP_THUMB_H; y++) {
        double sy = oy + y / scale;
        int y0 = (int)floor(sy);
        double fy = sy - y0;
        if (y0 < 0) { y0 = 0; fy = 0; }
        if (y0 >= ih - 1) { y0 = ih - 1; fy = 0; }
        int y1 = (y0 + 1 < ih) ? y0 + 1 : y0;
        uint32_t *row = dst + (size_t)y * WP_THUMB_W;
        for (int x = 0; x < WP_THUMB_W; x++) {
            double sx = ox + x / scale;
            int x0 = (int)floor(sx);
            double fx = sx - x0;
            if (x0 < 0) { x0 = 0; fx = 0; }
            if (x0 >= iw - 1) { x0 = iw - 1; fx = 0; }
            int x1 = (x0 + 1 < iw) ? x0 + 1 : x0;
            const unsigned char *p00 = src + ((size_t)y0 * iw + x0) * 4;
            const unsigned char *p10 = src + ((size_t)y0 * iw + x1) * 4;
            const unsigned char *p01 = src + ((size_t)y1 * iw + x0) * 4;
            const unsigned char *p11 = src + ((size_t)y1 * iw + x1) * 4;
            unsigned rgb[3];
            for (int c = 0; c < 3; c++) {
                double top = p00[c] + (p10[c] - p00[c]) * fx;
                double bot = p01[c] + (p11[c] - p01[c]) * fx;
                rgb[c] = (unsigned)(top + (bot - top) * fy + 0.5);
                if (rgb[c] > 255) rgb[c] = 255;
            }
            row[x] = (0xFFu << 24) | (rgb[0] << 16) | (rgb[1] << 8) | rgb[2];
        }
    }
    stbi_image_free(src);
    return dst;
}

static void *wp_loader_main(void *arg) {
    WpLoaderTask *task = (WpLoaderTask *)arg;
    int n = task->count;
    int start_idx = task->start_idx;
    uint64_t gen = task->gen;
    /* Load outward from the initially selected card so visible thumbnails appear first. */
    for (int step = 0; step < n && atomic_load(&g_wp_gen) == gen; step++) {
        int idxs[2] = { start_idx + step, start_idx - step };
        int kmax = (step == 0) ? 1 : 2;
        for (int k = 0; k < kmax && atomic_load(&g_wp_gen) == gen; k++) {
            int i = idxs[k];
            if (i < 0 || i >= n) continue;
            const WpTaskItem *ti = &task->items[i];

            uint32_t *px = wp_load_thumb_cache(ti->path, ti->fsize, ti->fmtime);
            if (!px && atomic_load(&g_wp_gen) == gen) {
                px = wp_decode_thumb(ti->path);
                if (px) wp_save_thumb_cache(ti->path, ti->fsize, ti->fmtime, px);
            }
            pthread_mutex_lock(&g_wp_lock);
            if (atomic_load(&g_wp_gen) != gen || i >= g_wp_count ||
                strcmp(g_wp_items[i].path, ti->path) != 0) {
                pthread_mutex_unlock(&g_wp_lock);
                free(px);
                goto done;
            }
            if (g_wp_items[i].state == WP_EMPTY) {
                if (px) {
                    g_wp_items[i].px = px;
                    g_wp_items[i].state = WP_READY;
                    if (g_wp_pending_pal_path[0] && !strcmp(ti->path, g_wp_pending_pal_path))
                        g_wp_pending_pal_ready = true;
                } else {
                    g_wp_items[i].state = WP_FAILED;
                }
                px = NULL;
            }
            pthread_mutex_unlock(&g_wp_lock);
            free(px);
            g_dirty = true;
            nt_wake_main();
        }
    }
done:
    free(task);
    atomic_fetch_sub(&g_wp_active_threads, 1);
    return NULL;
}

static void wp_request_cancel(void) {
    atomic_fetch_add(&g_wp_gen, 1);
}

static void wp_free_all(void) {
    /* Non-blocking generation bump: any in-flight 4K/8K decode discards its result
     * asynchronously so closing or switching panels never stalls the Wayland thread. */
    atomic_fetch_add(&g_wp_gen, 1);
    pthread_mutex_lock(&g_wp_lock);
    g_wp_pending_pal_path[0] = 0;
    g_wp_pending_pal_ready = false;
    for (int i = 0; i < g_wp_count; i++) {
        if (g_wp_items[i].surf) {
            cairo_surface_destroy(g_wp_items[i].surf);
            g_wp_items[i].surf = NULL;
        }
        free(g_wp_items[i].px);
        g_wp_items[i].px = NULL;
        g_wp_items[i].state = WP_EMPTY;
    }
    g_wp_count = 0;
    pthread_mutex_unlock(&g_wp_lock);
}

static void wp_resolve_dir(char *out, size_t cap) {
    const char *dir = g_cfg.wall_dir[0] ? g_cfg.wall_dir : "/usr/share/wallpapers/Walls";
    if (dir[0] == '~' && dir[1] == '/') {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(out, cap, "%.180s/%.180s", home, dir + 2);
            return;
        }
    }
    snprintf(out, cap, "%s", dir);
}

static void wp_scan_and_start(void) {
    wp_free_all();
    char dir[384];
    wp_resolve_dir(dir, sizeof(dir));
    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *de;
    while ((de = readdir(d)) && g_wp_count < WP_MAX_ITEMS) {
        if (de->d_name[0] == '.' || !wp_is_image(de->d_name)) continue;
        char full[512];
        int fn = snprintf(full, sizeof(full), "%s/%s", dir, de->d_name);
        if (fn < 0 || fn >= (int)sizeof(full)) continue;
        struct stat sb;
        if (stat(full, &sb) != 0 || !S_ISREG(sb.st_mode)) continue;
        WpItem *it = &g_wp_items[g_wp_count++];
        memset(it, 0, sizeof(*it));
        snprintf(it->name, sizeof(it->name), "%.159s", de->d_name);
        wp_strip_ext(de->d_name, it->label, sizeof(it->label));
        snprintf(it->path, sizeof(it->path), "%s", full);
        it->fsize = (int64_t)sb.st_size;
        it->fmtime = (int64_t)sb.st_mtim.tv_sec;
    }
    closedir(d);

    if (g_wp_count > 1)
        qsort(g_wp_items, (size_t)g_wp_count, sizeof(WpItem), wp_cmp_item);

    char cur_wp[384] = "";
    ln_find_wallpaper_path(cur_wp, sizeof(cur_wp));
    g_wp_sel = 0;
    for (int i = 0; i < g_wp_count; i++) {
        if (!strcmp(g_wp_items[i].path, cur_wp)) {
            g_wp_sel = i;
            break;
        }
    }
    g_wp_scroll.cur = g_wp_scroll.from = g_wp_scroll.to = (double)g_wp_sel;
    g_wp_scroll.anim = false;

    if (g_wp_count > 0) {
        WpLoaderTask *task = malloc(sizeof(WpLoaderTask) + (size_t)g_wp_count * sizeof(WpTaskItem));
        if (task) {
            task->gen = atomic_fetch_add(&g_wp_gen, 1) + 1;
            task->start_idx = g_wp_sel;
            task->count = g_wp_count;
            for (int i = 0; i < g_wp_count; i++) {
                snprintf(task->items[i].path, sizeof(task->items[i].path), "%s", g_wp_items[i].path);
                task->items[i].fsize = g_wp_items[i].fsize;
                task->items[i].fmtime = g_wp_items[i].fmtime;
            }
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            pthread_t th;
            atomic_fetch_add(&g_wp_active_threads, 1);
            if (pthread_create(&th, &attr, wp_loader_main, task) != 0) {
                atomic_fetch_sub(&g_wp_active_threads, 1);
                free(task);
            }
            pthread_attr_destroy(&attr);
        }
    }
}

static double wp_scroll_eased(void) {
    if (!g_wp_scroll.anim) return g_wp_scroll.cur;
    double dur = g_wp_scroll.dur > 0.001 ? g_wp_scroll.dur : 0.22;
    double p = fmax(0.0, fmin(1.0, (anim_now_sec() - g_wp_scroll.t0) / dur));
    return g_wp_scroll.from + (g_wp_scroll.to - g_wp_scroll.from) * ease_out_cubic(p);
}

static void wp_set_sel(int idx) {
    if (g_wp_count <= 0) return;
    if (idx < 0) idx = g_wp_count - 1;
    if (idx >= g_wp_count) idx = 0;
    double cur = wp_scroll_eased();
    g_wp_sel = idx;
    g_wp_scroll.cur = cur;
    g_wp_scroll.from = cur;
    g_wp_scroll.to = (double)idx;
    g_wp_scroll.dur = 0.22;
    g_wp_scroll.t0 = anim_now_sec();
    g_wp_scroll.anim = fabs((double)idx - cur) > 1e-4;
    g_dirty = true;
}

static void wp_move_sel(int delta) {
    wp_set_sel(g_wp_sel + delta);
}

static void wp_sel_last(void) {
    if (g_wp_count > 0)
        wp_set_sel(g_wp_count - 1);
}

static void wp_save_state(const char *path) {
    char buf[520];
    int len = snprintf(buf, sizeof(buf), "%s\n", path);
    if (len <= 0 || len >= (int)sizeof(buf)) return;
    int fd = open(WP_STATE_FILE, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0664);
    if (fd >= 0) {
        size_t off = 0;
        while (off < (size_t)len) {
            ssize_t w = write(fd, buf + off, (size_t)len - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                fprintf(stderr, "fioren-bar: cannot write %s: %s\n", WP_STATE_FILE, strerror(errno));
                break;
            }
            off += (size_t)w;
        }
        close(fd);
    } else {
        fprintf(stderr, "fioren-bar: cannot save %s: %s\n", WP_STATE_FILE, strerror(errno));
    }
}

static void wp_poll_pending_pal(void) {
    char path[512] = "";
    uint32_t *px_copy = NULL;
    size_t npx = (size_t)WP_THUMB_W * (size_t)WP_THUMB_H;
    pthread_mutex_lock(&g_wp_lock);
    if (g_wp_pending_pal_ready && g_wp_pending_pal_path[0]) {
        for (int i = 0; i < g_wp_count; i++) {
            if (!strcmp(g_wp_items[i].path, g_wp_pending_pal_path) &&
                g_wp_items[i].state == WP_READY && g_wp_items[i].px) {
                px_copy = malloc(npx * sizeof(uint32_t));
                if (px_copy) {
                    memcpy(px_copy, g_wp_items[i].px, npx * sizeof(uint32_t));
                    snprintf(path, sizeof(path), "%s", g_wp_items[i].path);
                }
                break;
            }
        }
        g_wp_pending_pal_path[0] = 0;
        g_wp_pending_pal_ready = false;
    }
    pthread_mutex_unlock(&g_wp_lock);
    if (px_copy) {
        pal_refresh_from_argb(path, px_copy, WP_THUMB_W, WP_THUMB_H);
        free(px_copy);
        g_dirty = true;
    }
}

static void wp_apply_selected(void) {
    if (g_wp_count <= 0 || g_wp_sel < 0 || g_wp_sel >= g_wp_count) return;
    int sel = g_wp_sel;
    char path[512];
    snprintf(path, sizeof(path), "%s", g_wp_items[sel].path);
    /* Reject newlines/CR so a crafted wallpaper filename cannot inject extra PIPC commands. */
    if (strpbrk(path, "\r\n") != NULL) return;
    snprintf(g_ipc_wp_path, sizeof(g_ipc_wp_path), "%.383s", path);
    wp_save_state(path);
    ln_free_wp();

    /* Send palette/IPC colors before rootimage; never decode full image on the UI thread.
     * Copy pixels out under lock so palette computation never holds g_wp_lock and cannot
     * race with wp_loader_main finishing in between lock acquisitions. */
    uint32_t *px_copy = NULL;
    size_t npx = (size_t)WP_THUMB_W * (size_t)WP_THUMB_H;
    pthread_mutex_lock(&g_wp_lock);
    if (g_wp_items[sel].state == WP_READY && g_wp_items[sel].px) {
        px_copy = malloc(npx * sizeof(uint32_t));
        if (px_copy) memcpy(px_copy, g_wp_items[sel].px, npx * sizeof(uint32_t));
        g_wp_pending_pal_path[0] = 0;
        g_wp_pending_pal_ready = false;
    }
    pthread_mutex_unlock(&g_wp_lock);

    if (px_copy) {
        pal_refresh_from_argb(path, px_copy, WP_THUMB_W, WP_THUMB_H);
        free(px_copy);
    } else {
        int tw = 0, th = 0;
        uint32_t *tpx = pal_try_load_wp_thumb(path, &tw, &th);
        if (tpx) {
            pal_refresh_from_argb(path, tpx, tw, th);
            free(tpx);
        } else {
            /* Recheck under lock so if wp_loader_main finished while we probed disk,
             * we still mark pending_pal_ready instead of losing the notification. */
            pthread_mutex_lock(&g_wp_lock);
            snprintf(g_wp_pending_pal_path, sizeof(g_wp_pending_pal_path), "%s", path);
            g_wp_pending_pal_ready = (sel < g_wp_count &&
                                      !strcmp(g_wp_items[sel].path, path) &&
                                      g_wp_items[sel].state == WP_READY &&
                                      g_wp_items[sel].px != NULL);
            pthread_mutex_unlock(&g_wp_lock);
        }
    }

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rootimage %s\n", path);
    ipc_send_cmd(cmd);
    g_dirty = true;
}

static cairo_surface_t *wp_item_surface(int i) {
    pthread_mutex_lock(&g_wp_lock);
    if (i < 0 || i >= g_wp_count) {
        pthread_mutex_unlock(&g_wp_lock);
        return NULL;
    }
    if (g_wp_items[i].surf) {
        cairo_surface_t *s = g_wp_items[i].surf;
        pthread_mutex_unlock(&g_wp_lock);
        return s;
    }
    if (g_wp_items[i].state == WP_READY && g_wp_items[i].px) {
        uint32_t *px = g_wp_items[i].px;
        cairo_surface_t *s = cairo_image_surface_create_for_data(
            (unsigned char *)px, CAIRO_FORMAT_ARGB32, WP_THUMB_W, WP_THUMB_H,
            WP_THUMB_W * 4);
        if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(s);
            pthread_mutex_unlock(&g_wp_lock);
            return NULL;
        }
        g_wp_items[i].surf = s;
        pthread_mutex_unlock(&g_wp_lock);
        return s;
    }
    pthread_mutex_unlock(&g_wp_lock);
    return NULL;
}

static void draw_walls_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y, w - 28.0, 1.0);
    cairo_fill(cr);

    /* Mode chips: Apps / Run / Walls / Clip */
    double cx0 = x + 14.0, cy_top = y + 18.0;
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ cx0, cy_top - 9.5, 44.0, 19.0, HIT_LN_APPS, 0 };
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ cx0 + 48.0, cy_top - 9.5, 38.0, 19.0, HIT_LN_RUN, 0 };
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ cx0 + 90.0, cy_top - 9.5, 48.0, 19.0, HIT_LN_WALLS, 0 };
    if (g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ cx0 + 142.0, cy_top - 9.5, 42.0, 19.0, HIT_LN_CLIP, 0 };

    double w_x[4] = { cx0, cx0 + 48.0, cx0 + 90.0, cx0 + 142.0 };
    double w_w[4] = { 44.0, 38.0, 48.0, 42.0 };
    for (int ci = 0; ci < 4; ci++) {
        if (ci == 2) {
            rounded_rect(cr, w_x[ci], cy_top - 9.5, w_w[ci], 19.0, 2.0);
            set_color(cr, with_alpha(g_pal.color12, a));
            cairo_fill(cr);
        }
    }
    draw_ln_text_c(cr, "Apps", g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.6, cx0 + 22.0, cy_top, with_alpha(g_pal.fg, 0.84 * a));
    draw_ln_text_c(cr, "Run", g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.6, cx0 + 67.0, cy_top, with_alpha(g_pal.fg, 0.84 * a));
    draw_ln_text_c(cr, "Walls", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.6, cx0 + 114.0, cy_top, with_alpha(g_pal.color0, a));
    draw_ln_text_c(cr, "Clip", g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.6, cx0 + 163.0, cy_top, with_alpha(g_pal.fg, 0.84 * a));

    if (g_wp_count == 0) {
        draw_ln_text_c(cr, "No wallpapers found", g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                       PANGO_STYLE_NORMAL, 9.6, x + w * 0.5, y + h * 0.55,
                       with_alpha(g_pal.fg, 0.45 * a));
        return;
    }

    char dname[48];
    truncate_utf8_cp(g_wp_items[g_wp_sel].label, dname, sizeof(dname), 28, 25);
    draw_ln_text_r(cr, dname, g_cfg.font_serif, PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC,
                   12.0, x + w - 16.0, cy_top, with_alpha(g_pal.fg, 0.92 * a));

    /* Horizontal filmstrip viewport */
    double strip_x = x + 12.0;
    double strip_w = w - 24.0;
    double strip_cy = y + 96.0;
    double center_x = x + w * 0.5;
    double step_x = 186.0;
    double cur = wp_scroll_eased();

    cairo_save(cr);
    cairo_rectangle(cr, strip_x, y + 32.0, strip_w, 128.0);
    cairo_clip(cr);

    for (int i = 0; i < g_wp_count; i++) {
        double off = (double)i - cur;
        if (fabs(off) > 2.35) continue;
        double dist = fabs(off);
        double focus = dist < 1.0 ? (1.0 - dist) : 0.0;
        double cw = 152.0 + (186.0 - 152.0) * focus;
        double ch = 88.0 + (108.0 - 88.0) * focus;
        double cx = center_x + off * step_x;
        double rx = cx - cw * 0.5;
        double ry = strip_cy - ch * 0.5;
        double alpha = (0.48 + 0.52 * focus) * a;

        if (rx + cw < strip_x - 2.0 || rx > strip_x + strip_w + 2.0) continue;
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ rx, ry, cw, ch, HIT_WP_CARD, i };

        cairo_save(cr);
        rounded_rect(cr, rx, ry, cw, ch, 4.0);
        cairo_clip(cr);
        cairo_surface_t *ts = wp_item_surface(i);
        if (ts) {
            cairo_save(cr);
            cairo_translate(cr, rx, ry);
            cairo_scale(cr, cw / (double)WP_THUMB_W, ch / (double)WP_THUMB_H);
            cairo_set_source_surface(cr, ts, 0, 0);
            cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
            cairo_paint_with_alpha(cr, alpha);
            cairo_restore(cr);
        } else {
            cairo_set_source_rgba(cr, 0.09, 0.09, 0.10, a);
            cairo_paint(cr);
            draw_ln_text_c(cr, "\uf03e", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                           15.0, cx, strip_cy, with_alpha(g_pal.fg, 0.25 * a));
        }
        cairo_restore(cr);

        rounded_rect(cr, rx + 0.5, ry + 0.5, cw - 1.0, ch - 1.0, 4.0);
        if (focus > 0.55) {
            set_color(cr, with_alpha(g_pal.color12, (0.55 + 0.45 * focus) * a));
            cairo_set_line_width(cr, 1.8);
        } else {
            set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
            cairo_set_line_width(cr, 1.0);
        }
        cairo_stroke(cr);
    }

    /* Soft horizontal edge fade matching opaque capsule bg */
    cairo_pattern_t *fl = cairo_pattern_create_linear(strip_x, 0, strip_x + 34.0, 0);
    cairo_pattern_add_color_stop_rgba(fl, 0.0, g_pal.bg.r, g_pal.bg.g, g_pal.bg.b, a);
    cairo_pattern_add_color_stop_rgba(fl, 1.0, g_pal.bg.r, g_pal.bg.g, g_pal.bg.b, 0.0);
    cairo_set_source(cr, fl);
    cairo_rectangle(cr, strip_x, y + 32.0, 34.0, 128.0);
    cairo_fill(cr);
    cairo_pattern_destroy(fl);

    cairo_pattern_t *fr = cairo_pattern_create_linear(strip_x + strip_w - 34.0, 0, strip_x + strip_w, 0);
    cairo_pattern_add_color_stop_rgba(fr, 0.0, g_pal.bg.r, g_pal.bg.g, g_pal.bg.b, 0.0);
    cairo_pattern_add_color_stop_rgba(fr, 1.0, g_pal.bg.r, g_pal.bg.g, g_pal.bg.b, a);
    cairo_set_source(cr, fr);
    cairo_rectangle(cr, strip_x + strip_w - 34.0, y + 32.0, 34.0, 128.0);
    cairo_fill(cr);
    cairo_pattern_destroy(fr);

    cairo_restore(cr);

    /* Footer: active indicator dot + count + hint */
    char cnt[32];
    snprintf(cnt, sizeof(cnt), "%d / %d", g_wp_sel + 1, g_wp_count);
    draw_ln_text_l(cr, "\u2190\u2192  enter apply  tab apps  esc", g_cfg.font_main,
                   PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 8.3, x + 16.0, y + h - 14.0,
                   with_alpha(g_pal.fg, 0.64 * a));
    draw_ln_text_r(cr, cnt, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   8.5, x + w - 16.0, y + h - 14.0, with_alpha(g_pal.fg, 0.80 * a));

    /* Dot strip centered at bottom */
    if (g_wp_count <= 16) {
        double dw = 10.0;
        double dx0 = center_x - (g_wp_count - 1) * dw * 0.5;
        for (int i = 0; i < g_wp_count; i++) {
            bool act = (i == g_wp_sel);
            rounded_rect(cr, dx0 + i * dw - (act ? 5.0 : 2.0), y + h - 16.0,
                         act ? 10.0 : 4.0, 4.0, 2.0);
            set_color(cr, act ? with_alpha(g_pal.color12, a) : with_alpha(g_pal.fg, 0.22 * a));
            cairo_fill(cr);
        }
    }
}

#endif

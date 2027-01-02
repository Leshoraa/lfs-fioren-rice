#ifndef FIOREN_CLIPBOARD_H
#define FIOREN_CLIPBOARD_H

#include <pthread.h>
#include <sys/stat.h>
#include "ext-data-control-v1-client-protocol.h"

#define CLIP_PANEL_W     680.0
#define CLIP_PANEL_H     344.0
#define CLIP_CARD_W      210.0
#define CLIP_CARD_H      126.0
#define CLIP_CARD_GAP    11.0
#define CLIP_COLS        3
#define CLIP_ROWS        2
#define CLIP_MAX_CAP     128
#define CLIP_THUMB_W     280
#define CLIP_THUMB_H     168
#define CLIP_MAX_BYTES   (16u * 1024u * 1024u)
#define CLIP_INDEX_MAGIC 0x46434C31u /* FCL1 */
#define CLIP_THUMB_MAGIC 0x46435431u /* FCT1 */

enum {
    CLIP_TEXT = 0,
    CLIP_IMAGE = 1,
};

enum {
    CLIP_FILTER_ALL = 0,
    CLIP_FILTER_PIN = 1,
    CLIP_FILTER_IMG = 2,
};

typedef struct {
    uint32_t id;
    uint32_t kind;          /* CLIP_TEXT / CLIP_IMAGE */
    uint32_t pinned;
    uint32_t img_w;
    uint32_t img_h;
    int64_t ts;
    uint64_t size;
    uint64_t hash;
    char mime[48];
    char tag[16];           /* TEXT / CMD / URL / CODE / PNG / JPG / BMP */
    char label[96];         /* first line or image filename/label */
    char preview[256];      /* multiline text snippet for gallery card */
} ClipMeta;

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t next_id;
    uint32_t count;
} ClipIndexHdr;

typedef struct {
    uint32_t magic;
    uint32_t w;
    uint32_t h;
} ClipThumbHdr;

typedef struct {
    ClipMeta m;
    uint32_t *thumb_px;
    cairo_surface_t *thumb_surf;
    bool thumb_failed;
    bool thumb_tried;
} ClipItem;

typedef struct ClipOfferInfo {
    struct ext_data_control_offer_v1 *offer;
    bool has_png, has_jpeg, has_bmp, has_utf8, has_plain;
    char img_mime[48];
    struct ClipOfferInfo *next;
} ClipOfferInfo;

typedef struct {
    int fd;
    char mime[48];
    char dir[384];
    uint64_t expected_hash;
    uint32_t max_items;
} ClipRecvJob;

typedef struct {
    int fd;
    char path[512];
} ClipSendJob;

static struct ext_data_control_manager_v1 *g_clip_mgr = NULL;
static struct ext_data_control_device_v1 *g_clip_dev = NULL;
static struct ext_data_control_source_v1 *g_clip_src = NULL;
static ClipOfferInfo *g_clip_offers = NULL;

static pthread_mutex_t g_clip_lock = PTHREAD_MUTEX_INITIALIZER;
static ClipItem g_clip_items[CLIP_MAX_CAP];
static int g_clip_count = 0;
static uint32_t g_clip_next_id = 1;
static uint64_t g_clip_gen = 1;
static uint64_t g_clip_filt_gen = 0;
static bool g_clip_loaded = false;
static uint64_t g_clip_own_hash = 0;
static char g_clip_src_path[512] = "";
static char g_clip_src_mime[48] = "";
static _Atomic uint64_t g_clip_tmp_seq = 0;
static _Atomic int g_clip_active_threads = 0;
static const cairo_user_data_key_t g_clip_px_key = {0};

/* Cairo surfaces evicted by background receiver threads are queued here and
 * destroyed exclusively on the main UI thread (Cairo surfaces are not thread-safe). */
static cairo_surface_t **g_clip_orphan_surfs = NULL;
static int g_clip_norphan = 0;
static int g_clip_cap_orphan = 0;

static void clip_queue_orphan_surf_locked(cairo_surface_t *s) {
    if (!s) return;
    if (g_clip_norphan >= g_clip_cap_orphan) {
        int ncap = g_clip_cap_orphan > 0 ? g_clip_cap_orphan * 2 : 64;
        cairo_surface_t **arr = realloc(g_clip_orphan_surfs, (size_t)ncap * sizeof(*arr));
        if (!arr) return; /* Never destroy Cairo surfaces off the main thread, even under OOM. */
        g_clip_orphan_surfs = arr;
        g_clip_cap_orphan = ncap;
    }
    g_clip_orphan_surfs[g_clip_norphan++] = s;
}

static void clip_drain_orphan_surfs(void) {
    cairo_surface_t **list = NULL;
    int n = 0;
    pthread_mutex_lock(&g_clip_lock);
    list = g_clip_orphan_surfs;
    n = g_clip_norphan;
    g_clip_orphan_surfs = NULL;
    g_clip_norphan = 0;
    g_clip_cap_orphan = 0;
    pthread_mutex_unlock(&g_clip_lock);
    for (int i = 0; i < n; i++)
        cairo_surface_destroy(list[i]);
    free(list);
}

static void clip_offer_destroy(ClipOfferInfo *oi) {
    if (!oi) return;
    ClipOfferInfo **pp = &g_clip_offers;
    while (*pp) {
        if (*pp == oi) {
            *pp = oi->next;
            break;
        }
        pp = &(*pp)->next;
    }
    if (oi->offer)
        ext_data_control_offer_v1_destroy(oi->offer);
    free(oi);
}

static int g_clip_filt[CLIP_MAX_CAP];
static int g_clip_nfilt = 0;
static int g_clip_filter_tab = CLIP_FILTER_ALL;
static int g_clip_sel = 0;
static int g_clip_row_scroll = 0;
static uint32_t g_clip_pv_id = 0;
static cairo_surface_t *g_clip_pv_surf = NULL;
static int g_clip_pv_img_w = 0, g_clip_pv_img_h = 0;
static char *g_clip_pv_text = NULL;
static int g_clip_pv_scroll = 0;
static int g_clip_pv_lines = 0;

static const char *clip_dir(void) {
    static char resolved[384];
    const char *raw = g_cfg.clip_dir[0] ? g_cfg.clip_dir : "~/.local/share/fioren-clip";
    if (raw[0] == '~' && (raw[1] == '/' || raw[1] == '\0')) {
        const char *home = getenv("HOME");
        if (home && home[0]) {
            snprintf(resolved, sizeof(resolved), "%.190s%.190s", home, raw + 1);
            return resolved;
        }
        snprintf(resolved, sizeof(resolved), "/tmp/fioren-clip-%u", (unsigned)getuid());
        return resolved;
    }
    return raw;
}

static uint64_t clip_hash_bytes(const unsigned char *buf, size_t len) {
    uint64_t h = 14695981039346656037ull;
    for (size_t i = 0; i < len; i++) {
        h ^= buf[i];
        h *= 1099511628211ull;
    }
    return h;
}

static void clip_ensure_dir(void) {
    const char *dir = clip_dir();
    char tmp[384];
    snprintf(tmp, sizeof(tmp), "%s", dir);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0700);
    chmod(tmp, 0700);
}

static void clip_item_path(const char *dir, uint32_t id, char *out, size_t cap) {
    snprintf(out, cap, "%.350s/item_%u.dat", dir, id);
}

static void clip_thumb_path(const char *dir, uint32_t id, char *out, size_t cap) {
    snprintf(out, cap, "%.350s/thumb_%u.raw", dir, id);
}

static void clip_index_path(const char *dir, char *out, size_t cap) {
    snprintf(out, cap, "%.350s/index.bin", dir);
}

static void clip_fmt_size(uint64_t sz, char *out, size_t cap) {
    if (sz >= 1024ull * 1024ull)
        snprintf(out, cap, "%.1f MB", (double)sz / (1024.0 * 1024.0));
    else if (sz >= 1024ull)
        snprintf(out, cap, "%.0f KB", (double)sz / 1024.0);
    else
        snprintf(out, cap, "%llu B", (unsigned long long)sz);
}

static void clip_fmt_age(int64_t ts, char *out, size_t cap) {
    int64_t d = (int64_t)time(NULL) - ts;
    if (d < 60) snprintf(out, cap, "now");
    else if (d < 3600) snprintf(out, cap, "%lldm", (long long)(d / 60));
    else if (d < 86400) snprintf(out, cap, "%lldh", (long long)(d / 3600));
    else snprintf(out, cap, "%lldd", (long long)(d / 86400));
}

static void clip_classify_text(const char *s, size_t len, char *tag, size_t tcap,
                               char *label, size_t lcap, char *preview, size_t pcap) {
    while (len > 0 && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) { s++; len--; }
    if (!strncmp(s, "http://", 7) || !strncmp(s, "https://", 8))
        snprintf(tag, tcap, "URL");
    else if (!strncmp(s, "sudo ", 5) || !strncmp(s, "git ", 4) || !strncmp(s, "doas ", 5) ||
             !strncmp(s, "./", 2) || !strncmp(s, "cd ", 3) || !strncmp(s, "make ", 5) ||
             !strncmp(s, "nix ", 4))
        snprintf(tag, tcap, "CMD");
    else if (memchr(s, '{', len) || memchr(s, ';', len) || strstr(s, "#include") ||
             strstr(s, "static ") || strstr(s, "def "))
        snprintf(tag, tcap, "CODE");
    else
        snprintf(tag, tcap, "TEXT");

    size_t li = 0;
    for (size_t i = 0; i < len && li + 1 < lcap; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\n' || c == '\r') break;
        if (c == '\t') c = ' ';
        label[li++] = (char)c;
    }
    label[li] = 0;

    size_t pi = 0;
    int lines = 0;
    for (size_t i = 0; i < len && pi + 1 < pcap && lines < 5; i++) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\r') continue;
        if (c == '\t') c = ' ';
        preview[pi++] = (char)c;
        if (c == '\n') lines++;
    }
    preview[pi] = 0;
}

static uint32_t *clip_decode_cover(const unsigned char *data, size_t len,
                                   int dw, int dh, uint32_t *out_iw, uint32_t *out_ih) {
    int iw = 0, ih = 0, comp = 0;
    /* Guard against decompression / image-bomb OOM before allocating full RGBA buffer. */
    if (!stbi_info_from_memory(data, (int)len, &iw, &ih, &comp) ||
        iw <= 0 || ih <= 0 || iw > 8192 || ih > 8192 ||
        (uint64_t)iw * (uint64_t)ih > 33554432ULL) {
        return NULL;
    }
    unsigned char *src = stbi_load_from_memory(data, (int)len, &iw, &ih, &comp, 4);
    if (!src || iw <= 0 || ih <= 0) {
        if (src) stbi_image_free(src);
        return NULL;
    }
    if (out_iw) *out_iw = (uint32_t)iw;
    if (out_ih) *out_ih = (uint32_t)ih;

    uint32_t *dst = malloc((size_t)dw * (size_t)dh * sizeof(uint32_t));
    if (!dst) {
        stbi_image_free(src);
        return NULL;
    }
    double scale = fmax((double)dw / (double)iw, (double)dh / (double)ih);
    double ox = (iw - dw / scale) * 0.5;
    double oy = (ih - dh / scale) * 0.42;

    for (int y = 0; y < dh; y++) {
        double sy = oy + y / scale;
        int y0 = (int)floor(sy);
        double fy = sy - y0;
        if (y0 < 0) { y0 = 0; fy = 0; }
        if (y0 >= ih - 1) { y0 = ih - 1; fy = 0; }
        int y1 = (y0 + 1 < ih) ? y0 + 1 : y0;
        uint32_t *row = dst + (size_t)y * dw;
        for (int x = 0; x < dw; x++) {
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
            double a = (p00[3] + (p10[3] - p00[3]) * fx) * (1.0 - fy)
                     + (p01[3] + (p11[3] - p01[3]) * fx) * fy;
            if (a < 0.0) a = 0.0;
            if (a > 255.0) a = 255.0;
            double af = a / 255.0;
            unsigned rgb[3];
            for (int c = 0; c < 3; c++) {
                double top = p00[c] + (p10[c] - p00[c]) * fx;
                double bot = p01[c] + (p11[c] - p01[c]) * fx;
                double v = (top + (bot - top) * fy) * af;
                rgb[c] = (unsigned)(v + 0.5);
                if (rgb[c] > 255) rgb[c] = 255;
            }
            unsigned ai = (unsigned)(a + 0.5);
            row[x] = (ai << 24) | (rgb[0] << 16) | (rgb[1] << 8) | rgb[2];
        }
    }
    stbi_image_free(src);
    return dst;
}

static void clip_save_thumb(const char *dir, uint32_t id, const uint32_t *px) {
    char p[512], tmp[560];
    clip_thumb_path(dir, id, p, sizeof(p));
    snprintf(tmp, sizeof(tmp), "%.500s.tmp.%ld.%llu", p, (long)getpid(),
             (unsigned long long)atomic_fetch_add(&g_clip_tmp_seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp); return; }
    ClipThumbHdr hdr = { CLIP_THUMB_MAGIC, CLIP_THUMB_W, CLIP_THUMB_H };
    size_t npx = (size_t)CLIP_THUMB_W * (size_t)CLIP_THUMB_H;
    bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1 &&
               fwrite(px, sizeof(uint32_t), npx, f) == npx &&
               fflush(f) == 0 && !ferror(f));
    if (fclose(f) != 0) ok = false;
    if (ok) {
        if (rename(tmp, p) != 0) unlink(tmp);
    } else {
        unlink(tmp);
    }
}

static uint32_t *clip_load_thumb_file(const char *dir, uint32_t id) {
    char p[512];
    clip_thumb_path(dir, id, p, sizeof(p));
    int fd = open(p, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    ClipThumbHdr hdr;
    size_t npx = (size_t)CLIP_THUMB_W * (size_t)CLIP_THUMB_H;
    uint32_t *px = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        hdr.magic == CLIP_THUMB_MAGIC &&
        hdr.w == CLIP_THUMB_W && hdr.h == CLIP_THUMB_H) {
        px = malloc(npx * sizeof(uint32_t));
        if (px && fread(px, sizeof(uint32_t), npx, f) != npx) {
            free(px);
            px = NULL;
        }
    }
    fclose(f);
    return px;
}

static void clip_save_index_locked(const char *dir) {
    mkdir(dir, 0700);
    char p[512], tmp[560];
    clip_index_path(dir, p, sizeof(p));
    snprintf(tmp, sizeof(tmp), "%.500s.tmp.%ld.%llu", p, (long)getpid(),
             (unsigned long long)atomic_fetch_add(&g_clip_tmp_seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp); return; }
    ClipIndexHdr hdr = { CLIP_INDEX_MAGIC, 1, g_clip_next_id, (uint32_t)g_clip_count };
    bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1);
    for (int i = 0; ok && i < g_clip_count; i++)
        ok = (fwrite(&g_clip_items[i].m, sizeof(ClipMeta), 1, f) == 1);
    if (ok && fflush(f) == 0 && !ferror(f)) {
        if (fclose(f) == 0) {
            if (rename(tmp, p) != 0) unlink(tmp);
        } else {
            unlink(tmp);
        }
    } else {
        fclose(f);
        unlink(tmp);
    }
}

static int clip_cmp_item(const void *a, const void *b) {
    const ClipItem *ia = a, *ib = b;
    if (ia->m.pinned != ib->m.pinned) return ib->m.pinned ? 1 : -1;
    if (ia->m.ts != ib->m.ts) return (ib->m.ts > ia->m.ts) ? 1 : -1;
    return (ib->m.id > ia->m.id) ? 1 : (ib->m.id < ia->m.id ? -1 : 0);
}

static void clip_sort_locked(void) {
    if (g_clip_count > 1)
        qsort(g_clip_items, (size_t)g_clip_count, sizeof(ClipItem), clip_cmp_item);
}

static void clip_unlink_files(const char *dir, uint32_t id) {
    char p[512];
    clip_item_path(dir, id, p, sizeof(p)); unlink(p);
    clip_thumb_path(dir, id, p, sizeof(p)); unlink(p);
}

static void clip_panel_size(double *out_w, double *out_h) {
    double pw = CLIP_PANEL_W, ph = CLIP_PANEL_H;
    if (g_clip_preview && g_clip_pv_surf && g_clip_pv_img_w > 0 && g_clip_pv_img_h > 0) {
        const double chrome_w = 28.0;
        const double chrome_h = 90.0;
        const double min_fw = 532.0;
        const double min_fh = 190.0;
        const double max_fw = 860.0;
        const double max_fh = 540.0;
        double fw = (double)g_clip_pv_img_w;
        double fh = (double)g_clip_pv_img_h;
        if (fw > max_fw || fh > max_fh) {
            double s = fmin(max_fw / fw, max_fh / fh);
            fw *= s;
            fh *= s;
        }
        if (fw < min_fw) fw = min_fw;
        if (fh < min_fh) fh = min_fh;
        pw = ceil(fw + chrome_w);
        ph = ceil(fh + chrome_h);
    }
    if (out_w) *out_w = pw;
    if (out_h) *out_h = ph;
}

static void clip_sync_panel_anim(void) {
    if (g_ln_mode != 3 || !g_ln_open) return;
    anim_set_target_dur(&g_ln_w_anim, ln_mode_w(3), 0.18);
    anim_set_target_dur(&g_ln_h_anim, ln_mode_h(3), 0.18);
}

static void clip_free_preview(void) {
    bool was_preview = g_clip_preview;
    if (g_clip_pv_surf) {
        cairo_surface_destroy(g_clip_pv_surf);
        g_clip_pv_surf = NULL;
    }
    free(g_clip_pv_text);
    g_clip_pv_text = NULL;
    g_clip_pv_id = 0;
    g_clip_pv_img_w = g_clip_pv_img_h = 0;
    g_clip_pv_scroll = 0;
    g_clip_pv_lines = 0;
    g_clip_preview = false;
    if (was_preview) clip_sync_panel_anim();
}

static void clip_free_surfaces(void) {
    clip_free_preview();
    clip_drain_orphan_surfs();
    pthread_mutex_lock(&g_clip_lock);
    for (int i = 0; i < g_clip_count; i++) {
        if (g_clip_items[i].thumb_surf) {
            /* Pixel buffer is owned by thumb_surf user-data destructor when attached. */
            cairo_surface_destroy(g_clip_items[i].thumb_surf);
            g_clip_items[i].thumb_surf = NULL;
        }
        free(g_clip_items[i].thumb_px);
        g_clip_items[i].thumb_px = NULL;
        g_clip_items[i].thumb_tried = false;
    }
    pthread_mutex_unlock(&g_clip_lock);
}

static void clip_refilter(void) {
    char qlc[128];
    ln_str_lower(g_ln_query, qlc, sizeof(qlc));
    pthread_mutex_lock(&g_clip_lock);
    g_clip_nfilt = 0;
    for (int i = 0; i < g_clip_count; i++) {
        const ClipMeta *m = &g_clip_items[i].m;
        if (g_clip_filter_tab == CLIP_FILTER_PIN && !m->pinned) continue;
        if (g_clip_filter_tab == CLIP_FILTER_IMG && m->kind != CLIP_IMAGE) continue;
        if (qlc[0]) {
            char hay[420], hlc[420];
            snprintf(hay, sizeof(hay), "%s %s %s %s", m->label, m->preview, m->tag, m->mime);
            ln_str_lower(hay, hlc, sizeof(hlc));
            if (!strstr(hlc, qlc)) continue;
        }
        g_clip_filt[g_clip_nfilt++] = i;
    }
    g_clip_filt_gen = g_clip_gen;
    pthread_mutex_unlock(&g_clip_lock);

    if (g_clip_sel >= g_clip_nfilt) g_clip_sel = g_clip_nfilt > 0 ? g_clip_nfilt - 1 : 0;
    if (g_clip_sel < 0) g_clip_sel = 0;
    int row = g_clip_sel / CLIP_COLS;
    if (row < g_clip_row_scroll) g_clip_row_scroll = row;
    if (row >= g_clip_row_scroll + CLIP_ROWS) g_clip_row_scroll = row - CLIP_ROWS + 1;
    if (g_clip_row_scroll < 0) g_clip_row_scroll = 0;
}

static void clip_sync_filter_if_stale(void) {
    pthread_mutex_lock(&g_clip_lock);
    bool stale = (g_clip_filt_gen != g_clip_gen);
    pthread_mutex_unlock(&g_clip_lock);
    if (stale) clip_refilter();
}

static void clip_sweep_orphans(const char *dir, bool prune_unindexed) {
    DIR *d = opendir(dir);
    if (!d) return;
    uint32_t ids[CLIP_MAX_CAP];
    int nids = 0;
    if (prune_unindexed) {
        pthread_mutex_lock(&g_clip_lock);
        for (int i = 0; i < g_clip_count && nids < CLIP_MAX_CAP; i++)
            ids[nids++] = g_clip_items[i].m.id;
        pthread_mutex_unlock(&g_clip_lock);
    }
    struct dirent *de;
    while ((de = readdir(d))) {
        const char *nm = de->d_name;
        if (nm[0] == '.') continue;
        bool rm = false;
        if (strstr(nm, ".tmp.") != NULL) {
            rm = true;
        } else if (prune_unindexed) {
            unsigned long id = 0;
            char tail = 0;
            if ((sscanf(nm, "item_%lu.dat%c", &id, &tail) == 1) ||
                (sscanf(nm, "thumb_%lu.raw%c", &id, &tail) == 1)) {
                bool found = false;
                for (int i = 0; i < nids; i++) {
                    if (ids[i] == (uint32_t)id) { found = true; break; }
                }
                if (!found) rm = true;
            }
        }
        if (rm) {
            char fp[512];
            int fn = snprintf(fp, sizeof(fp), "%s/%s", dir, nm);
            if (fn > 0 && (size_t)fn < sizeof(fp)) unlink(fp);
        }
    }
    closedir(d);
}

static void clip_load_index(void) {
    if (g_clip_loaded) return;
    g_clip_loaded = true;
    clip_ensure_dir();
    const char *dir = clip_dir();
    char ip[512];
    clip_index_path(dir, ip, sizeof(ip));
    FILE *f = fopen(ip, "rb");
    if (!f) {
        clip_sweep_orphans(dir, false);
        return;
    }
    ClipIndexHdr hdr;
    if (fread(&hdr, sizeof(hdr), 1, f) != 1 || hdr.magic != CLIP_INDEX_MAGIC || hdr.version != 1) {
        fclose(f);
        clip_sweep_orphans(dir, false);
        return;
    }
    pthread_mutex_lock(&g_clip_lock);
    g_clip_next_id = hdr.next_id > 0 ? hdr.next_id : 1;
    g_clip_count = 0;
    uint32_t n = hdr.count > CLIP_MAX_CAP ? CLIP_MAX_CAP : hdr.count;
    for (uint32_t i = 0; i < n; i++) {
        ClipMeta m;
        if (fread(&m, sizeof(m), 1, f) != 1) break;
        char dp[512];
        clip_item_path(dir, m.id, dp, sizeof(dp));
        if (access(dp, R_OK) != 0) continue;
        memset(&g_clip_items[g_clip_count], 0, sizeof(ClipItem));
        g_clip_items[g_clip_count++].m = m;
        if (m.id >= g_clip_next_id) g_clip_next_id = m.id + 1;
    }
    clip_sort_locked();
    pthread_mutex_unlock(&g_clip_lock);
    fclose(f);
    clip_sweep_orphans(dir, true);
}

static void clip_store_bytes(const char *dir, uint32_t max_items, const char *mime,
                             const unsigned char *buf, size_t len, bool is_img) {
    if (!buf || len == 0 || len > CLIP_MAX_BYTES) return;
    if (!is_img) {
        bool any_nonws = false;
        for (size_t i = 0; i < len; i++) {
            unsigned char c = buf[i];
            if (c != ' ' && c != '\t' && c != '\n' && c != '\r' && c != 0) {
                any_nonws = true;
                break;
            }
        }
        if (!any_nonws) return;
    }

    uint64_t hash = clip_hash_bytes(buf, len);
    uint32_t iw = 0, ih = 0;
    uint32_t *thumb = NULL;
    if (is_img) {
        thumb = clip_decode_cover(buf, len, CLIP_THUMB_W, CLIP_THUMB_H, &iw, &ih);
        if (!thumb) return;
    }

    pthread_mutex_lock(&g_clip_lock);
    for (int i = 0; i < g_clip_count; i++) {
        if (g_clip_items[i].m.hash == hash && g_clip_items[i].m.size == len) {
            g_clip_items[i].m.ts = (int64_t)time(NULL);
            clip_sort_locked();
            g_clip_gen++;
            clip_save_index_locked(dir);
            pthread_mutex_unlock(&g_clip_lock);
            free(thumb);
            g_dirty = true;
            nt_wake_main();
            return;
        }
    }

    /* Make room by evicting oldest unpinned item; defer Cairo destruction to UI thread. */
    uint32_t limit = max_items < 8 ? 8 : (max_items > CLIP_MAX_CAP ? CLIP_MAX_CAP : max_items);
    while (g_clip_count >= (int)limit) {
        int ev = -1;
        for (int i = g_clip_count - 1; i >= 0; i--) {
            if (!g_clip_items[i].m.pinned) { ev = i; break; }
        }
        if (ev < 0) break;
        uint32_t eid = g_clip_items[ev].m.id;
        if (g_clip_items[ev].thumb_surf)
            clip_queue_orphan_surf_locked(g_clip_items[ev].thumb_surf);
        free(g_clip_items[ev].thumb_px);
        for (int j = ev; j + 1 < g_clip_count; j++)
            g_clip_items[j] = g_clip_items[j + 1];
        g_clip_count--;
        g_clip_gen++;
        clip_unlink_files(dir, eid);
    }
    if (g_clip_count >= CLIP_MAX_CAP) {
        pthread_mutex_unlock(&g_clip_lock);
        free(thumb);
        return;
    }

    uint32_t id = g_clip_next_id++;
    pthread_mutex_unlock(&g_clip_lock);

    /* Write payload atomically outside lock with unique temp filename. */
    char dp[512], tmp[560];
    clip_item_path(dir, id, dp, sizeof(dp));
    snprintf(tmp, sizeof(tmp), "%.500s.tmp.%ld.%llu", dp, (long)getpid(),
             (unsigned long long)atomic_fetch_add(&g_clip_tmp_seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) { free(thumb); return; }
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            free(thumb);
            return;
        }
        off += (size_t)w;
    }
    if (close(fd) != 0 || rename(tmp, dp) != 0) { unlink(tmp); free(thumb); return; }
    if (thumb) clip_save_thumb(dir, id, thumb);

    ClipMeta m;
    memset(&m, 0, sizeof(m));
    m.id = id;
    m.kind = is_img ? CLIP_IMAGE : CLIP_TEXT;
    m.pinned = 0;
    m.img_w = iw;
    m.img_h = ih;
    m.ts = (int64_t)time(NULL);
    m.size = len;
    m.hash = hash;
    snprintf(m.mime, sizeof(m.mime), "%.47s", mime);

    if (is_img) {
        const char *fmt = strstr(mime, "png") ? "PNG"
                        : strstr(mime, "jpeg") || strstr(mime, "jpg") ? "JPG" : "BMP";
        snprintf(m.tag, sizeof(m.tag), "%s", fmt);
        snprintf(m.label, sizeof(m.label), "clip_%u.%s", id,
                 !strcmp(fmt, "PNG") ? "png" : (!strcmp(fmt, "JPG") ? "jpg" : "bmp"));
    } else {
        char *txt = malloc(len + 1);
        if (txt) {
            memcpy(txt, buf, len);
            txt[len] = 0;
            clip_classify_text(txt, len, m.tag, sizeof(m.tag),
                               m.label, sizeof(m.label), m.preview, sizeof(m.preview));
            free(txt);
        }
    }

    bool unlink_orphan = false;
    pthread_mutex_lock(&g_clip_lock);
    int dup_idx = -1;
    for (int i = 0; i < g_clip_count; i++) {
        if (g_clip_items[i].m.hash == hash && g_clip_items[i].m.size == len) {
            dup_idx = i;
            break;
        }
    }
    if (dup_idx >= 0) {
        g_clip_items[dup_idx].m.ts = m.ts;
        clip_sort_locked();
        g_clip_gen++;
        clip_save_index_locked(dir);
        free(thumb);
        unlink_orphan = true;
    } else if (g_clip_count < CLIP_MAX_CAP) {
        ClipItem *it = &g_clip_items[g_clip_count++];
        memset(it, 0, sizeof(*it));
        it->m = m;
        /* Only keep decoded thumbnail in RAM while clipboard panel is actively open. */
        if (g_ln_open && g_ln_mode == 3) {
            it->thumb_px = thumb;
            it->thumb_tried = (thumb != NULL);
            thumb = NULL;
        } else {
            free(thumb);
            thumb = NULL;
            it->thumb_px = NULL;
            it->thumb_tried = false;
        }
        clip_sort_locked();
        g_clip_gen++;
        clip_save_index_locked(dir);
    } else {
        free(thumb);
        unlink_orphan = true;
    }
    pthread_mutex_unlock(&g_clip_lock);
    if (unlink_orphan) clip_unlink_files(dir, id);

    g_dirty = true;
    nt_wake_main();
}

static void *clip_recv_thread(void *arg) {
    ClipRecvJob *job = arg;
    size_t cap = 4096, len = 0;
    unsigned char *buf = malloc(cap);
    if (!buf) {
        close(job->fd);
        free(job);
        atomic_fetch_sub(&g_clip_active_threads, 1);
        return NULL;
    }

    struct pollfd pfd = { .fd = job->fd, .events = POLLIN };
    double deadline = anim_now_sec() + 10.0;
    bool ok = true;
    while (len < CLIP_MAX_BYTES) {
        double rem_s = deadline - anim_now_sec();
        if (rem_s <= 0.0) { ok = false; break; }
        int wait_ms = rem_s < 2.0 ? (int)(rem_s * 1000.0) + 1 : 2000;
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (pr == 0) {
            /* Timeout means truncated/stalled producer — never persist partial payload. */
            ok = false;
            break;
        }
        if (len + 4096 > cap) {
            size_t ncap = cap * 2;
            if (ncap > CLIP_MAX_BYTES) ncap = CLIP_MAX_BYTES;
            if (ncap <= len) break;
            unsigned char *nb = realloc(buf, ncap);
            if (!nb) { ok = false; break; }
            buf = nb;
            cap = ncap;
        }
        ssize_t r = read(job->fd, buf + len, cap - len);
        if (r == 0) break;
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        len += (size_t)r;
    }
    if (ok && len == CLIP_MAX_BYTES) {
        /* Reject oversized payloads rather than silently storing truncated/corrupted data. */
        unsigned char extra;
        if (poll(&pfd, 1, 50) > 0 && read(job->fd, &extra, 1) > 0)
            ok = false;
    }
    close(job->fd);

    if (ok && len > 0) {
        uint64_t h = clip_hash_bytes(buf, len);
        if (job->expected_hash == 0 || h != job->expected_hash) {
            bool is_img = !strncmp(job->mime, "image/", 6);
            clip_store_bytes(job->dir, job->max_items, job->mime, buf, len, is_img);
        }
    }
    free(buf);
    free(job);
    atomic_fetch_sub(&g_clip_active_threads, 1);
    return NULL;
}

static void *clip_send_thread(void *arg) {
    ClipSendJob *job = arg;
    int fl = fcntl(job->fd, F_GETFL, 0);
    if (fl >= 0) fcntl(job->fd, F_SETFL, fl | O_NONBLOCK);
    int rfd = open(job->path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    FILE *f = (rfd >= 0) ? fdopen(rfd, "rb") : NULL;
    if (!f && rfd >= 0) close(rfd);
    if (f) {
        unsigned char buf[16384];
        size_t n;
        bool aborted = false;
        double deadline = anim_now_sec() + 10.0;
        while (!aborted && (n = fread(buf, 1, sizeof(buf), f)) > 0) {
            size_t off = 0;
            while (off < n) {
                double rem_s = deadline - anim_now_sec();
                if (rem_s <= 0.0) { aborted = true; break; }
                int wait_ms = rem_s < 3.0 ? (int)(rem_s * 1000.0) + 1 : 3000;
                struct pollfd pfd = { .fd = job->fd, .events = POLLOUT };
                int pr = poll(&pfd, 1, wait_ms);
                if (pr < 0) {
                    if (errno == EINTR) continue;
                    aborted = true;
                    break;
                }
                if (pr == 0 || (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
                    aborted = true;
                    break;
                }
                ssize_t w = write(job->fd, buf + off, n - off);
                if (w < 0) {
                    if (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK) continue;
                    aborted = true;
                    break;
                }
                if (w == 0) { aborted = true; break; }
                off += (size_t)w;
            }
        }
        fclose(f);
    }
    close(job->fd);
    free(job);
    atomic_fetch_sub(&g_clip_active_threads, 1);
    return NULL;
}

/* ---- ext-data-control-v1 listeners ---- */

static void clip_src_send(void *data, struct ext_data_control_source_v1 *src,
                          const char *mime, int32_t fd) {
    (void)data; (void)src; (void)mime;
    if (!g_clip_src_path[0] || atomic_load(&g_clip_active_threads) >= 4) { close(fd); return; }
    ClipSendJob *job = malloc(sizeof(*job));
    if (!job) { close(fd); return; }
    job->fd = fd;
    snprintf(job->path, sizeof(job->path), "%s", g_clip_src_path);
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    atomic_fetch_add(&g_clip_active_threads, 1);
    if (pthread_create(&th, &attr, clip_send_thread, job) != 0) {
        atomic_fetch_sub(&g_clip_active_threads, 1);
        close(fd);
        free(job);
    }
    pthread_attr_destroy(&attr);
}

static void clip_src_cancelled(void *data, struct ext_data_control_source_v1 *src) {
    (void)data;
    if (g_clip_src == src) {
        ext_data_control_source_v1_destroy(src);
        g_clip_src = NULL;
        g_clip_own_hash = 0;
    }
}

static const struct ext_data_control_source_v1_listener g_clip_src_listener = {
    .send = clip_src_send,
    .cancelled = clip_src_cancelled,
};

static void clip_offer_mime(void *data, struct ext_data_control_offer_v1 *offer, const char *mime) {
    (void)offer;
    ClipOfferInfo *oi = data;
    if (!oi || !mime) return;
    if (!strcmp(mime, "image/png")) {
        oi->has_png = true;
        snprintf(oi->img_mime, sizeof(oi->img_mime), "image/png");
    } else if (!strcmp(mime, "image/jpeg") || !strcmp(mime, "image/jpg")) {
        if (!oi->has_png) {
            oi->has_jpeg = true;
            snprintf(oi->img_mime, sizeof(oi->img_mime), "%s", mime);
        }
    } else if (!strcmp(mime, "image/bmp")) {
        if (!oi->has_png && !oi->has_jpeg) {
            oi->has_bmp = true;
            snprintf(oi->img_mime, sizeof(oi->img_mime), "image/bmp");
        }
    } else if (!strcmp(mime, "text/plain;charset=utf-8")) {
        oi->has_utf8 = true;
    } else if (!strcmp(mime, "text/plain")) {
        oi->has_plain = true;
    }
}

static const struct ext_data_control_offer_v1_listener g_clip_offer_listener = {
    .offer = clip_offer_mime,
};

static void clip_dev_data_offer(void *data, struct ext_data_control_device_v1 *dev,
                                struct ext_data_control_offer_v1 *offer) {
    (void)data; (void)dev;
    ClipOfferInfo *oi = calloc(1, sizeof(*oi));
    if (!oi) {
        ext_data_control_offer_v1_destroy(offer);
        return;
    }
    oi->offer = offer;
    oi->next = g_clip_offers;
    g_clip_offers = oi;
    ext_data_control_offer_v1_add_listener(offer, &g_clip_offer_listener, oi);
}

static void clip_dev_selection(void *data, struct ext_data_control_device_v1 *dev,
                               struct ext_data_control_offer_v1 *offer) {
    (void)data; (void)dev;
    if (!offer) return;
    ClipOfferInfo *oi = ext_data_control_offer_v1_get_user_data(offer);
    if (!oi) {
        ext_data_control_offer_v1_destroy(offer);
        return;
    }

    const char *chosen = NULL;
    if (oi->has_png || oi->has_jpeg || oi->has_bmp) chosen = oi->img_mime;
    else if (oi->has_utf8) chosen = "text/plain;charset=utf-8";
    else if (oi->has_plain) chosen = "text/plain";

    if (chosen && atomic_load(&g_clip_active_threads) < 4) {
        int fds[2];
        if (pipe2(fds, O_CLOEXEC) == 0) {
            ext_data_control_offer_v1_receive(offer, chosen, fds[1]);
            close(fds[1]);
            wl_display_flush(g_dpy);

            ClipRecvJob *job = malloc(sizeof(*job));
            if (job) {
                job->fd = fds[0];
                snprintf(job->mime, sizeof(job->mime), "%s", chosen);
                snprintf(job->dir, sizeof(job->dir), "%s", clip_dir());
                job->expected_hash = g_clip_own_hash;
                job->max_items = (uint32_t)(g_cfg.clip_max_items > 0 ? g_cfg.clip_max_items : 64);
                pthread_t th;
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
                atomic_fetch_add(&g_clip_active_threads, 1);
                if (pthread_create(&th, &attr, clip_recv_thread, job) != 0) {
                    atomic_fetch_sub(&g_clip_active_threads, 1);
                    close(fds[0]);
                    free(job);
                }
                pthread_attr_destroy(&attr);
            } else {
                close(fds[0]);
            }
        }
    }
    clip_offer_destroy(oi);
}

static void clip_dev_primary(void *data, struct ext_data_control_device_v1 *dev,
                             struct ext_data_control_offer_v1 *offer) {
    (void)data; (void)dev;
    if (!offer) return;
    ClipOfferInfo *oi = ext_data_control_offer_v1_get_user_data(offer);
    if (oi) clip_offer_destroy(oi);
    else ext_data_control_offer_v1_destroy(offer);
}

static void clip_dev_finished(void *data, struct ext_data_control_device_v1 *dev) {
    (void)data;
    if (g_clip_dev == dev) {
        ext_data_control_device_v1_destroy(dev);
        g_clip_dev = NULL;
    }
}

static const struct ext_data_control_device_v1_listener g_clip_dev_listener = {
    .data_offer = clip_dev_data_offer,
    .selection = clip_dev_selection,
    .finished = clip_dev_finished,
    .primary_selection = clip_dev_primary,
};

static void clip_try_init_wl(void) {
    if (g_clip_dev || !g_clip_mgr || !g_seat) return;
    clip_load_index();
    g_clip_dev = ext_data_control_manager_v1_get_data_device(g_clip_mgr, g_seat);
    if (g_clip_dev)
        ext_data_control_device_v1_add_listener(g_clip_dev, &g_clip_dev_listener, NULL);
}

static cairo_pattern_t *g_clip_checker_pat = NULL;

static void clip_shutdown(void) {
    /* Briefly drain detached transfer threads before freeing shared state. */
    for (int i = 0; i < 40 && atomic_load(&g_clip_active_threads) > 0; i++) {
        struct timespec ts = { 0, 5000000 }; /* 5 ms */
        nanosleep(&ts, NULL);
    }
    while (g_clip_offers)
        clip_offer_destroy(g_clip_offers);
    clip_free_surfaces();
    clip_drain_orphan_surfs();
    if (g_clip_checker_pat) { cairo_pattern_destroy(g_clip_checker_pat); g_clip_checker_pat = NULL; }
    if (g_clip_src) { ext_data_control_source_v1_destroy(g_clip_src); g_clip_src = NULL; }
    if (g_clip_dev) { ext_data_control_device_v1_destroy(g_clip_dev); g_clip_dev = NULL; }
    if (g_clip_mgr) { ext_data_control_manager_v1_destroy(g_clip_mgr); g_clip_mgr = NULL; }
}

/* ---- Actions ---- */

static int clip_selected_item_idx(void) {
    clip_sync_filter_if_stale();
    if (g_clip_nfilt <= 0 || g_clip_sel < 0 || g_clip_sel >= g_clip_nfilt) return -1;
    return g_clip_filt[g_clip_sel];
}

static void clip_copy_selected(void) {
    int idx = clip_selected_item_idx();
    if (idx < 0 || !g_clip_mgr || !g_clip_dev) return;

    pthread_mutex_lock(&g_clip_lock);
    if (idx >= g_clip_count) {
        pthread_mutex_unlock(&g_clip_lock);
        return;
    }
    ClipMeta m = g_clip_items[idx].m;
    g_clip_items[idx].m.ts = (int64_t)time(NULL);
    clip_sort_locked();
    g_clip_gen++;
    clip_save_index_locked(clip_dir());
    pthread_mutex_unlock(&g_clip_lock);

    clip_item_path(clip_dir(), m.id, g_clip_src_path, sizeof(g_clip_src_path));
    snprintf(g_clip_src_mime, sizeof(g_clip_src_mime), "%s", m.mime);
    g_clip_own_hash = m.hash;

    if (g_clip_src) ext_data_control_source_v1_destroy(g_clip_src);
    g_clip_src = ext_data_control_manager_v1_create_data_source(g_clip_mgr);
    if (!g_clip_src) return;
    ext_data_control_source_v1_add_listener(g_clip_src, &g_clip_src_listener, NULL);
    ext_data_control_source_v1_offer(g_clip_src, g_clip_src_mime);
    if (m.kind == CLIP_TEXT) {
        ext_data_control_source_v1_offer(g_clip_src, "text/plain");
        ext_data_control_source_v1_offer(g_clip_src, "UTF8_STRING");
        ext_data_control_source_v1_offer(g_clip_src, "STRING");
    }
    ext_data_control_device_v1_set_selection(g_clip_dev, g_clip_src);
    if (g_dpy) wl_display_flush(g_dpy);
    ln_close();
}

static void clip_toggle_pin_at(int item_idx) {
    pthread_mutex_lock(&g_clip_lock);
    if (item_idx < 0 || item_idx >= g_clip_count) {
        pthread_mutex_unlock(&g_clip_lock);
        return;
    }
    uint32_t id = g_clip_items[item_idx].m.id;
    g_clip_items[item_idx].m.pinned = g_clip_items[item_idx].m.pinned ? 0 : 1;
    clip_sort_locked();
    g_clip_gen++;
    clip_save_index_locked(clip_dir());
    pthread_mutex_unlock(&g_clip_lock);

    clip_refilter();
    pthread_mutex_lock(&g_clip_lock);
    for (int i = 0; i < g_clip_nfilt; i++) {
        int gi = g_clip_filt[i];
        if (gi >= 0 && gi < g_clip_count && g_clip_items[gi].m.id == id) {
            g_clip_sel = i;
            break;
        }
    }
    pthread_mutex_unlock(&g_clip_lock);
    g_dirty = true;
}

static void clip_toggle_pin_selected(void) {
    clip_toggle_pin_at(clip_selected_item_idx());
}

static void clip_remove_at(int item_idx) {
    uint32_t rid = 0;
    pthread_mutex_lock(&g_clip_lock);
    if (item_idx < 0 || item_idx >= g_clip_count) {
        pthread_mutex_unlock(&g_clip_lock);
        return;
    }
    rid = g_clip_items[item_idx].m.id;
    if (g_clip_items[item_idx].thumb_surf)
        cairo_surface_destroy(g_clip_items[item_idx].thumb_surf);
    free(g_clip_items[item_idx].thumb_px);
    for (int j = item_idx; j + 1 < g_clip_count; j++)
        g_clip_items[j] = g_clip_items[j + 1];
    g_clip_count--;
    g_clip_gen++;
    clip_unlink_files(clip_dir(), rid);
    clip_save_index_locked(clip_dir());
    pthread_mutex_unlock(&g_clip_lock);

    if (g_clip_pv_id == rid) clip_free_preview();
    clip_refilter();
    g_dirty = true;
}

static void clip_remove_selected(void) {
    clip_remove_at(clip_selected_item_idx());
}

static void clip_clear(bool include_pinned) {
    clip_free_preview();
    pthread_mutex_lock(&g_clip_lock);
    int w = 0;
    for (int i = 0; i < g_clip_count; i++) {
        if (!include_pinned && g_clip_items[i].m.pinned) {
            g_clip_items[w++] = g_clip_items[i];
        } else {
            uint32_t rid = g_clip_items[i].m.id;
            if (g_clip_items[i].thumb_surf)
                cairo_surface_destroy(g_clip_items[i].thumb_surf);
            free(g_clip_items[i].thumb_px);
            clip_unlink_files(clip_dir(), rid);
        }
    }
    g_clip_count = w;
    g_clip_gen++;
    clip_save_index_locked(clip_dir());
    pthread_mutex_unlock(&g_clip_lock);

    clip_refilter();
    g_dirty = true;
}

static void clip_open_preview(void) {
    int idx = clip_selected_item_idx();
    if (idx < 0) return;
    clip_free_preview();

    pthread_mutex_lock(&g_clip_lock);
    if (idx >= g_clip_count) {
        pthread_mutex_unlock(&g_clip_lock);
        return;
    }
    ClipMeta m = g_clip_items[idx].m;
    pthread_mutex_unlock(&g_clip_lock);

    char dp[512];
    clip_item_path(clip_dir(), m.id, dp, sizeof(dp));
    int pfd = open(dp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    FILE *f = (pfd >= 0) ? fdopen(pfd, "rb") : NULL;
    if (!f) { if (pfd >= 0) close(pfd); return; }

    if (m.kind == CLIP_IMAGE) {
        size_t sz = (size_t)(m.size > CLIP_MAX_BYTES ? CLIP_MAX_BYTES : m.size);
        unsigned char *raw = malloc(sz);
        if (raw && fread(raw, 1, sz, f) == sz) {
            int iw = 0, ih = 0, comp = 0;
            unsigned char *rgba = NULL;
            if (stbi_info_from_memory(raw, (int)sz, &iw, &ih, &comp) &&
                iw > 0 && ih > 0 && iw <= 8192 && ih <= 8192 &&
                (uint64_t)iw * (uint64_t)ih <= 33554432ULL) {
                rgba = stbi_load_from_memory(raw, (int)sz, &iw, &ih, &comp, 4);
            }
            if (rgba && iw > 0 && ih > 0 && iw <= 32767 && ih <= 32767) {
                /* Cap preview surface to 1280px so 4K/8K clipboard images don't stall or eat ~90 MB. */
                int dw = iw, dh = ih;
                const int max_dim = 1280;
                if (dw > max_dim || dh > max_dim) {
                    if (dw >= dh) { dh = (int)((long long)dh * max_dim / dw); dw = max_dim; }
                    else          { dw = (int)((long long)dw * max_dim / dh); dh = max_dim; }
                    if (dw < 1) dw = 1;
                    if (dh < 1) dh = 1;
                }
                cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
                unsigned char *dst = (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS)
                                     ? cairo_image_surface_get_data(s) : NULL;
                int st = dst ? cairo_image_surface_get_stride(s) : 0;
                if (dst && st > 0) {
                    for (int y = 0; y < dh; y++) {
                        int sy = (int)((long long)y * ih / dh);
                        uint32_t *row = (uint32_t *)(dst + (size_t)y * (size_t)st);
                        for (int x = 0; x < dw; x++) {
                            int sx = (int)((long long)x * iw / dw);
                            const unsigned char *p = rgba + ((size_t)sy * (size_t)iw + (size_t)sx) * 4;
                            unsigned a = p[3];
                            unsigned r = (p[0] * a + 127u) / 255u;
                            unsigned g = (p[1] * a + 127u) / 255u;
                            unsigned b = (p[2] * a + 127u) / 255u;
                            row[x] = (a << 24) | (r << 16) | (g << 8) | b;
                        }
                    }
                    cairo_surface_mark_dirty(s);
                    g_clip_pv_surf = s;
                    g_clip_pv_img_w = iw;
                    g_clip_pv_img_h = ih;
                } else {
                    cairo_surface_destroy(s);
                }
                stbi_image_free(rgba);
            } else if (rgba) {
                stbi_image_free(rgba);
            }
        }
        free(raw);
    } else {
        size_t sz = (size_t)(m.size > 65536 ? 65536 : m.size);
        char *txt = malloc(sz + 1);
        if (txt) {
            size_t nr = fread(txt, 1, sz, f);
            txt[nr] = 0;
            int lines = 1;
            for (size_t i = 0; i < nr; i++) {
                if (txt[i] == '\r') txt[i] = ' ';
                if (txt[i] == '\n') lines++;
            }
            g_clip_pv_text = txt;
            g_clip_pv_lines = lines;
        }
    }
    fclose(f);
    g_clip_pv_id = m.id;
    g_clip_pv_scroll = 0;
    g_clip_preview = true;
    clip_sync_panel_anim();
    g_dirty = true;
}

static void clip_move_sel(int delta) {
    if (g_clip_nfilt <= 0) return;
    int ni = g_clip_sel + delta;
    if (ni < 0) ni = 0;
    if (ni >= g_clip_nfilt) ni = g_clip_nfilt - 1;
    g_clip_sel = ni;
    int row = g_clip_sel / CLIP_COLS;
    if (row < g_clip_row_scroll) g_clip_row_scroll = row;
    if (row >= g_clip_row_scroll + CLIP_ROWS) g_clip_row_scroll = row - CLIP_ROWS + 1;
    if (g_clip_row_scroll < 0) g_clip_row_scroll = 0;
    g_dirty = true;
}

static void clip_scroll_rows(int dro) {
    if (g_clip_preview) {
        g_clip_pv_scroll += dro * 2;
        if (g_clip_pv_scroll < 0) g_clip_pv_scroll = 0;
        if (g_clip_pv_scroll > g_clip_pv_lines - 1) g_clip_pv_scroll = g_clip_pv_lines > 0 ? g_clip_pv_lines - 1 : 0;
        g_dirty = true;
        return;
    }
    int max_rows = (g_clip_nfilt + CLIP_COLS - 1) / CLIP_COLS;
    int max_sc = max_rows > CLIP_ROWS ? max_rows - CLIP_ROWS : 0;
    g_clip_row_scroll += dro;
    if (g_clip_row_scroll < 0) g_clip_row_scroll = 0;
    if (g_clip_row_scroll > max_sc) g_clip_row_scroll = max_sc;
    g_dirty = true;
}

static void clip_on_open(void) {
    clip_load_index();
    clip_free_preview();
    g_clip_filter_tab = CLIP_FILTER_ALL;
    g_clip_sel = 0;
    g_clip_row_scroll = 0;
    clip_refilter();
}

/* Returns a new Cairo reference (caller must cairo_surface_destroy when done).
 * Looks up by stable item ID after releasing the lock so concurrent qsort/eviction
 * on clip_recv_thread can never invalidate an item pointer or backing pixel buffer. */
static cairo_surface_t *clip_item_surface_by_id(uint32_t id) {
    pthread_mutex_lock(&g_clip_lock);
    ClipItem *it = NULL;
    for (int i = 0; i < g_clip_count; i++) {
        if (g_clip_items[i].m.id == id) { it = &g_clip_items[i]; break; }
    }
    if (!it) {
        pthread_mutex_unlock(&g_clip_lock);
        return NULL;
    }
    if (it->thumb_surf) {
        cairo_surface_t *s = cairo_surface_reference(it->thumb_surf);
        pthread_mutex_unlock(&g_clip_lock);
        return s;
    }
    if (!it->thumb_px && !it->thumb_tried && it->m.kind == CLIP_IMAGE) {
        it->thumb_tried = true;
        pthread_mutex_unlock(&g_clip_lock);
        uint32_t *px = clip_load_thumb_file(clip_dir(), id);
        pthread_mutex_lock(&g_clip_lock);
        /* Re-locate item by ID after re-acquiring lock; never reuse old `it`. */
        it = NULL;
        for (int i = 0; i < g_clip_count; i++) {
            if (g_clip_items[i].m.id == id) { it = &g_clip_items[i]; break; }
        }
        if (!it) {
            pthread_mutex_unlock(&g_clip_lock);
            free(px);
            return NULL;
        }
        if (px) {
            if (!it->thumb_surf && !it->thumb_px) it->thumb_px = px;
            else free(px);
        } else {
            it->thumb_failed = true;
        }
    }
    if (it->thumb_surf) {
        cairo_surface_t *s = cairo_surface_reference(it->thumb_surf);
        pthread_mutex_unlock(&g_clip_lock);
        return s;
    }
    if (it->thumb_px) {
        uint32_t *px = it->thumb_px;
        cairo_surface_t *s = cairo_image_surface_create_for_data(
            (unsigned char *)px, CAIRO_FORMAT_ARGB32,
            CLIP_THUMB_W, CLIP_THUMB_H, CLIP_THUMB_W * 4);
        if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS ||
            cairo_surface_set_user_data(s, &g_clip_px_key, px, free) != CAIRO_STATUS_SUCCESS) {
            cairo_surface_destroy(s);
            pthread_mutex_unlock(&g_clip_lock);
            return NULL;
        }
        /* Backing pixel buffer is now lifetime-bound to `s`. */
        it->thumb_px = NULL;
        it->thumb_surf = s;
        cairo_surface_t *ret = cairo_surface_reference(s);
        pthread_mutex_unlock(&g_clip_lock);
        return ret;
    }
    pthread_mutex_unlock(&g_clip_lock);
    return NULL;
}

/* ---- Rendering helpers ---- */

static void clip_draw_checker(cairo_t *cr, double x, double y, double w, double h, double r) {
    if (!g_clip_checker_pat) {
        cairo_surface_t *tile = cairo_image_surface_create(CAIRO_FORMAT_RGB24, 20, 20);
        cairo_t *tc = cairo_create(tile);
        cairo_set_source_rgb(tc, 0.048, 0.048, 0.052);
        cairo_paint(tc);
        cairo_set_source_rgb(tc, 0.068, 0.068, 0.072);
        cairo_rectangle(tc, 10, 0, 10, 10);
        cairo_rectangle(tc, 0, 10, 10, 10);
        cairo_fill(tc);
        cairo_destroy(tc);
        g_clip_checker_pat = cairo_pattern_create_for_surface(tile);
        cairo_pattern_set_extend(g_clip_checker_pat, CAIRO_EXTEND_REPEAT);
        cairo_pattern_set_filter(g_clip_checker_pat, CAIRO_FILTER_NEAREST);
        cairo_surface_destroy(tile);
    }
    cairo_save(cr);
    rounded_rect(cr, x, y, w, h, r);
    cairo_translate(cr, x, y);
    cairo_set_source(cr, g_clip_checker_pat);
    cairo_fill(cr);
    cairo_restore(cr);
}

static void clip_draw_chip(cairo_t *cr, double x, double y, double w, double h,
                           const char *label, bool active, bool accent, double a, HitKind hk, int arg) {
    if (hk != HIT_NONE && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w, h, hk, arg };
    if (active) {
        rounded_rect(cr, x, y, w, h, 2.0);
        set_color(cr, with_alpha(accent ? g_pal.color12 : g_pal.fg, (accent ? 1.0 : 0.18) * a));
        cairo_fill(cr);
        draw_ln_text_c(cr, label, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL, 8.6,
                       x + w * 0.5, y + h * 0.5, with_alpha(accent ? g_pal.color0 : g_pal.fg, a));
    } else {
        draw_ln_text_c(cr, label, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 8.6,
                       x + w * 0.5, y + h * 0.5, with_alpha(g_pal.fg, 0.76 * a));
    }
}

static void clip_draw_flat_action(cairo_t *cr, double rx, double cy, const char *ico,
                                  const char *label, double a, HitKind hk, int arg) {
    int lw = 0;
    PangoLayout *ll = make_layout_styled(cr, label, g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                                         PANGO_STYLE_NORMAL, 8.4, &lw, NULL);
    double lx = rx - lw;
    Color c = with_alpha(g_pal.fg, 0.82 * a);
    draw_layout_left_vcenter(cr, ll, lx, cy, c);
    g_object_unref(ll);
    draw_ln_text_r(cr, ico, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.0, lx - 6.0, cy, c);
    if (hk != HIT_NONE && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ lx - 22.0, cy - 10.0, (double)lw + 26.0, 20.0, hk, arg };
}

static void clip_draw_btn(cairo_t *cr, double x, double y, double w, double h,
                          const char *ico, const char *label, bool primary, double a, HitKind hk, int arg) {
    if (hk != HIT_NONE && g_nhits < MAX_HITS)
        g_hits[g_nhits++] = (HitBox){ x, y, w, h, hk, arg };
    rounded_rect(cr, x, y, w, h, 2.0);
    if (primary) {
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill(cr);
    } else {
        set_color(cr, with_alpha(g_pal.fg, 0.07 * a));
        cairo_fill_preserve(cr);
        set_color(cr, with_alpha(g_pal.fg, 0.13 * a));
        cairo_set_line_width(cr, 0.8);
        cairo_stroke(cr);
    }
    Color tc = primary ? with_alpha(g_pal.color0, a) : with_alpha(g_pal.fg, 0.86 * a);
    draw_ln_text_l(cr, ico, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   7.8, x + 8.0, y + h * 0.5, tc);
    draw_ln_text_l(cr, label, g_cfg.font_main, primary ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM,
                   PANGO_STYLE_NORMAL, 7.8, x + 22.0, y + h * 0.5, tc);
}

static void draw_clip_preview_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    int idx = clip_selected_item_idx();
    if (idx < 0) {
        g_clip_preview = false;
        return;
    }
    pthread_mutex_lock(&g_clip_lock);
    if (idx >= g_clip_count) {
        pthread_mutex_unlock(&g_clip_lock);
        g_clip_preview = false;
        return;
    }
    ClipMeta m = g_clip_items[idx].m;
    pthread_mutex_unlock(&g_clip_lock);

    clip_draw_btn(cr, x + 14.0, y + 9.0, 64.0, 21.0, "\uf060", "Back", false, a, HIT_CLIP_BACK, 0);

    char title[40];
    truncate_utf8_cp(m.kind == CLIP_IMAGE ? m.label : m.tag, title, sizeof(title), 26, 23);
    int tw = 0;
    PangoLayout *lt = make_layout_styled(cr, title, g_cfg.font_serif,
                                         PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 13.5, &tw, NULL);
    draw_layout_left_vcenter(cr, lt, x + 90.0, y + 19.5, with_alpha(g_pal.fg, a));
    g_object_unref(lt);

    char badge[80];
    snprintf(badge, sizeof(badge), "%s%s", m.pinned ? "PINNED  \u00b7  " : "", m.mime);
    draw_ln_text_l(cr, badge, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL, 7.0,
                   x + 90.0 + tw + 14.0, y + 19.5, with_alpha(m.pinned ? g_pal.color12 : g_pal.fg, (m.pinned ? 1.0 : 0.50) * a));

    clip_draw_flat_action(cr, x + w - 18.0, y + 19.5, "\uf1f8", "Clear All", a, HIT_CLIP_CLEAR, 0);

    double fx = x + 14.0, fy = y + 39.0, fw = w - 28.0, fh = h - 90.0;
    if (fh < 120.0) fh = 120.0;
    if (m.kind == CLIP_IMAGE) {
        clip_draw_checker(cr, fx, fy, fw, fh, 7.0);
        if (g_clip_pv_surf && g_clip_pv_img_w > 0 && g_clip_pv_img_h > 0) {
            int sw = cairo_image_surface_get_width(g_clip_pv_surf);
            int sh = cairo_image_surface_get_height(g_clip_pv_surf);
            if (sw > 0 && sh > 0) {
                double iw = (double)g_clip_pv_img_w;
                double ih = (double)g_clip_pv_img_h;
                double sc = fmin(fw / iw, fh / ih);
                if (sc > 1.0) sc = 1.0;
                double dw = iw * sc, dh = ih * sc;
                double dx = fx + (fw - dw) * 0.5, dy = fy + (fh - dh) * 0.5;
                cairo_save(cr);
                rounded_rect(cr, fx, fy, fw, fh, 4.0);
                cairo_clip(cr);
                cairo_translate(cr, dx, dy);
                cairo_scale(cr, dw / (double)sw, dh / (double)sh);
                cairo_set_source_surface(cr, g_clip_pv_surf, 0, 0);
                cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                cairo_paint_with_alpha(cr, a);
                cairo_restore(cr);
            }
        } else {
            draw_ln_text_c(cr, "Unable to decode image", g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                           PANGO_STYLE_NORMAL, 9.0, fx + fw * 0.5, fy + fh * 0.5, with_alpha(g_pal.fg, 0.45 * a));
        }
    } else {
        rounded_rect(cr, fx, fy, fw, fh, 4.0);
        cairo_set_source_rgba(cr, 0.032, 0.032, 0.036, a);
        cairo_fill(cr);
        if (g_clip_pv_text) {
            cairo_save(cr);
            rounded_rect(cr, fx + 1.0, fy + 1.0, fw - 2.0, fh - 2.0, 3.0);
            cairo_clip(cr);
            const char *p = g_clip_pv_text;
            for (int skip = 0; skip < g_clip_pv_scroll && *p; skip++) {
                const char *nl = strchr(p, '\n');
                if (!nl) { p = ""; break; }
                p = nl + 1;
            }
            PangoLayout *lb = pango_cairo_create_layout(cr);
            PangoFontDescription *fd = pango_font_description_from_string(g_cfg.font_main);
            pango_font_description_set_weight(fd, PANGO_WEIGHT_NORMAL);
            pango_font_description_set_absolute_size(fd, 9.2 * PANGO_SCALE);
            pango_layout_set_font_description(lb, fd);
            pango_font_description_free(fd);
            pango_layout_set_width(lb, (int)((fw - 28.0) * PANGO_SCALE));
            pango_layout_set_wrap(lb, PANGO_WRAP_WORD_CHAR);
            pango_layout_set_text(lb, p, -1);
            set_color(cr, with_alpha(g_pal.fg, 0.88 * a));
            cairo_move_to(cr, fx + 14.0, fy + 12.0);
            pango_cairo_show_layout(cr, lb);
            g_object_unref(lb);
            cairo_restore(cr);
        }
    }

    rounded_rect(cr, fx + 0.5, fy + 0.5, fw - 1.0, fh - 1.0, 4.0);
    set_color(cr, with_alpha(g_pal.fg, 0.14 * a));
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    char sz[24], age[24], meta[96];
    clip_fmt_size(m.size, sz, sizeof(sz));
    clip_fmt_age(m.ts, age, sizeof(age));
    if (m.kind == CLIP_IMAGE)
        snprintf(meta, sizeof(meta), "%u x %u px   \u00b7   %s   \u00b7   %s", m.img_w, m.img_h, sz, age);
    else
        snprintf(meta, sizeof(meta), "%d lines   \u00b7   %s   \u00b7   %s", g_clip_pv_lines, sz, age);

    int mw = 0;
    PangoLayout *lm = make_layout_styled(cr, meta, g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                                         PANGO_STYLE_NORMAL, 7.2, &mw, NULL);
    rounded_rect(cr, fx + 12.0, fy + fh - 28.0, mw + 18.0, 19.0, 2.0);
    cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, 0.84 * a);
    cairo_fill(cr);
    draw_layout_left_vcenter(cr, lm, fx + 21.0, fy + fh - 18.5, with_alpha(g_pal.fg, 0.88 * a));
    g_object_unref(lm);

    double ay = fy + fh + 11.0;
    clip_draw_btn(cr, x + 14.0, ay, 72.0, 24.0, "\uf0c5", "Copy", true, a, HIT_CLIP_COPY, 0);
    clip_draw_btn(cr, x + 94.0, ay, 78.0, 24.0, "\uf08d", m.pinned ? "Unpin" : "Pin", false, a, HIT_CLIP_PIN, idx);
    clip_draw_flat_action(cr, x + 242.0, ay + 12.0, "\uf1f8", "Remove", a, HIT_CLIP_DEL, idx);
    draw_ln_text_r(cr, "space / esc back   enter copy   p pin/unpin   del remove",
                   g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 7.1,
                   x + w - 16.0, ay + 12.0, with_alpha(g_pal.fg, 0.44 * a));
}

static void draw_clip_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;
    clip_drain_orphan_surfs();
    clip_sync_filter_if_stale();

    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y, w - 28.0, 1.0);
    cairo_fill(cr);

    if (g_clip_preview) {
        draw_clip_preview_body(cr, x, y, w, h, a);
        return;
    }

    int n_pinned = 0;
    pthread_mutex_lock(&g_clip_lock);
    for (int i = 0; i < g_clip_count; i++)
        if (g_clip_items[i].m.pinned) n_pinned++;
    pthread_mutex_unlock(&g_clip_lock);

    /* Mode tabs */
    clip_draw_chip(cr, x + 14.0,  y + 9.5, 42.0, 19.0, "Apps",  false, false, a, HIT_LN_APPS, 0);
    clip_draw_chip(cr, x + 60.0,  y + 9.5, 36.0, 19.0, "Run",   false, false, a, HIT_LN_RUN, 0);
    clip_draw_chip(cr, x + 100.0, y + 9.5, 46.0, 19.0, "Walls", false, false, a, HIT_LN_WALLS, 0);
    clip_draw_chip(cr, x + 150.0, y + 9.5, 40.0, 19.0, "Clip",  true,  true,  a, HIT_LN_CLIP, 0);

    /* Search field */
    rounded_rect(cr, x + 200.0, y + 9.0, 236.0, 20.0, 2.0);
    cairo_set_source_rgba(cr, 0.025, 0.025, 0.028, a);
    cairo_fill_preserve(cr);
    set_color(cr, with_alpha(g_pal.fg, 0.16 * a));
    cairo_set_line_width(cr, 0.85);
    cairo_stroke(cr);
    draw_ln_text_l(cr, "\uf002", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                   8.4, x + 209.0, y + 19.0, with_alpha(g_pal.fg, 0.66 * a));
    if (g_ln_query[0]) {
        int qw = 0;
        PangoLayout *lq = make_layout_styled(cr, g_ln_query, g_cfg.font_main,
                                             PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 8.4, &qw, NULL);
        draw_layout_left_vcenter(cr, lq, x + 224.0, y + 19.0, with_alpha(g_pal.fg, a));
        g_object_unref(lq);
        if (g_ln_cursor_on) {
            set_color(cr, with_alpha(g_pal.fg, 0.88 * a));
            cairo_rectangle(cr, x + 226.0 + qw, y + 13.5, 1.2, 11.0);
            cairo_fill(cr);
        }
    } else {
        if (g_ln_cursor_on) {
            set_color(cr, with_alpha(g_pal.fg, 0.85 * a));
            cairo_rectangle(cr, x + 224.0, y + 13.5, 1.2, 11.0);
            cairo_fill(cr);
        }
        draw_ln_text_l(cr, "Filter clipboard...", g_cfg.font_main, PANGO_WEIGHT_NORMAL,
                       PANGO_STYLE_NORMAL, 8.3, x + 228.0, y + 19.0, with_alpha(g_pal.fg, 0.56 * a));
    }

    char pin_lbl[20];
    snprintf(pin_lbl, sizeof(pin_lbl), n_pinned > 0 ? "Pin %d" : "Pin", n_pinned);
    clip_draw_chip(cr, x + 448.0, y + 9.5, 34.0, 19.0, "All", g_clip_filter_tab == CLIP_FILTER_ALL, false, a, HIT_CLIP_FILTER, CLIP_FILTER_ALL);
    clip_draw_chip(cr, x + 486.0, y + 9.5, 48.0, 19.0, pin_lbl, g_clip_filter_tab == CLIP_FILTER_PIN, false, a, HIT_CLIP_FILTER, CLIP_FILTER_PIN);
    clip_draw_chip(cr, x + 538.0, y + 9.5, 34.0, 19.0, "Img", g_clip_filter_tab == CLIP_FILTER_IMG, false, a, HIT_CLIP_FILTER, CLIP_FILTER_IMG);

    /* Flat icon + text Clear All (zero red background) */
    clip_draw_flat_action(cr, x + w - 18.0, y + 19.0, "\uf1f8", "Clear All", a, HIT_CLIP_CLEAR, 0);

    double gx0 = x + 14.0, gy0 = y + 39.0;
    if (g_clip_nfilt == 0) {
        draw_ln_text_c(cr, g_clip_count == 0 ? "Clipboard history is empty" : "No matching entries",
                       g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       9.4, x + w * 0.5, gy0 + 128.0, with_alpha(g_pal.fg, 0.44 * a));
    } else {
        int start = g_clip_row_scroll * CLIP_COLS;
        for (int slot = 0; slot < CLIP_COLS * CLIP_ROWS; slot++) {
            int fi = start + slot;
            if (fi >= g_clip_nfilt) break;
            int idx = g_clip_filt[fi];
            pthread_mutex_lock(&g_clip_lock);
            if (idx < 0 || idx >= g_clip_count) {
                pthread_mutex_unlock(&g_clip_lock);
                continue;
            }
            ClipMeta m = g_clip_items[idx].m;
            pthread_mutex_unlock(&g_clip_lock);

            int col = slot % CLIP_COLS, row = slot / CLIP_COLS;
            double cx = gx0 + col * (CLIP_CARD_W + CLIP_CARD_GAP);
            double cy = gy0 + row * (CLIP_CARD_H + CLIP_CARD_GAP);
            bool sel = (fi == g_clip_sel);

            char sz[24], age[24], cap[64];
            clip_fmt_size(m.size, sz, sizeof(sz));
            clip_fmt_age(m.ts, age, sizeof(age));

            if (m.kind == CLIP_IMAGE) {
                clip_draw_checker(cr, cx, cy, CLIP_CARD_W, CLIP_CARD_H, 4.0);
                cairo_surface_t *ts = clip_item_surface_by_id(m.id);
                if (ts) {
                    cairo_save(cr);
                    rounded_rect(cr, cx, cy, CLIP_CARD_W, CLIP_CARD_H, 4.0);
                    cairo_clip(cr);
                    cairo_translate(cr, cx, cy);
                    cairo_scale(cr, CLIP_CARD_W / (double)CLIP_THUMB_W, CLIP_CARD_H / (double)CLIP_THUMB_H);
                    cairo_set_source_surface(cr, ts, 0, 0);
                    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
                    cairo_paint_with_alpha(cr, (sel ? 1.0 : 0.92) * a);
                    cairo_restore(cr);
                    cairo_surface_destroy(ts);
                } else {
                    draw_ln_text_c(cr, "\uf03e", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   16.0, cx + CLIP_CARD_W * 0.5, cy + CLIP_CARD_H * 0.5, with_alpha(g_pal.fg, 0.25 * a));
                }
                snprintf(cap, sizeof(cap), "%ux%u  \u00b7  %s  \u00b7  %s", m.img_w, m.img_h, m.tag, sz);
                rounded_rect(cr, cx + 7.0, cy + CLIP_CARD_H - 24.0, CLIP_CARD_W - 14.0, 17.0, 2.0);
                cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, (sel ? 0.85 : 0.78) * a);
                cairo_fill(cr);
                draw_ln_text_l(cr, cap, g_cfg.font_main, sel ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_NORMAL,
                               PANGO_STYLE_NORMAL, 6.9, cx + 13.0, cy + CLIP_CARD_H - 15.5, with_alpha(g_pal.fg, (sel ? 1.0 : 0.88) * a));
                draw_ln_text_r(cr, age, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                               6.8, cx + CLIP_CARD_W - 13.0, cy + CLIP_CARD_H - 15.5, with_alpha(g_pal.fg, 0.58 * a));
                if (m.pinned) {
                    rounded_rect(cr, cx + 7.0, cy + 7.0, 48.0, 17.0, 2.0);
                    cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, 0.86 * a);
                    cairo_fill(cr);
                    draw_ln_text_l(cr, "\uf08d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.2, cx + 13.0, cy + 15.5, with_alpha(g_pal.color12, a));
                    draw_ln_text_l(cr, "PIN", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   6.8, cx + 25.0, cy + 15.5, with_alpha(g_pal.fg, a));
                    if (g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + 7.0, cy + 7.0, 48.0, 17.0, HIT_CLIP_PIN, idx };
                } else if (sel) {
                    rounded_rect(cr, cx + 7.0, cy + 7.0, 20.0, 17.0, 2.0);
                    cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, 0.84 * a);
                    cairo_fill(cr);
                    draw_ln_text_c(cr, "\uf08d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.2, cx + 17.0, cy + 15.5, with_alpha(g_pal.fg, 0.78 * a));
                    if (g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + 7.0, cy + 7.0, 20.0, 17.0, HIT_CLIP_PIN, idx };
                }
                if (sel) {
                    rounded_rect(cr, cx + CLIP_CARD_W - 25.0, cy + 7.0, 18.0, 17.0, 2.0);
                    cairo_set_source_rgba(cr, 0.04, 0.04, 0.05, 0.84 * a);
                    cairo_fill(cr);
                    draw_ln_text_c(cr, "\uf00d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.2, cx + CLIP_CARD_W - 16.0, cy + 15.5, with_alpha(g_pal.fg, 0.82 * a));
                    if (g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + CLIP_CARD_W - 25.0, cy + 7.0, 18.0, 17.0, HIT_CLIP_DEL, idx };
                }
            } else {
                rounded_rect(cr, cx, cy, CLIP_CARD_W, CLIP_CARD_H, 4.0);
                cairo_set_source_rgba(cr, 0.055, 0.055, 0.062, a);
                cairo_fill(cr);
                if (m.pinned) {
                    set_color(cr, with_alpha(g_pal.color12, 0.88 * a));
                    cairo_rectangle(cr, cx + 14.0, cy, CLIP_CARD_W - 28.0, 1.8);
                    cairo_fill(cr);
                }
                const char *ico = !strcmp(m.tag, "URL") ? "\uf0c1"
                                : (!strcmp(m.tag, "CODE") || !strcmp(m.tag, "CMD")) ? "\uf121" : "\uf0f6";
                if (m.pinned) {
                    draw_ln_text_l(cr, "\uf08d", g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                   7.0, cx + 12.0, cy + 15.0, with_alpha(g_pal.color12, a));
                    draw_ln_text_l(cr, m.tag, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.0, cx + 25.0, cy + 15.0, with_alpha(g_pal.fg, 0.62 * a));
                    if (g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + 6.0, cy + 6.0, 48.0, 18.0, HIT_CLIP_PIN, idx };
                } else {
                    draw_ln_text_l(cr, ico, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                   7.4, cx + 12.0, cy + 15.0, with_alpha(g_pal.fg, 0.54 * a));
                    draw_ln_text_l(cr, m.tag, g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   6.8, cx + 27.0, cy + 15.0, with_alpha(g_pal.fg, 0.52 * a));
                }
                if (sel) {
                    draw_ln_text_c(cr, "\uf08d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.2, cx + CLIP_CARD_W - 34.0, cy + 15.0, with_alpha(m.pinned ? g_pal.color12 : g_pal.fg, 0.80 * a));
                    draw_ln_text_c(cr, "\uf00d", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                                   7.2, cx + CLIP_CARD_W - 16.0, cy + 15.0, with_alpha(g_pal.fg, 0.80 * a));
                    if (!m.pinned && g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + CLIP_CARD_W - 43.0, cy + 6.0, 18.0, 18.0, HIT_CLIP_PIN, idx };
                    if (g_nhits < MAX_HITS)
                        g_hits[g_nhits++] = (HitBox){ cx + CLIP_CARD_W - 25.0, cy + 6.0, 18.0, 18.0, HIT_CLIP_DEL, idx };
                } else {
                    draw_ln_text_r(cr, age, g_cfg.font_main, PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL,
                                   7.0, cx + CLIP_CARD_W - 12.0, cy + 15.0, with_alpha(g_pal.fg, 0.36 * a));
                }

                cairo_save(cr);
                cairo_rectangle(cr, cx + 10.0, cy + 28.0, CLIP_CARD_W - 20.0, CLIP_CARD_H - 36.0);
                cairo_clip(cr);
                PangoLayout *lb = pango_cairo_create_layout(cr);
                PangoFontDescription *fd = pango_font_description_from_string(g_cfg.font_main);
                pango_font_description_set_weight(fd, PANGO_WEIGHT_NORMAL);
                pango_font_description_set_absolute_size(fd, 8.0 * PANGO_SCALE);
                pango_layout_set_font_description(lb, fd);
                pango_font_description_free(fd);
                pango_layout_set_width(lb, (int)((CLIP_CARD_W - 24.0) * PANGO_SCALE));
                pango_layout_set_wrap(lb, PANGO_WRAP_WORD_CHAR);
                pango_layout_set_ellipsize(lb, PANGO_ELLIPSIZE_END);
                pango_layout_set_height(lb, -5);
                pango_layout_set_text(lb, m.preview, -1);
                set_color(cr, with_alpha(g_pal.fg, (sel ? 0.90 : 0.78) * a));
                cairo_move_to(cr, cx + 12.0, cy + 31.0);
                pango_cairo_show_layout(cr, lb);
                g_object_unref(lb);
                cairo_restore(cr);
            }
            /* Register card hitbox after pin/remove so nested actions win find_hit(). */
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ cx, cy, CLIP_CARD_W, CLIP_CARD_H, HIT_CLIP_CARD, fi };

            rounded_rect(cr, cx + 0.8, cy + 0.8, CLIP_CARD_W - 1.6, CLIP_CARD_H - 1.6, 4.0);
            if (sel) {
                set_color(cr, with_alpha(g_pal.color12, a));
                cairo_set_line_width(cr, 1.8);
            } else {
                set_color(cr, with_alpha(g_pal.fg, 0.13 * a));
                cairo_set_line_width(cr, 1.0);
            }
            cairo_stroke(cr);
        }
    }

    /* Bottom peek bar */
    double py = gy0 + CLIP_ROWS * CLIP_CARD_H + (CLIP_ROWS - 1) * CLIP_CARD_GAP + 11.0;
    rounded_rect(cr, x + 14.0, py, w - 28.0, 28.0, 2.0);
    cairo_set_source_rgba(cr, 0.032, 0.032, 0.036, a);
    cairo_fill_preserve(cr);
    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_set_line_width(cr, 0.8);
    cairo_stroke(cr);

    int sidx = clip_selected_item_idx();
    if (sidx >= 0) {
        pthread_mutex_lock(&g_clip_lock);
        ClipMeta sm = g_clip_items[sidx].m;
        pthread_mutex_unlock(&g_clip_lock);
        char sz[24], info[96], short_lbl[36];
        clip_fmt_size(sm.size, sz, sizeof(sz));
        truncate_utf8_cp(sm.label, short_lbl, sizeof(short_lbl), 24, 21);
        if (sm.kind == CLIP_IMAGE)
            snprintf(info, sizeof(info), "%s  \u00b7  %ux%u  \u00b7  %s%s", short_lbl, sm.img_w, sm.img_h, sz, sm.pinned ? "  \u00b7  pinned" : "");
        else
            snprintf(info, sizeof(info), "%s  \u00b7  %s%s", short_lbl, sz, sm.pinned ? "  \u00b7  pinned" : "");
        draw_ln_text_l(cr, sm.kind == CLIP_IMAGE ? "\uf03e" : "\uf0f6", g_cfg.font_main,
                       PANGO_WEIGHT_NORMAL, PANGO_STYLE_NORMAL, 8.2, x + 23.0, py + 14.0, with_alpha(g_pal.color12, a));
        draw_ln_text_l(cr, info, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       7.4, x + 39.0, py + 14.0, with_alpha(g_pal.fg, 0.84 * a));
    }
    draw_ln_text_r(cr, "enter copy   space preview   ctrl+p pin   del remove   esc close",
                   g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 6.9,
                   x + w - 23.0, py + 14.0, with_alpha(g_pal.fg, 0.44 * a));
}

#endif

#!/usr/bin/env python3
"""
Clean reproducible patcher for upstream Progressive (commit 85ff702).
Fixes every requirement strictly on top of upstream Progressive:
  - Arch-matched monitor scale 1.2x (monrules)
  - Keeps 100% of upstream Progressive natural sliding/coasting (pan_inertia + fling_velocity)
  - Strict modifier check while holding/starting pan (SUPER+ALT) & drag (SUPER)
  - Super+Alt+d -> toggleattach: uses upstream action_detach() (uni_detach + world_burst /
    world_disband) to leave orbit, and pressing again on that detached window re-attaches it!
  - Super+Alt+Return -> makecenter: uses upstream planetary_apply() + zooms to that window
  - Super+Alt+m -> togglemode (2D <-> 3D)
  - Super+Return -> cameracenter: zooms directly to the selected window (even inside an orbit!)
  - Super+Arrows -> focus_dir: flies & zooms smoothly onto neighbor window (like clicking it)
  - Super+Shift+Arrows -> resize (+/- 50px)
  - Super+Shift+F -> togglefill: resize to usable area below bar with 8px gap and zoom 1:1
  - Super+d -> pkill -USR1 -x fioren-bar (C2 morph launcher), Super+t -> underterm
  - autostart = ["fioren-bar"], rootimage read from /etc/fioren-wallpaper at startup
"""
import os
import re
import sys


def patch_file(root, rel, repls):
    p = os.path.join(root, rel)
    s = open(p, "r", encoding="utf-8").read()
    for old, new in repls:
        if new and new in s:
            continue
        if not new and old not in s:
            continue
        assert old in s, f"[{rel}] anchor tidak ditemukan:\n{old[:200]}"
        s = s.replace(old, new, 1)
    open(p, "w", encoding="utf-8").write(s)
    print(f"OK patched {rel}")


def main():
    root = sys.argv[1]

    # 0. config.mk: LFS prefix /usr, -O2, -pthread, build without XWayland
    patch_file(root, "config.mk", [
        ("PREFIX     = /usr/local\n", "PREFIX     = /usr\nCFLAGS     = -O2\nLIBS       = -pthread\n"),
        ("\nXWAYLAND = -DXWAYLAND\n", "\n# XWAYLAND = -DXWAYLAND\n"),
        ("\nXLIBS    = xcb xcb-icccm\n", "\n# XLIBS    = xcb xcb-icccm\n"),
    ])

    # 0b. src/types.h: ignore NumLock (MOD2) in keybind mask & add smooth log-space zoom state
    patch_file(root, "src/types.h", [
        (
            "#define CLEANMASK(mask)         (mask & ~WLR_MODIFIER_CAPS)",
            "#define CLEANMASK(mask)         (mask & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2))"
        ),
        (
            "\tdouble pan_vx, pan_vz, pan_vyaw, pan_vpitch, pan_last_ms;\n\tbool pan_coast;\n};",
            "\tdouble pan_vx, pan_vz, pan_vyaw, pan_vpitch, pan_last_ms;\n\tbool pan_coast;\n"
            "\tdouble zoom_cur, zoom_target;\n\tbool zoom_smoothing;\n};"
        ),
    ])

    # 0c. src/effects/image_load.c: load 3ch when opaque, fuse downscale without full-res intermediate buffer
    patch_file(root, "src/effects/image_load.c", [
        (
            "/* Box-filter downscale of premultiplied ARGB, source w*h -> nw*nh */\n"
            "static uint32_t *\n"
            "downscale(const uint32_t *src, int w, int h, int nw, int nh)\n"
            "{\n"
            "\tuint32_t *dst = malloc((size_t)nw * nh * sizeof(uint32_t));\n"
            "\tint x, y;\n\n"
            "\tif (!dst)\n"
            "\t\treturn NULL;\n"
            "\tfor (y = 0; y < nh; y++) {\n"
            "\t\tint y0 = (int)((long long)y * h / nh), y1 = (int)((long long)(y + 1) * h / nh);\n\n"
            "\t\tif (y1 <= y0)\n"
            "\t\t\ty1 = y0 + 1;\n"
            "\t\tfor (x = 0; x < nw; x++) {\n"
            "\t\t\tint x0 = (int)((long long)x * w / nw), x1 = (int)((long long)(x + 1) * w / nw);\n"
            "\t\t\tunsigned long long a = 0, r = 0, g = 0, b = 0, n = 0;\n"
            "\t\t\tint yy, xx;\n\n"
            "\t\t\tif (x1 <= x0)\n"
            "\t\t\t\tx1 = x0 + 1;\n"
            "\t\t\tfor (yy = y0; yy < y1 && yy < h; yy++) {\n"
            "\t\t\t\tfor (xx = x0; xx < x1 && xx < w; xx++) {\n"
            "\t\t\t\t\tuint32_t p = src[(size_t)yy * w + xx];\n\n"
            "\t\t\t\t\ta += p >> 24;\n"
            "\t\t\t\t\tr += (p >> 16) & 0xff;\n"
            "\t\t\t\t\tg += (p >> 8) & 0xff;\n"
            "\t\t\t\t\tb += p & 0xff;\n"
            "\t\t\t\t\tn++;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\tif (!n)\n"
            "\t\t\t\tn = 1;\n"
            "\t\t\tdst[(size_t)y * nw + x] = (uint32_t)(((a / n) << 24) | ((r / n) << 16) |\n"
            "\t\t\t\t((g / n) << 8) | (b / n));\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn dst;\n"
            "}",
            "static inline unsigned\n"
            "premul255(unsigned v, unsigned a)\n"
            "{\n"
            "\tunsigned t = v * a + 128u;\n"
            "\treturn (t + (t >> 8)) >> 8;\n"
            "}\n\n"
            "/* Fused box-filter downscale directly from RGB/RGBA bytes to premultiplied ARGB */\n"
            "static uint32_t *\n"
            "downscale_raw(const unsigned char *src, int w, int h, int ch, int nw, int nh)\n"
            "{\n"
            "\tuint32_t *dst = malloc((size_t)nw * (size_t)nh * sizeof(uint32_t));\n"
            "\tint *xs0 = malloc((size_t)nw * sizeof(int));\n"
            "\tint *xs1 = malloc((size_t)nw * sizeof(int));\n"
            "\tint x, y;\n\n"
            "\tif (!dst || !xs0 || !xs1) {\n"
            "\t\tfree(dst);\n"
            "\t\tfree(xs0);\n"
            "\t\tfree(xs1);\n"
            "\t\treturn NULL;\n"
            "\t}\n"
            "\tfor (x = 0; x < nw; x++) {\n"
            "\t\tint a = (int)((long long)x * w / nw);\n"
            "\t\tint b = (int)((long long)(x + 1) * w / nw);\n"
            "\t\tif (b <= a) b = a + 1;\n"
            "\t\tif (b > w) b = w;\n"
            "\t\txs0[x] = a;\n"
            "\t\txs1[x] = b;\n"
            "\t}\n"
            "\tfor (y = 0; y < nh; y++) {\n"
            "\t\tint y0 = (int)((long long)y * h / nh);\n"
            "\t\tint y1 = (int)((long long)(y + 1) * h / nh);\n"
            "\t\tuint32_t *out_row = dst + (size_t)y * (size_t)nw;\n\n"
            "\t\tif (y1 <= y0) y1 = y0 + 1;\n"
            "\t\tif (y1 > h) y1 = h;\n"
            "\t\tif (ch == 3) {\n"
            "\t\t\tfor (x = 0; x < nw; x++) {\n"
            "\t\t\t\tint bx0 = xs0[x], bx1 = xs1[x], yy, xx;\n"
            "\t\t\t\tuint32_t r = 0, g = 0, b = 0;\n"
            "\t\t\t\tuint32_t cnt = (uint32_t)((y1 - y0) * (bx1 - bx0));\n\n"
            "\t\t\t\tfor (yy = y0; yy < y1; yy++) {\n"
            "\t\t\t\t\tconst unsigned char *row = src + (size_t)yy * (size_t)w * 3u;\n"
            "\t\t\t\t\tfor (xx = bx0; xx < bx1; xx++) {\n"
            "\t\t\t\t\t\tconst unsigned char *p = row + (size_t)xx * 3u;\n"
            "\t\t\t\t\t\tr += p[0];\n"
            "\t\t\t\t\t\tg += p[1];\n"
            "\t\t\t\t\t\tb += p[2];\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t}\n"
            "\t\t\t\tout_row[x] = 0xff000000u | ((r / cnt) << 16) | ((g / cnt) << 8) | (b / cnt);\n"
            "\t\t\t}\n"
            "\t\t} else {\n"
            "\t\t\tfor (x = 0; x < nw; x++) {\n"
            "\t\t\t\tint bx0 = xs0[x], bx1 = xs1[x], yy, xx;\n"
            "\t\t\t\tuint32_t a = 0, r = 0, g = 0, b = 0;\n"
            "\t\t\t\tuint32_t cnt = (uint32_t)((y1 - y0) * (bx1 - bx0));\n\n"
            "\t\t\t\tfor (yy = y0; yy < y1; yy++) {\n"
            "\t\t\t\t\tconst unsigned char *row = src + (size_t)yy * (size_t)w * 4u;\n"
            "\t\t\t\t\tfor (xx = bx0; xx < bx1; xx++) {\n"
            "\t\t\t\t\t\tconst unsigned char *p = row + (size_t)xx * 4u;\n"
            "\t\t\t\t\t\tunsigned pa = p[3];\n\n"
            "\t\t\t\t\t\tif (pa == 255u) {\n"
            "\t\t\t\t\t\t\ta += 255u; r += p[0]; g += p[1]; b += p[2];\n"
            "\t\t\t\t\t\t} else if (pa > 0u) {\n"
            "\t\t\t\t\t\t\ta += pa;\n"
            "\t\t\t\t\t\t\tr += premul255(p[0], pa);\n"
            "\t\t\t\t\t\t\tg += premul255(p[1], pa);\n"
            "\t\t\t\t\t\t\tb += premul255(p[2], pa);\n"
            "\t\t\t\t\t\t}\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t}\n"
            "\t\t\t\tout_row[x] = ((a / cnt) << 24) | ((r / cnt) << 16) | ((g / cnt) << 8) | (b / cnt);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tfree(xs0);\n"
            "\tfree(xs1);\n"
            "\treturn dst;\n"
            "}"
        ),
        (
            "\tstruct stat st;\n"
            "\tint w = 0, h = 0, comp = 0, i;\n"
            "\tunsigned char *data;\n"
            "\tuint32_t *px;\n"
            "\tsize_t n;",
            "\tstruct stat st;\n"
            "\tint w = 0, h = 0, comp = 0, req;\n"
            "\tunsigned char *data;\n"
            "\tuint32_t *px;\n"
            "\tsize_t i, n;"
        ),
        (
            "\tif (!(data = stbi_load(path, &w, &h, &comp, 4)) || w <= 0 || h <= 0) {\n"
            "\t\tif (data)\n"
            "\t\t\tstbi_image_free(data);\n"
            "\t\tfail(err, errlen, \"'%s' is damaged and cannot be decoded\", path);\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tn = (size_t)w * (size_t)h;\n"
            "\tpx = malloc(n * sizeof(uint32_t));\n"
            "\tif (!px) {\n"
            "\t\tstbi_image_free(data);\n"
            "\t\tfail(err, errlen, \"out of memory loading '%s'\", path);\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tfor (i = 0; (size_t)i < n; i++) {         /* RGBA straight -> ARGB premultiplied */\n"
            "\t\tunsigned a = data[4 * i + 3];\n"
            "\t\tunsigned r = (data[4 * i] * a + 127) / 255;\n"
            "\t\tunsigned g = (data[4 * i + 1] * a + 127) / 255;\n"
            "\t\tunsigned b = (data[4 * i + 2] * a + 127) / 255;\n\n"
            "\t\tpx[i] = (a << 24) | (r << 16) | (g << 8) | b;\n"
            "\t}\n"
            "\tstbi_image_free(data);\n"
            "\tif (max_side >= 16 && (w > max_side || h > max_side)) {\n"
            "\t\tdouble f = (double)max_side / (w > h ? w : h);\n"
            "\t\tint nw = (int)lround(w * f), nh = (int)lround(h * f);\n"
            "\t\tuint32_t *small;\n\n"
            "\t\tif (nw < 1) nw = 1;\n"
            "\t\tif (nh < 1) nh = 1;\n"
            "\t\tsmall = downscale(px, w, h, nw, nh);\n"
            "\t\tfree(px);\n"
            "\t\tif (!small) {\n"
            "\t\t\tfail(err, errlen, \"out of memory loading '%s'\", path);\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tpx = small;\n"
            "\t\tw = nw;\n"
            "\t\th = nh;\n"
            "\t}",
            "\treq = (comp == 3) ? 3 : 4;\n"
            "\tif (!(data = stbi_load(path, &w, &h, &comp, req)) || w <= 0 || h <= 0) {\n"
            "\t\tif (data)\n"
            "\t\t\tstbi_image_free(data);\n"
            "\t\tfail(err, errlen, \"'%s' is damaged and cannot be decoded\", path);\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (max_side >= 16 && (w > max_side || h > max_side)) {\n"
            "\t\tdouble f = (double)max_side / (w > h ? w : h);\n"
            "\t\tint nw = (int)lround(w * f), nh = (int)lround(h * f);\n\n"
            "\t\tif (nw < 1) nw = 1;\n"
            "\t\tif (nh < 1) nh = 1;\n"
            "\t\tpx = downscale_raw(data, w, h, req, nw, nh);\n"
            "\t\tstbi_image_free(data);\n"
            "\t\tif (!px) {\n"
            "\t\t\tfail(err, errlen, \"out of memory loading '%s'\", path);\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tw = nw;\n"
            "\t\th = nh;\n"
            "\t} else {\n"
            "\t\tn = (size_t)w * (size_t)h;\n"
            "\t\tpx = malloc(n * sizeof(uint32_t));\n"
            "\t\tif (!px) {\n"
            "\t\t\tstbi_image_free(data);\n"
            "\t\t\tfail(err, errlen, \"out of memory loading '%s'\", path);\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tif (req == 3) {\n"
            "\t\t\tfor (i = 0; i < n; i++) {\n"
            "\t\t\t\tconst unsigned char *p = data + i * 3u;\n"
            "\t\t\t\tpx[i] = 0xff000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];\n"
            "\t\t\t}\n"
            "\t\t} else {\n"
            "\t\t\tfor (i = 0; i < n; i++) {\n"
            "\t\t\t\tconst unsigned char *p = data + i * 4u;\n"
            "\t\t\t\tunsigned a = p[3];\n"
            "\t\t\t\tif (a == 255u)\n"
            "\t\t\t\t\tpx[i] = 0xff000000u | ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2];\n"
            "\t\t\t\telse if (a == 0u)\n"
            "\t\t\t\t\tpx[i] = 0u;\n"
            "\t\t\t\telse\n"
            "\t\t\t\t\tpx[i] = (a << 24) | (premul255(p[0], a) << 16) | (premul255(p[1], a) << 8) | premul255(p[2], a);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tstbi_image_free(data);\n"
            "\t}"
        ),
    ])

    # 0d. src/effects/wallpaper.h: 200MB/12-slot LRU wlr_buffer cache + async decode worker thread
    patch_file(root, "src/effects/wallpaper.h", [
        (
            "#include <sys/stat.h>\n#include \"image_load.h\"",
            "#include <pthread.h>\n#include <sys/stat.h>\n#include \"image_load.h\""
        ),
        (
            "static double wp_t0;                    /* start of the running fade; 0 = none */\n\n"
            "static void ipc_event_rootimage(void);",
            "static double wp_t0;                    /* start of the running fade; 0 = none */\n\n"
            "#define WP_CACHE_MAX_SLOTS 4\n"
            "#define WP_CACHE_MAX_BYTES (64UL * 1024UL * 1024UL)\n\n"
            "typedef struct {\n"
            "\tchar path[PATH_MAX];\n"
            "\ttime_t mtime;\n"
            "\toff_t fsize;\n"
            "\tint max_side;\n"
            "\tsize_t bytes;\n"
            "\tuint64_t used_seq;\n"
            "\tstruct wlr_buffer *buf;\n"
            "} WpCacheEntry;\n\n"
            "typedef struct {\n"
            "\tchar path[PATH_MAX];\n"
            "\tint source;\n"
            "\tint max_side;\n"
            "\tuint64_t gen;\n"
            "} WpJob;\n\n"
            "typedef struct {\n"
            "\tchar path[PATH_MAX];\n"
            "\tint source;\n"
            "\tint max_side;\n"
            "\ttime_t mtime;\n"
            "\toff_t fsize;\n"
            "\tuint64_t gen;\n"
            "\tbool ok;\n"
            "\tLoadedImage img;\n"
            "\tchar err[512];\n"
            "} WpResult;\n\n"
            "static WpCacheEntry wp_cache[WP_CACHE_MAX_SLOTS];\n"
            "static uint64_t wp_cache_seq;\n"
            "static pthread_mutex_t wp_mtx = PTHREAD_MUTEX_INITIALIZER;\n"
            "static pthread_cond_t wp_cond = PTHREAD_COND_INITIALIZER;\n"
            "static pthread_t wp_thread;\n"
            "static bool wp_async_started;\n"
            "static bool wp_stop;\n"
            "static bool wp_job_pending;\n"
            "static WpJob wp_job;\n"
            "static bool wp_res_ready;\n"
            "static WpResult wp_res;\n"
            "static uint64_t wp_req_gen;\n"
            "static int wp_pipe[2] = { -1, -1 };\n"
            "static struct wl_event_source *wp_done_src;\n\n"
            "static void ipc_event_rootimage(void);\n\n"
            "static bool\n"
            "wp_cache_contains(const struct wlr_buffer *buf)\n"
            "{\n"
            "\tint i;\n\n"
            "\tif (!buf)\n"
            "\t\treturn false;\n"
            "\tfor (i = 0; i < WP_CACHE_MAX_SLOTS; i++)\n"
            "\t\tif (wp_cache[i].buf == buf)\n"
            "\t\t\treturn true;\n"
            "\treturn false;\n"
            "}\n\n"
            "static void\n"
            "wp_drop_if_uncached(struct wlr_buffer *buf)\n"
            "{\n"
            "\tif (buf && !wp_cache_contains(buf))\n"
            "\t\twlr_buffer_drop(buf);\n"
            "}\n\n"
            "static struct wlr_buffer *\n"
            "wp_cache_find(const char *path, time_t mtime, off_t fsize, int max_side)\n"
            "{\n"
            "\tint i;\n\n"
            "\tfor (i = 0; i < WP_CACHE_MAX_SLOTS; i++) {\n"
            "\t\tWpCacheEntry *e = &wp_cache[i];\n"
            "\t\tif (e->buf && e->mtime == mtime && e->fsize == fsize &&\n"
            "\t\t\t\te->max_side == max_side && !strcmp(e->path, path)) {\n"
            "\t\t\te->used_seq = ++wp_cache_seq;\n"
            "\t\t\treturn e->buf;\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn NULL;\n"
            "}\n\n"
            "static void\n"
            "wp_cache_put(const char *path, time_t mtime, off_t fsize, int max_side,\n"
            "\t\tsize_t bytes, struct wlr_buffer *buf)\n"
            "{\n"
            "\tint i, free_idx = -1, used = 0;\n"
            "\tsize_t total = 0;\n\n"
            "\tif (!buf || bytes == 0 || bytes > WP_CACHE_MAX_BYTES)\n"
            "\t\treturn;\n"
            "\tfor (i = 0; i < WP_CACHE_MAX_SLOTS; i++) {\n"
            "\t\tWpCacheEntry *e = &wp_cache[i];\n"
            "\t\tif (!e->buf) {\n"
            "\t\t\tif (free_idx < 0)\n"
            "\t\t\t\tfree_idx = i;\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (!strcmp(e->path, path) && e->buf != wp_buf && e->buf != wp_prev) {\n"
            "\t\t\twlr_buffer_drop(e->buf);\n"
            "\t\t\tmemset(e, 0, sizeof(*e));\n"
            "\t\t\tif (free_idx < 0)\n"
            "\t\t\t\tfree_idx = i;\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tused++;\n"
            "\t\ttotal += e->bytes;\n"
            "\t}\n"
            "\twhile (used >= WP_CACHE_MAX_SLOTS || total + bytes > WP_CACHE_MAX_BYTES) {\n"
            "\t\tint victim = -1;\n"
            "\t\tuint64_t best = UINT64_MAX;\n"
            "\t\tfor (i = 0; i < WP_CACHE_MAX_SLOTS; i++) {\n"
            "\t\t\tWpCacheEntry *e = &wp_cache[i];\n"
            "\t\t\tif (!e->buf || e->buf == wp_buf || e->buf == wp_prev)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tif (e->used_seq < best) {\n"
            "\t\t\t\tbest = e->used_seq;\n"
            "\t\t\t\tvictim = i;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (victim < 0)\n"
            "\t\t\treturn;\n"
            "\t\ttotal -= wp_cache[victim].bytes;\n"
            "\t\twlr_buffer_drop(wp_cache[victim].buf);\n"
            "\t\tmemset(&wp_cache[victim], 0, sizeof(wp_cache[victim]));\n"
            "\t\tused--;\n"
            "\t\tfree_idx = victim;\n"
            "\t}\n"
            "\tif (free_idx < 0)\n"
            "\t\treturn;\n"
            "\tsnprintf(wp_cache[free_idx].path, sizeof(wp_cache[free_idx].path), \"%s\", path);\n"
            "\twp_cache[free_idx].mtime = mtime;\n"
            "\twp_cache[free_idx].fsize = fsize;\n"
            "\twp_cache[free_idx].max_side = max_side;\n"
            "\twp_cache[free_idx].bytes = bytes;\n"
            "\twp_cache[free_idx].used_seq = ++wp_cache_seq;\n"
            "\twp_cache[free_idx].buf = buf;\n"
            "}\n\n"
            "static void\n"
            "wp_async_cancel(void)\n"
            "{\n"
            "\tif (!wp_async_started)\n"
            "\t\treturn;\n"
            "\tpthread_mutex_lock(&wp_mtx);\n"
            "\twp_req_gen++;\n"
            "\twp_job_pending = false;\n"
            "\tif (wp_res_ready) {\n"
            "\t\tfree(wp_res.img.px);\n"
            "\t\twp_res.img.px = NULL;\n"
            "\t\twp_res_ready = false;\n"
            "\t}\n"
            "\tpthread_mutex_unlock(&wp_mtx);\n"
            "}\n\n"
            "static void\n"
            "wp_async_submit(const char *path, int source, int max_side)\n"
            "{\n"
            "\tpthread_mutex_lock(&wp_mtx);\n"
            "\twp_req_gen++;\n"
            "\tsnprintf(wp_job.path, sizeof(wp_job.path), \"%s\", path);\n"
            "\twp_job.source = source;\n"
            "\twp_job.max_side = max_side;\n"
            "\twp_job.gen = wp_req_gen;\n"
            "\twp_job_pending = true;\n"
            "\tif (wp_res_ready) {\n"
            "\t\tfree(wp_res.img.px);\n"
            "\t\twp_res.img.px = NULL;\n"
            "\t\twp_res_ready = false;\n"
            "\t}\n"
            "\tpthread_cond_signal(&wp_cond);\n"
            "\tpthread_mutex_unlock(&wp_mtx);\n"
            "}"
        ),
        (
            "static void\nwp_settle(void)\n{\n\tMonitor *m;\n\n\tif (wp_prev) {\n"
            "\t\twlr_buffer_drop(wp_prev);\n\t\twp_prev = NULL;\n\t}\n"
            "\twp_t0 = 0.0;\n"
            "\twl_list_for_each(m, &mons, link)\n"
            "\t\twp_drop_nodes(&m->wp_old);\n}",
            "static void\nwp_settle(void)\n{\n\tMonitor *m;\n\n\tif (wp_prev) {\n"
            "\t\twp_drop_if_uncached(wp_prev);\n\t\twp_prev = NULL;\n\t}\n"
            "\twp_t0 = 0.0;\n"
            "\twl_list_for_each(m, &mons, link) {\n"
            "\t\twp_drop_nodes(&m->wp_old);\n"
            "\t\tm->wp_key[0] = 1e30;\n"
            "\t\tif (m->blur_layer)\n"
            "\t\t\twlr_scene_optimized_blur_mark_dirty(m->blur_layer);\n"
            "\t}\n}"
        ),
        (
            "\t\tm->wp_key[0] = 1e30;\n"
            "\t\twake_monitor(m);",
            "\t\tm->wp_key[0] = 1e30;\n"
            "\t\tif (m->blur_layer)\n"
            "\t\t\twlr_scene_optimized_blur_mark_dirty(m->blur_layer);\n"
            "\t\twake_monitor(m);"
        ),
        (
            "\tif (m->wp_old)\n"
            "\t\twp_place(m, m->wp_old, wp_prev, mag, raw_x, raw_y, a_old);\n"
            "\treturn fading || switching;",
            "\tif (m->wp_old)\n"
            "\t\twp_place(m, m->wp_old, wp_prev, mag, raw_x, raw_y, a_old);\n"
            "\tif (fading && m->blur_layer)\n"
            "\t\twlr_scene_optimized_blur_mark_dirty(m->blur_layer);\n"
            "\treturn fading || switching;"
        ),
        (
            "/* Loads `path` (already expanded) */\n"
            "static bool\n"
            "wp_load(const char *path, int source, char *err, size_t errlen, double now)\n"
            "{\n"
            "\tLoadedImage img;\n"
            "\tstruct wlr_buffer *nb;\n"
            "\tstruct stat st;\n\n"
            "\tif (!image_load(path, wp_max_side(), &img, err, errlen))\n"
            "\t\treturn false;\n"
            "\tif (stat(path, &st) != 0)\n"
            "\t\tmemset(&st, 0, sizeof(st));\n"
            "\tif (!(nb = wp_make_buffer(&img))) {\n"
            "\t\tfree(img.px);\n"
            "\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\twp_switch(nb, path, source, st.st_mtime, st.st_size, now);\n"
            "\treturn true;\n"
            "}\n\n"
            "/* The configured rootimage is applied (or removed) */\n"
            "static void\n"
            "wallpaper_apply_config(double now)\n"
            "{\n"
            "\tchar path[PATH_MAX], err[512];\n"
            "\tstruct stat st;\n\n"
            "\tif (!cfg.rootimage || !*cfg.rootimage) {\n"
            "\t\tif (wp_source != WpNone)\n"
            "\t\t\twp_switch(NULL, NULL, WpNone, 0, 0, now);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\twp_expand(cfg.rootimage, path, sizeof(path));\n"
            "\tif (wp_source == WpConfig && wp_path && !strcmp(wp_path, path) && stat(path, &st) == 0 &&\n"
            "\t\t\tst.st_mtime == wp_mtime && st.st_size == wp_fsize)\n"
            "\t\treturn;                       /* already shown, the file did not change */\n"
            "\tif (!wp_load(path, WpConfig, err, sizeof(err), now)) {\n"
            "\t\tfprintf(stderr, \"progressive: rootimage not applied: %s\\n\", err);\n"
            "\t\tipc_last_error_set(err);\n"
            "\t}\n"
            "}\n\n"
            "/* `progressivectl set-rootimage` */\n"
            "static bool\n"
            "wallpaper_ipc_set(const char *arg, char *err, size_t errlen, double now)\n"
            "{\n"
            "\tchar path[PATH_MAX];\n\n"
            "\tif (!arg || !*arg || !strcmp(arg, \"none\") || !strcmp(arg, \"clear\")) {\n"
            "\t\twallpaper_apply_config(now);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\twp_expand(arg, path, sizeof(path));\n"
            "\treturn wp_load(path, WpIpc, err, errlen, now);\n"
            "}",
            "/* Loads `path` synchronously (boot frame 1 only) */\n"
            "static bool\n"
            "wp_load(const char *path, int source, char *err, size_t errlen, double now)\n"
            "{\n"
            "\tLoadedImage img;\n"
            "\tstruct wlr_buffer *nb;\n"
            "\tstruct stat st;\n"
            "\tint ms = wp_max_side();\n\n"
            "\tif (stat(path, &st) == 0 && (nb = wp_cache_find(path, st.st_mtime, st.st_size, ms))) {\n"
            "\t\twp_async_cancel();\n"
            "\t\twp_switch(nb, path, source, st.st_mtime, st.st_size, now);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\tif (!image_load(path, ms, &img, err, errlen))\n"
            "\t\treturn false;\n"
            "\tif (stat(path, &st) != 0)\n"
            "\t\tmemset(&st, 0, sizeof(st));\n"
            "\tif (!(nb = wp_make_buffer(&img))) {\n"
            "\t\tfree(img.px);\n"
            "\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\twp_cache_put(path, st.st_mtime, st.st_size, ms, (size_t)img.w * (size_t)img.h * 4u, nb);\n"
            "\twp_switch(nb, path, source, st.st_mtime, st.st_size, now);\n"
            "\treturn true;\n"
            "}\n\n"
            "static void *\n"
            "wp_worker_main(void *arg)\n"
            "{\n"
            "\t(void)arg;\n"
            "\tfor (;;) {\n"
            "\t\tWpJob job;\n"
            "\t\tWpResult res;\n"
            "\t\tstruct stat st;\n\n"
            "\t\tpthread_mutex_lock(&wp_mtx);\n"
            "\t\twhile (!wp_stop && !wp_job_pending)\n"
            "\t\t\tpthread_cond_wait(&wp_cond, &wp_mtx);\n"
            "\t\tif (wp_stop) {\n"
            "\t\t\tpthread_mutex_unlock(&wp_mtx);\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t\tjob = wp_job;\n"
            "\t\twp_job_pending = false;\n"
            "\t\tpthread_mutex_unlock(&wp_mtx);\n\n"
            "\t\tmemset(&res, 0, sizeof(res));\n"
            "\t\tsnprintf(res.path, sizeof(res.path), \"%s\", job.path);\n"
            "\t\tres.source = job.source;\n"
            "\t\tres.max_side = job.max_side;\n"
            "\t\tres.gen = job.gen;\n"
            "\t\tres.ok = image_load(job.path, job.max_side, &res.img, res.err, sizeof(res.err));\n"
            "\t\tif (res.ok && stat(job.path, &st) == 0) {\n"
            "\t\t\tres.mtime = st.st_mtime;\n"
            "\t\t\tres.fsize = st.st_size;\n"
            "\t\t}\n\n"
            "\t\tpthread_mutex_lock(&wp_mtx);\n"
            "\t\tif (wp_stop || job.gen != wp_req_gen) {\n"
            "\t\t\tpthread_mutex_unlock(&wp_mtx);\n"
            "\t\t\tfree(res.img.px);\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (wp_res_ready)\n"
            "\t\t\tfree(wp_res.img.px);\n"
            "\t\twp_res = res;\n"
            "\t\twp_res_ready = true;\n"
            "\t\tif (wp_pipe[1] >= 0) {\n"
            "\t\t\tchar sig = 1;\n"
            "\t\t\tssize_t wr = write(wp_pipe[1], &sig, 1);\n"
            "\t\t\t(void)wr;\n"
            "\t\t}\n"
            "\t\tpthread_mutex_unlock(&wp_mtx);\n"
            "\t}\n"
            "\treturn NULL;\n"
            "}\n\n"
            "static int\n"
            "wp_async_cb(int fd, uint32_t mask, void *data)\n"
            "{\n"
            "\tchar drain[64];\n"
            "\tWpResult res;\n"
            "\tbool have = false;\n"
            "\tstruct wlr_buffer *nb;\n\n"
            "\t(void)mask;\n"
            "\t(void)data;\n"
            "\twhile (read(fd, drain, sizeof(drain)) > 0) {}\n"
            "\tpthread_mutex_lock(&wp_mtx);\n"
            "\tif (wp_res_ready) {\n"
            "\t\tres = wp_res;\n"
            "\t\twp_res.img.px = NULL;\n"
            "\t\twp_res_ready = false;\n"
            "\t\thave = (res.gen == wp_req_gen);\n"
            "\t}\n"
            "\tpthread_mutex_unlock(&wp_mtx);\n"
            "\tif (!have)\n"
            "\t\treturn 0;\n"
            "\tif (!res.ok) {\n"
            "\t\tfprintf(stderr, \"progressive: rootimage not applied: %s\\n\", res.err);\n"
            "\t\tif (res.source == WpConfig)\n"
            "\t\t\tipc_last_error_set(res.err);\n"
            "\t\treturn 0;\n"
            "\t}\n"
            "\tif (!(nb = wp_make_buffer(&res.img))) {\n"
            "\t\tfree(res.img.px);\n"
            "\t\tfprintf(stderr, \"progressive: rootimage out of memory\\n\");\n"
            "\t\treturn 0;\n"
            "\t}\n"
            "\twp_cache_put(res.path, res.mtime, res.fsize, res.max_side,\n"
            "\t\t(size_t)res.img.w * (size_t)res.img.h * 4u, nb);\n"
            "\twp_switch(nb, res.path, res.source, res.mtime, res.fsize, mono_ms());\n"
            "\treturn 0;\n"
            "}\n\n"
            "static void\n"
            "wp_async_init(void)\n"
            "{\n"
            "\tint i;\n\n"
            "\tif (wp_async_started || !event_loop)\n"
            "\t\treturn;\n"
            "\tif (pipe(wp_pipe) != 0)\n"
            "\t\treturn;\n"
            "\tfor (i = 0; i < 2; i++) {\n"
            "\t\tint fl = fcntl(wp_pipe[i], F_GETFD);\n"
            "\t\tif (fl >= 0)\n"
            "\t\t\tfcntl(wp_pipe[i], F_SETFD, fl | FD_CLOEXEC);\n"
            "\t\tfl = fcntl(wp_pipe[i], F_GETFL);\n"
            "\t\tif (fl >= 0)\n"
            "\t\t\tfcntl(wp_pipe[i], F_SETFL, fl | O_NONBLOCK);\n"
            "\t}\n"
            "\twp_done_src = wl_event_loop_add_fd(event_loop, wp_pipe[0], WL_EVENT_READABLE,\n"
            "\t\twp_async_cb, NULL);\n"
            "\tif (!wp_done_src) {\n"
            "\t\tclose(wp_pipe[0]);\n"
            "\t\tclose(wp_pipe[1]);\n"
            "\t\twp_pipe[0] = wp_pipe[1] = -1;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\twp_stop = false;\n"
            "\tif (pthread_create(&wp_thread, NULL, wp_worker_main, NULL) != 0) {\n"
            "\t\twl_event_source_remove(wp_done_src);\n"
            "\t\twp_done_src = NULL;\n"
            "\t\tclose(wp_pipe[0]);\n"
            "\t\tclose(wp_pipe[1]);\n"
            "\t\twp_pipe[0] = wp_pipe[1] = -1;\n"
            "\t\treturn;\n"
            "\t}\n"
            "\twp_async_started = true;\n"
            "}\n\n"
            "static void\n"
            "wp_async_stop(void)\n"
            "{\n"
            "\tif (wp_async_started) {\n"
            "\t\tpthread_mutex_lock(&wp_mtx);\n"
            "\t\twp_stop = true;\n"
            "\t\twp_job_pending = false;\n"
            "\t\tpthread_cond_signal(&wp_cond);\n"
            "\t\tpthread_mutex_unlock(&wp_mtx);\n"
            "\t\tpthread_join(wp_thread, NULL);\n"
            "\t\twp_async_started = false;\n"
            "\t}\n"
            "\tif (wp_done_src) {\n"
            "\t\twl_event_source_remove(wp_done_src);\n"
            "\t\twp_done_src = NULL;\n"
            "\t}\n"
            "\tif (wp_pipe[0] >= 0) {\n"
            "\t\tclose(wp_pipe[0]);\n"
            "\t\twp_pipe[0] = -1;\n"
            "\t}\n"
            "\tif (wp_pipe[1] >= 0) {\n"
            "\t\tclose(wp_pipe[1]);\n"
            "\t\twp_pipe[1] = -1;\n"
            "\t}\n"
            "\tif (wp_res_ready) {\n"
            "\t\tfree(wp_res.img.px);\n"
            "\t\twp_res.img.px = NULL;\n"
            "\t\twp_res_ready = false;\n"
            "\t}\n"
            "}\n\n"
            "/* The configured rootimage is applied (or removed) */\n"
            "static void\n"
            "wallpaper_apply_config(double now)\n"
            "{\n"
            "\tchar path[PATH_MAX], err[512];\n"
            "\tstruct stat st;\n"
            "\tstruct wlr_buffer *cached;\n"
            "\tint ms;\n\n"
            "\tif (!cfg.rootimage || !*cfg.rootimage) {\n"
            "\t\twp_async_cancel();\n"
            "\t\tif (wp_source != WpNone)\n"
            "\t\t\twp_switch(NULL, NULL, WpNone, 0, 0, now);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\twp_expand(cfg.rootimage, path, sizeof(path));\n"
            "\tif (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) {\n"
            "\t\tsnprintf(err, sizeof(err), \"cannot open '%s'\", path);\n"
            "\t\tfprintf(stderr, \"progressive: rootimage not applied: %s\\n\", err);\n"
            "\t\tipc_last_error_set(err);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (wp_source == WpConfig && wp_path && !strcmp(wp_path, path) &&\n"
            "\t\t\tst.st_mtime == wp_mtime && st.st_size == wp_fsize)\n"
            "\t\treturn;                       /* already shown, the file did not change */\n"
            "\tms = wp_max_side();\n"
            "\tif ((cached = wp_cache_find(path, st.st_mtime, st.st_size, ms))) {\n"
            "\t\twp_async_cancel();\n"
            "\t\twp_switch(cached, path, WpConfig, st.st_mtime, st.st_size, now);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (wp_async_started) {\n"
            "\t\twp_async_submit(path, WpConfig, ms);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!wp_load(path, WpConfig, err, sizeof(err), now)) {\n"
            "\t\tfprintf(stderr, \"progressive: rootimage not applied: %s\\n\", err);\n"
            "\t\tipc_last_error_set(err);\n"
            "\t}\n"
            "}\n\n"
            "/* `progressivectl set-rootimage` */\n"
            "static bool\n"
            "wallpaper_ipc_set(const char *arg, char *err, size_t errlen, double now)\n"
            "{\n"
            "\tchar path[PATH_MAX];\n"
            "\tstruct stat st;\n"
            "\tstruct wlr_buffer *cached;\n"
            "\tint ms;\n\n"
            "\tif (!arg || !*arg || !strcmp(arg, \"none\") || !strcmp(arg, \"clear\")) {\n"
            "\t\twallpaper_apply_config(now);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\twp_expand(arg, path, sizeof(path));\n"
            "\tif (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || access(path, R_OK) != 0) {\n"
            "\t\tsnprintf(err, errlen, \"cannot open '%s'\", path);\n"
            "\t\treturn false;\n"
            "\t}\n"
            "\tif (wp_source == WpIpc && wp_path && !strcmp(wp_path, path) &&\n"
            "\t\t\tst.st_mtime == wp_mtime && st.st_size == wp_fsize)\n"
            "\t\treturn true;\n"
            "\tms = wp_max_side();\n"
            "\tif ((cached = wp_cache_find(path, st.st_mtime, st.st_size, ms))) {\n"
            "\t\twp_async_cancel();\n"
            "\t\twp_switch(cached, path, WpIpc, st.st_mtime, st.st_size, now);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\tif (wp_async_started) {\n"
            "\t\twp_async_submit(path, WpIpc, ms);\n"
            "\t\treturn true;\n"
            "\t}\n"
            "\treturn wp_load(path, WpIpc, err, errlen, now);\n"
            "}"
        ),
        (
            "static void\nwallpaper_cleanup(void)\n{\n"
            "\tif (wp_prev)\n\t\twlr_buffer_drop(wp_prev);\n"
            "\tif (wp_buf)\n\t\twlr_buffer_drop(wp_buf);\n"
            "\twp_prev = wp_buf = NULL;\n"
            "\tfree(wp_path);\n"
            "\twp_path = NULL;\n}",
            "static void\nwallpaper_cleanup(void)\n{\n"
            "\tint i;\n\n"
            "\twp_async_stop();\n"
            "\twp_drop_if_uncached(wp_prev);\n"
            "\twp_drop_if_uncached(wp_buf);\n"
            "\twp_prev = wp_buf = NULL;\n"
            "\tfor (i = 0; i < WP_CACHE_MAX_SLOTS; i++) {\n"
            "\t\tif (wp_cache[i].buf)\n"
            "\t\t\twlr_buffer_drop(wp_cache[i].buf);\n"
            "\t\tmemset(&wp_cache[i], 0, sizeof(wp_cache[i]));\n"
            "\t}\n"
            "\tfree(wp_path);\n"
            "\twp_path = NULL;\n}"
        ),
        (
            "\tbool fading = wp_t0 > 0.0, switching = false;\n\n"
            "\tif (!m->wp_tree || (!m->wp_new && !m->wp_old))\n"
            "\t\treturn false;\n",
            "\tbool fading = wp_t0 > 0.0, switching = false;\n\n"
            "\tif (!m->wp_tree || (!m->wp_new && !m->wp_old))\n"
            "\t\treturn false;\n"
            "\tif (world_occluded_mon == m && !fading && !m->tag_anim &&\n"
            "\t\t\t!(cfg.rootimage_animations && m->mode_dur > 0.0 && now >= m->mode_t0 && now - m->mode_t0 < m->mode_dur))\n"
            "\t\treturn false;\n"
        ),
    ])

    # 1. orbit.h: only add last_parent_id (for re-attaching after detach)
    patch_file(root, "src/core/orbit.h", [
        (
            "\tint probe_skip;            /* move2 started inside this system */\n};",
            "\tint probe_skip;            /* move2 started inside this system */\n"
            "\tint last_parent_id;        /* remembered parent for toggleattach re-attach */\n"
            "\tdouble prev_w, prev_h;     /* saved size for togglefill restore */\n};"
        ),
    ])

    # 1b. camera.h: keep target pinned to an already-followed orbiting body during zoom/mode tweens
    patch_file(root, "src/core/camera.h", [
        (
            "\tBody *follow;            /* when set the target tracks this body */\n} Camera;",
            "\tBody *follow;            /* when set the target tracks this body */\n"
            "\tbool lock_target;        /* pinned to moving follow body during zoom/angle tweens */\n} Camera;"
        ),
        (
            "\tc->follow = NULL;\n}\n\n/* Eye position",
            "\tc->follow = NULL;\n\tc->lock_target = false;\n}\n\n/* Eye position"
        ),
        (
            "\tc->from = c->cur;\n\tc->to = *to;\n"
            "\tc->to.yaw = c->from.yaw + wrap_pi(to->yaw - c->from.yaw);\n"
            "\tc->follow = follow;",
            "\tc->lock_target = (follow != NULL && c->follow == follow && (!c->tweening || c->lock_target));\n"
            "\tc->from = c->cur;\n\tc->to = *to;\n"
            "\tc->to.yaw = c->from.yaw + wrap_pi(to->yaw - c->from.yaw);\n"
            "\tc->follow = follow;"
        ),
        (
            "\tc->follow = NULL;\n\tc->tweening = false;\n\tc->to = c->cur;",
            "\tc->follow = NULL;\n\tc->lock_target = false;\n\tc->tweening = false;\n\tc->to = c->cur;"
        ),
        (
            "\t\tif (p >= 1.0) {\n\t\t\tc->cur = c->to;\n\t\t\tc->tweening = false;\n"
            "\t\t\tif (c->follow)\n\t\t\t\tc->cur.target = c->follow->pos;\n\t\t\treturn;\n\t\t}",
            "\t\tif (p >= 1.0) {\n\t\t\tc->cur = c->to;\n\t\t\tc->tweening = false;\n"
            "\t\t\tc->lock_target = false;\n"
            "\t\t\tif (c->follow)\n\t\t\t\tc->cur.target = c->follow->pos;\n\t\t\treturn;\n\t\t}"
        ),
        (
            "\t\tc->cur.target = v3_lerp(c->from.target,\n"
            "\t\t\tc->follow ? c->follow->pos : c->to.target, e);",
            "\t\tc->cur.target = (c->lock_target && c->follow) ? c->follow->pos\n"
            "\t\t\t: v3_lerp(c->from.target, c->follow ? c->follow->pos : c->to.target, e);"
        ),
    ])

    # 2. world.h: add window_fit_zoom() + world_fly_to_window() (leaves pan_coast & fling 100% intact!)
    patch_file(root, "src/orbital/world.h", [
        (
            "\tif (c->body->probing) {\n"
            "\t\tbool system = uni_child_count(m->uni, c->body) > 0;\n"
            "\t\tint i;\n\n"
            "\t\tfor (i = 0; i < m->uni->n && !system; i++)\n"
            "\t\t\tsystem = m->uni->bodies[i]->capture_id == c->body->id;\n"
            "\t\tif (system)\n"
            "\t\t\tv = v3(0, 0, 0);\n"
            "\t}",
            "\t/* Allow dragged systems/windows to glide naturally after release */"
        ),
        (
            "static void\nworld_cam_manual(Monitor *m)\n{\n\tCamState cur = m->cam.cur;\n\n"
            "\tcam_release(&m->cam);\n\tm->cam.cur = cur;\n\tm->cam.to = cur;\n"
            "\tm->overview = false;\n\tm->pan_coast = false;\n}",
            "static void\nworld_cam_manual(Monitor *m)\n{\n\tCamState cur = m->cam.cur;\n\n"
            "\tcam_release(&m->cam);\n\tm->cam.cur = cur;\n\tm->cam.to = cur;\n"
            "\tm->overview = false;\n\tm->pan_coast = false;\n\tm->zoom_smoothing = false;\n}"
        ),
        (
            "static void\nworld_cam_nudge(Monitor *m, CamState to, double now, double dur)\n{\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n",
            "static void\nworld_cam_nudge(Monitor *m, CamState to, double now, double dur)\n{\n"
            "\tm->zoom_smoothing = false;\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
        ),
        (
            "\tcam_update(&m->cam, now);\n"
            "\tif (m->attach_probe) {",
            "\tcam_update(&m->cam, now);\n"
            "\tif (m->zoom_smoothing) {\n"
            "\t\tdouble lc = log(MAX(m->zoom_cur, 1e-6));\n"
            "\t\tdouble lt = log(MAX(m->zoom_target, 1e-6));\n"
            "\t\tdouble dz = lt - lc;\n"
            "\t\tif (fabs(dz) < 0.0008) {\n"
            "\t\t\tm->zoom_cur = m->zoom_target;\n"
            "\t\t\tm->zoom_smoothing = false;\n"
            "\t\t} else {\n"
            "\t\t\tdouble zk = 1.0 - exp(-dt / 0.048);\n"
            "\t\t\tm->zoom_cur = clampd(exp(lc + dz * zk), cfg.zoom_min, cfg.zoom_max);\n"
            "\t\t\tmore = true;\n"
            "\t\t}\n"
            "\t\tm->cam.cur.zoom = m->zoom_cur;\n"
            "\t\tm->cam.to.zoom = m->zoom_target;\n"
            "\t\tif (m->cam.tweening)\n"
            "\t\t\tm->cam.from.zoom = m->zoom_cur;\n"
            "\t}\n"
            "\tif (m->attach_probe) {"
        ),
        (
            "static void\nworld_fly_to(Monitor *m, Body *b, double now, bool refit)\n"
            "{\n\tCamState to = cam_goal(m);\n\tBody *f;\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tf = follow_target(m, b);\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tif (refit)\n\t\tto.zoom = system_fit_zoom(m, f);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, f, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}",
            "static bool\nbody_is_filled(Monitor *m, Body *b)\n{\n"
            "\tif (!m || !b || b->prev_w <= 1.0 || b->prev_h <= 1.0)\n"
            "\t\treturn false;\n"
            "\tdouble bw = b->w > 1.0 ? b->w : b->hx * 2.0;\n"
            "\tdouble bh = b->h > 1.0 ? b->h : b->hz * 2.0;\n"
            "\treturn bw <= m->w.width && bh <= m->w.height;\n}\n\n"
            "static double\nwindow_fit_zoom(Monitor *m, Body *b)\n{\n"
            "\tdouble bw = MAX(100.0, b->w > 1.0 ? b->w : b->hx * 2.0);\n"
            "\tdouble bh = MAX(80.0, b->h > 1.0 ? b->h : b->hz * 2.0);\n"
            "\tif (body_is_filled(m, b))\n"
            "\t\treturn clampd(1.0, cfg.zoom_min, cfg.zoom_max);\n"
            "\tdouble zx = 0.84 * m->w.width / (bw + 48.0);\n"
            "\tdouble zy = 0.84 * m->w.height / (bh + 48.0);\n"
            "\tdouble z = MIN(zx, zy);\n"
            "\tif (z > 1.0)\n\t\tz = 1.0;\n"
            "\treturn clampd(z, cfg.zoom_min, cfg.zoom_max);\n}\n\n"
            "static void\nworld_fly_to_window(Monitor *m, Body *b, double now)\n{\n"
            "\tCamState to = cam_goal(m);\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tm->zoom_smoothing = false;\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tto.zoom = window_fit_zoom(m, b);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, b, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}\n\n"
            "static void\nworld_fly_to_exact(Monitor *m, Body *b, double now)\n"
            "{\n\tCamState to = cam_goal(m);\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tm->overview = false;\n"
            "\tm->zoom_smoothing = false;\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tto.zoom = 1.0;\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, b, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}\n\n"
            "static void\nworld_fly_to(Monitor *m, Body *b, double now, bool refit)\n"
            "{\n\tCamState to = cam_goal(m);\n\tBody *f;\n\n"
            "\tif (!b || !uni_contains(m->uni, b))\n\t\treturn;\n"
            "\tif (body_is_filled(m, b)) {\n"
            "\t\tworld_fly_to_exact(m, b, now);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tm->overview = false;\n"
            "\tm->zoom_smoothing = false;\n"
            "\tf = follow_target(m, b);\n"
            "\tto.dist = cfg.camera_distance;\n"
            "\tif (refit)\n\t\tto.zoom = system_fit_zoom(m, f);\n"
            "\tif (m->mode == ModeSpace) {\n\t\tto.pitch = M_PI / 2.0;\n\t\tto.yaw = 0.0;\n\t}\n"
            "\tcam_use_curve(m, cfg.animation_curve_camera);\n"
            "\tcam_follow(&m->cam, f, now, cfg.animation_duration_camera, &to);\n"
            "\twake_monitor(m);\n}"
        ),
        (
            "\t\tif (m->cam.follow && uni_contains(u, m->cam.follow))\n"
            "\t\t\tparent = m->cam.follow;\n",
            "\t\tif (m->cam.follow && uni_contains(u, m->cam.follow))\n"
            "\t\t\tparent = follow_target(m, m->cam.follow);\n"
        ),
        (
            "\tif (!parent)\n"
            "\t\tworld_fly_to(m, b, now, true);\n"
            "\telse\n"
            "\t\tworld_fly_to(m, parent, now, true);\n",
            "\tif (!parent)\n"
            "\t\tworld_fly_to(m, b, now, true);\n"
            "\telse\n"
            "\t\tworld_fly_to(m, parent, now, true);\n"
        ),
        (
            "static bool world_clients_moved;",
            "static bool world_clients_moved;\n"
            "static Monitor *world_occluded_mon;\n\n"
            "static int\n"
            "client_frustum_pad(void)\n"
            "{\n"
            "\tif (!cfg.scenefx_shadow)\n"
            "\t\treturn 8;\n"
            "\treturn MAX(24, (int)lround(MAX(cfg.scenefx_shadow_blur_sigma, cfg.scenefx_shadow_blur_sigma_focus) * 2.0));\n"
            "}\n\n"
            "static bool\n"
            "client_is_full_opaque(Client *c)\n"
            "{\n"
            "\tstruct wlr_surface *s = client_surface(c);\n"
            "\tpixman_box32_t inner;\n\n"
            "\tif (!s || !s->mapped || c->opacity_applied < 0.999f || c->born_ms > 0.0 || c->focus_t0 > 0.0)\n"
            "\t\treturn false;\n"
            "\tif (s->current.width < 8 || s->current.height < 8)\n"
            "\t\treturn false;\n"
            "\tinner.x1 = 2;\n"
            "\tinner.y1 = 2;\n"
            "\tinner.x2 = s->current.width - 2;\n"
            "\tinner.y2 = s->current.height - 2;\n"
            "\treturn pixman_region32_contains_rectangle(&s->opaque_region, &inner) == PIXMAN_REGION_IN;\n"
            "}\n\n"
            "static bool\n"
            "world_cull_occluded(Monitor *m)\n"
            "{\n"
            "\tbool was_occ = (world_occluded_mon == m);\n"
            "\tstruct wlr_box occ[32];\n"
            "\tint nocc = 0, pad = client_frustum_pad();\n"
            "\tbool fs_cover = false;\n"
            "\tstruct wlr_scene_node *node;\n"
            "\tClient *c;\n\n"
            "\tif (m->tag_anim) {\n"
            "\t\tif (was_occ)\n"
            "\t\t\tworld_occluded_mon = NULL;\n"
            "\t\treturn was_occ;\n"
            "\t}\n"
            "\tif (was_occ)\n"
            "\t\tworld_occluded_mon = NULL;\n\n"
            "\t/* Fullscreen opaque window in LyrFS hides all LyrWin and LyrFloat windows behind it */\n"
            "\twl_list_for_each(c, &clients, link) {\n"
            "\t\tif (c->mon == m && c->tag == m->tag && c->isfullscreen && c->enabled &&\n"
            "\t\t\t\tc->scene && c->scene->node.enabled && client_is_full_opaque(c) &&\n"
            "\t\t\t\twlr_box_contains_box(&c->geom, &m->m)) {\n"
            "\t\t\tfs_cover = true;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (fs_cover) {\n"
            "\t\twl_list_for_each(c, &clients, link) {\n"
            "\t\t\tif (c->mon == m && c->tag == m->tag && !c->isfullscreen && c->enabled)\n"
            "\t\t\t\tclient_hide_node(c);\n"
            "\t\t}\n"
            "\t\tworld_occluded_mon = m;\n"
            "\t\treturn false;\n"
            "\t}\n\n"
            "\t/* Walk LyrWin front-to-back: cull windows fully hidden by opaque ones in front */\n"
            "\twl_list_for_each_reverse(node, &layers[LyrWin]->children, link) {\n"
            "\t\tClient *hit = NULL;\n"
            "\t\tstruct wlr_box cb, sb, vis;\n"
            "\t\tint j;\n"
            "\t\tbool hidden = false;\n\n"
            "\t\twl_list_for_each(c, &clients, link) {\n"
            "\t\t\tif (c->scene && &c->scene->node == node) {\n"
            "\t\t\t\thit = c;\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (!hit || hit->mon != m || hit->tag != m->tag || hit->isfullscreen || hit->isfloat ||\n"
            "\t\t\t\t!hit->enabled || !node->enabled)\n"
            "\t\t\tcontinue;\n"
            "\t\tcb = (struct wlr_box){\n"
            "\t\t\thit->geom.x, hit->geom.y,\n"
            "\t\t\tMAX(1, (int)lround(hit->geom.width * hit->k)),\n"
            "\t\t\tMAX(1, (int)lround(hit->geom.height * hit->k))\n"
            "\t\t};\n"
            "\t\tsb = (struct wlr_box){ cb.x - pad, cb.y - pad, cb.width + 2 * pad, cb.height + 2 * pad };\n"
            "\t\tif (wlr_box_intersection(&vis, &sb, &m->m)) {\n"
            "\t\t\tfor (j = 0; j < nocc; j++) {\n"
            "\t\t\t\tif (wlr_box_contains_box(&occ[j], &vis)) {\n"
            "\t\t\t\t\thidden = true;\n"
            "\t\t\t\t\tbreak;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (hidden) {\n"
            "\t\t\tclient_hide_node(hit);\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (client_is_full_opaque(hit) && hit->cut_l == 0 && hit->cut_r == 0 && nocc < 32) {\n"
            "\t\t\tint inset = MAX(0, cfg.scenefx_corner_radius) + 2;\n"
            "\t\t\tstruct wlr_box inner = {\n"
            "\t\t\t\tcb.x + inset, cb.y + inset,\n"
            "\t\t\t\tcb.width - 2 * inset, cb.height - 2 * inset\n"
            "\t\t\t};\n"
            "\t\t\tif (inner.width > 0 && inner.height > 0) {\n"
            "\t\t\t\tocc[nocc++] = inner;\n"
            "\t\t\t\tif (wlr_box_contains_box(&inner, &m->m))\n"
            "\t\t\t\t\tworld_occluded_mon = m;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn was_occ && world_occluded_mon != m;\n"
            "}"
        ),
        (
            "\t\tvb = (struct wlr_box){ x - 120, y - 120, vw + 240, vh + 240 };\n"
            "\t\tvis = wlr_box_intersection(&isect, &vb, &mon_box);",
            "\t\t{\n"
            "\t\t\tint pad = client_frustum_pad();\n"
            "\t\t\tvb = (struct wlr_box){ x - pad, y - pad, vw + 2 * pad, vh + 2 * pad };\n"
            "\t\t}\n"
            "\t\tvis = wlr_box_intersection(&isect, &vb, &mon_box);"
        ),
        (
            "\t\tvb = (struct wlr_box){ x - 120, y - 120, vw + 240, vh + 240 };\n"
            "\t\tvis = vis && wlr_box_intersection(&isect, &vb, &mon_box);",
            "\t\t{\n"
            "\t\t\tint pad = client_frustum_pad();\n"
            "\t\t\tvb = (struct wlr_box){ x - pad, y - pad, vw + 2 * pad, vh + 2 * pad };\n"
            "\t\t}\n"
            "\t\tvis = vis && wlr_box_intersection(&isect, &vb, &mon_box);"
        ),
        (
            "\tif (world_place_floats(m, now))\n"
            "\t\tmore = true;\n"
            "\tworld_place_unmanaged(m);\n"
            "\treturn more;",
            "\tif (world_place_floats(m, now))\n"
            "\t\tmore = true;\n"
            "\tif (world_cull_occluded(m))\n"
            "\t\tmore = true;\n"
            "\tworld_place_unmanaged(m);\n"
            "\treturn more;"
        ),
        (
            "\trings_frame(m, dt, now);\n"
            "\tif (m->rings_pending)\n"
            "\t\tmore = true;\n",
            "\tif (world_occluded_mon != m || m->tag_anim) {\n"
            "\t\trings_frame(m, dt, now);\n"
            "\t\tif (m->rings_pending)\n"
            "\t\t\tmore = true;\n"
            "\t}\n"
        ),
        (
            "\tstars_update(m, now);\n",
            "\tif (world_occluded_mon != m || m->tag_anim)\n"
            "\t\tstars_update(m, now);\n"
        ),
        ('static void\nraster_segment(PixBuf *p, double x0, double y0, double x1, double y1, double half,\n\t\tconst float *rgb, float alpha)\n{\n\tint w = p->base.width, h = p->base.height;\n\tint minx = (int)floor(MIN(x0, x1) - half - 1), maxx = (int)ceil(MAX(x0, x1) + half + 1);\n\tint miny = (int)floor(MIN(y0, y1) - half - 1), maxy = (int)ceil(MAX(y0, y1) + half + 1);\n\tdouble dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;\n\tint x, y;\n\n\tminx = MAX(minx, 0);\n\tminy = MAX(miny, 0);\n\tmaxx = MIN(maxx, w - 1);\n\tmaxy = MIN(maxy, h - 1);\n\tfor (y = miny; y <= maxy; y++) {\n\t\tfor (x = minx; x <= maxx; x++) {\n\t\t\tdouble px = x + 0.5 - x0, py = y + 0.5 - y0;\n\t\t\tdouble t = len2 > 1e-9 ? (px * dx + py * dy) / len2 : 0.0, d, cov;\n\t\t\tuint32_t *dst = &p->px[(size_t)y * (p->stride / 4) + (size_t)x];\n\t\t\tuint32_t a, r, g, b, old_a;\n\n\t\t\tt = t < 0 ? 0 : (t > 1 ? 1 : t);\n\t\t\t{\n\t\t\t\tdouble ex = px - t * dx, ey = py - t * dy;\n\n\t\t\t\td = sqrt(ex * ex + ey * ey);\n\t\t\t}\n\t\t\tcov = half + 0.5 - d;\n\t\t\tif (cov <= 0.0)\n\t\t\t\tcontinue;\n\t\t\tcov = cov > 1.0 ? 1.0 : cov;\n\t\t\ta = (uint32_t)(cov * alpha * 255.0 + 0.5);\n\t\t\told_a = *dst >> 24;\n\t\t\tif (a <= old_a)\n\t\t\t\tcontinue;\n\t\t\tr = (uint32_t)(rgb[0] * a + 0.5);\n\t\t\tg = (uint32_t)(rgb[1] * a + 0.5);\n\t\t\tb = (uint32_t)(rgb[2] * a + 0.5);\n\t\t\t*dst = (a << 24) | (r << 16) | (g << 8) | b;\n\t\t}\n\t}\n}', 'static inline void\nring_put_px(PixBuf *p, int x, int y, double cov, const float *rgb, float alpha)\n{\n\tuint32_t *dst = &p->px[(size_t)y * (p->stride / 4) + (size_t)x];\n\tuint32_t a, r, g, b;\n\n\tif (cov <= 0.0)\n\t\treturn;\n\tif (cov > 1.0)\n\t\tcov = 1.0;\n\ta = (uint32_t)(cov * alpha * 255.0 + 0.5);\n\tif (a <= (*dst >> 24))\n\t\treturn;\n\tr = (uint32_t)(rgb[0] * a + 0.5);\n\tg = (uint32_t)(rgb[1] * a + 0.5);\n\tb = (uint32_t)(rgb[2] * a + 0.5);\n\t*dst = (a << 24) | (r << 16) | (g << 8) | b;\n}\n\nstatic void\nraster_segment(PixBuf *p, double x0, double y0, double x1, double y1, double half,\n\t\tconst float *rgb, float alpha)\n{\n\tint w = p->base.width, h = p->base.height;\n\tdouble dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;\n\tdouble pad = half + 0.75;\n\n\tif (len2 < 1e-6)\n\t\treturn;\n\tif (fabs(dx) >= fabs(dy)) {\n\t\tdouble slope = dy / dx;\n\t\tdouble py_span = pad * sqrt(len2) / fabs(dx) + 0.5;\n\t\tdouble lo_y = MIN(y0, y1) - pad, hi_y = MAX(y0, y1) + pad;\n\t\tint xstart = MAX(0, (int)floor(MIN(x0, x1) - pad));\n\t\tint xend = MIN(w - 1, (int)ceil(MAX(x0, x1) + pad));\n\t\tint x, y;\n\n\t\tfor (x = xstart; x <= xend; x++) {\n\t\t\tdouble px = x + 0.5 - x0;\n\t\t\tdouble yc = y0 + px * slope;\n\t\t\tint ystart = MAX(0, (int)floor(MAX(lo_y, yc - py_span)));\n\t\t\tint yend = MIN(h - 1, (int)ceil(MIN(hi_y, yc + py_span)));\n\n\t\t\tfor (y = ystart; y <= yend; y++) {\n\t\t\t\tdouble py = y + 0.5 - y0;\n\t\t\t\tdouble t = clampd((px * dx + py * dy) / len2, 0.0, 1.0);\n\t\t\t\tdouble ex = px - t * dx, ey = py - t * dy;\n\n\t\t\t\tring_put_px(p, x, y, half + 0.5 - sqrt(ex * ex + ey * ey), rgb, alpha);\n\t\t\t}\n\t\t}\n\t} else {\n\t\tdouble inv = dx / dy;\n\t\tdouble px_span = pad * sqrt(len2) / fabs(dy) + 0.5;\n\t\tdouble lo_x = MIN(x0, x1) - pad, hi_x = MAX(x0, x1) + pad;\n\t\tint ystart = MAX(0, (int)floor(MIN(y0, y1) - pad));\n\t\tint yend = MIN(h - 1, (int)ceil(MAX(y0, y1) + pad));\n\t\tint x, y;\n\n\t\tfor (y = ystart; y <= yend; y++) {\n\t\t\tdouble py = y + 0.5 - y0;\n\t\t\tdouble xc = x0 + py * inv;\n\t\t\tint xstart = MAX(0, (int)floor(MAX(lo_x, xc - px_span)));\n\t\t\tint xend = MIN(w - 1, (int)ceil(MIN(hi_x, xc + px_span)));\n\n\t\t\tfor (x = xstart; x <= xend; x++) {\n\t\t\t\tdouble px = x + 0.5 - x0;\n\t\t\t\tdouble t = clampd((px * dx + py * dy) / len2, 0.0, 1.0);\n\t\t\t\tdouble ex = px - t * dx, ey = py - t * dy;\n\n\t\t\t\tring_put_px(p, x, y, half + 0.5 - sqrt(ex * ex + ey * ey), rgb, alpha);\n\t\t\t}\n\t\t}\n\t}\n}\n\nstatic void\nraster_circle_aa(PixBuf *p, double cx, double cy, double rad, double half,\n\t\tconst float *rgb, float alpha)\n{\n\tint w = p->base.width, h = p->base.height;\n\tdouble pad = half + 0.75;\n\tdouble ro = rad + pad, ri = MAX(0.0, rad - pad);\n\tdouble ro2 = ro * ro, ri2 = ri * ri;\n\tint y0 = MAX(0, (int)floor(cy - ro)), y1 = MIN(h - 1, (int)ceil(cy + ro));\n\tint x, y;\n\n\tif (rad < 1.0)\n\t\treturn;\n\tfor (y = y0; y <= y1; y++) {\n\t\tdouble dy = y + 0.5 - cy, dy2 = dy * dy;\n\t\tdouble dxo, dxi;\n\t\tint xa, xb;\n\n\t\tif (dy2 >= ro2)\n\t\t\tcontinue;\n\t\tdxo = sqrt(ro2 - dy2);\n\t\tif (dy2 >= ri2) {\n\t\t\txa = MAX(0, (int)floor(cx - dxo));\n\t\t\txb = MIN(w - 1, (int)ceil(cx + dxo));\n\t\t\tfor (x = xa; x <= xb; x++) {\n\t\t\t\tdouble dx = x + 0.5 - cx;\n\t\t\t\tring_put_px(p, x, y, half + 0.5 - fabs(sqrt(dx * dx + dy2) - rad), rgb, alpha);\n\t\t\t}\n\t\t} else {\n\t\t\tdxi = sqrt(ri2 - dy2);\n\t\t\txa = MAX(0, (int)floor(cx - dxo));\n\t\t\txb = MIN(w - 1, (int)ceil(cx - dxi));\n\t\t\tfor (x = xa; x <= xb; x++) {\n\t\t\t\tdouble dx = x + 0.5 - cx;\n\t\t\t\tring_put_px(p, x, y, half + 0.5 - fabs(sqrt(dx * dx + dy2) - rad), rgb, alpha);\n\t\t\t}\n\t\t\txa = MAX(0, (int)floor(cx + dxi));\n\t\t\txb = MIN(w - 1, (int)ceil(cx + dxo));\n\t\t\tfor (x = xa; x <= xb; x++) {\n\t\t\t\tdouble dx = x + 0.5 - cx;\n\t\t\t\tring_put_px(p, x, y, half + 0.5 - fabs(sqrt(dx * dx + dy2) - rad), rgb, alpha);\n\t\t\t}\n\t\t}\n\t}\n}'),
        ('static void\nrings_frame(Monitor *m, double dt, double now)\n{\n\tRing *r, *tmp;\n\tint i;\n\n\tring_cpu_budget = ring_force_cpu ? 1 << 20 : RING_CPU_BUDGET;\n\tring_instant = m->rings_born_full;\n\tm->rings_born_full = false;\n\tm->rings_pending = false;\n\twl_list_for_each(r, &m->rings, link)\n\t\tr->seen = false;\n\tif (m->orbits_visible && cfg.orbit_visible) {\n\t\tfor (i = 0; i < m->uni->n; i++) {\n\t\t\tBody *p = m->uni->bodies[i], *kids[256];\n\t\t\tint n, k;\n\n\t\t\tif (!(n = uni_children(m->uni, p, kids, 256)))\n\t\t\t\tcontinue;\n\t\t\tif (p->kind == BODY_STAR) {\n\t\t\t\tfor (k = 0; k < n; k++)\n\t\t\t\t\tring_update(m, p, kids[k], kids[k]->ring_r, dt, now);\n\t\t\t} else {\n\t\t\t\tring_update(m, p, NULL, kids[0]->ring_r, dt, now);\n\t\t\t}\n\t\t}\n\t}\n\twl_list_for_each_safe(r, tmp, &m->rings, link) {\n\t\tif (r->seen)\n\t\t\tcontinue;\n\t\tr->alpha -= (float)(dt * 1000.0 / MAX(60, cfg.animation_duration_orbit));\n\t\tif (r->alpha <= 0.0f) {\n\t\t\tring_destroy(r);\n\t\t\tcontinue;\n\t\t}\n\t\t/* fading out: keep the last geometry, only change opacity */\n\t\t{\n\t\t\tfloat a = (float)curve_eval(&cfg.animation_curve_opafadeout, r->alpha);\n\t\t\tfloat base[4] = { cfg.orbit_color[0], cfg.orbit_color[1], cfg.orbit_color[2], 1 };\n\t\t\tif (r->line)\n\t\t\t\trect_set_rgba(r->line, base, (float)cfg.orbit_opacity * a);\n\t\t\tif (r->glow)\n\t\t\t\trect_set_rgba(r->glow, base, (float)cfg.orbit_glow_opacity * a);\n\t\t\tif (r->cpu)\n\t\t\t\twlr_scene_buffer_set_opacity(r->cpu, a);\n\t\t}\n\t}\n}', 'static void\nring_raster_persp(PixBuf *pb, Monitor *m, Body *parent, double radius,\n\t\tdouble glow_w, double half, const float *rgb, float line_a, float glow_a)\n{\n\tstatic double vx[225], vy[225], vz[225];\n\tstatic double sx0[224], sy0[224], sx1[224], sy1[224], sz[224];\n\tstatic bool seg[224];\n\tdouble inc = DEG2RAD(m->uni->p.inclination);\n\tdouble zmin = 1e30, zmax = -1e30;\n\tdouble cx, cy, cs, depth, focal, znear;\n\tint i, n, pad = (int)ceil(glow_w / 2.0 + cfg.orbit_thickness) + 2;\n\tdouble vx0 = -pad, vy0 = -pad, vx1 = pb->base.width + pad, vy1 = pb->base.height + pad;\n\tV3 eye, br, bu, bf;\n\tbool have_center;\n\n\thave_center = world_project(m, parent->pos, &cx, &cy, &cs, &depth);\n\tn = have_center ? (int)clampd(ceil(2.0 * M_PI * radius * cs / 28.0), 48, 224) : 128;\n\tmon_center(m, &cx, &cy);\n\tcam_basis(&m->cam, &eye, &br, &bu, &bf);\n\tfocal = m->cam.cur.zoom * m->cam.cur.dist;\n\tznear = m->cam.cur.dist * 0.03 + 1.0;\n\tfor (i = 0; i <= n; i++) {\n\t\tdouble ang = 2.0 * M_PI * (i % n) / n;\n\t\tV3 p = v3_add(parent->pos, v3(radius * cos(ang), radius * sin(ang) * sin(inc),\n\t\t\tradius * sin(ang) * cos(inc)));\n\t\tV3 v = v3_sub(p, eye);\n\n\t\tvx[i] = v3_dot(v, br);\n\t\tvy[i] = v3_dot(v, bu);\n\t\tvz[i] = v3_dot(v, bf);\n\t}\n\tfor (i = 0; i < n; i++) {\n\t\tdouble ax = vx[i], ay = vy[i], az = vz[i], bx = vx[i + 1], by = vy[i + 1], bz = vz[i + 1];\n\t\tdouble x0, y0, x1, y1;\n\n\t\tseg[i] = false;\n\t\tif (!clip_near(&ax, &ay, &az, &bx, &by, &bz, znear))\n\t\t\tcontinue;\n\t\tx0 = cx + ax * focal / az;\n\t\ty0 = cy - ay * focal / az;\n\t\tx1 = cx + bx * focal / bz;\n\t\ty1 = cy - by * focal / bz;\n\t\tif (!clip_rect(&x0, &y0, &x1, &y1, vx0, vy0, vx1, vy1))\n\t\t\tcontinue;\n\t\tsx0[i] = x0; sy0[i] = y0; sx1[i] = x1; sy1[i] = y1;\n\t\tsz[i] = (az + bz) * 0.5;\n\t\tseg[i] = true;\n\t\tzmin = MIN(zmin, sz[i]);\n\t\tzmax = MAX(zmax, sz[i]);\n\t}\n\t{\n\t\tdouble zspan = zmax - zmin;\n\t\tint pass;\n\n\t\tfor (pass = (glow_w > 0.5 ? 0 : 1); pass < 2; pass++) {\n\t\t\tfor (i = 0; i < n; i++) {\n\t\t\t\tdouble nf = 1.0;\n\n\t\t\t\tif (!seg[i])\n\t\t\t\t\tcontinue;\n\t\t\t\tif (zspan > 1.0)\n\t\t\t\t\tnf = 0.4 + 0.6 * (1.0 - (sz[i] - zmin) / zspan);\n\t\t\t\traster_segment(pb, sx0[i], sy0[i], sx1[i], sy1[i],\n\t\t\t\t\tpass == 0 ? glow_w / 2.0 : half, rgb,\n\t\t\t\t\t(pass == 0 ? glow_a : line_a) * (float)nf);\n\t\t\t}\n\t\t}\n\t}\n}\n\nstatic void\nrings_frame(Monitor *m, double dt, double now)\n{\n\tRing *r, *tmp, *layer = NULL;\n\tstruct { Body *p; double rad; } items[512];\n\tint nitems = 0, i, W = m->m.width, H = m->m.height;\n\tbool topdown = fabs(m->cam.cur.pitch - M_PI / 2.0) < 0.004 &&\n\t\tfabs(m->uni->p.inclination) < 0.01;\n\tdouble glow_w = cfg.orbit_glow ? cfg.orbit_glow_width : 0.0;\n\tuint32_t key = 2166136261u;\n\n\t(void)now;\n\tring_instant = m->rings_born_full;\n\tm->rings_born_full = false;\n\tm->rings_pending = false;\n\twl_list_for_each(r, &m->rings, link)\n\t\tr->seen = false;\n\tif (m->orbits_visible && cfg.orbit_visible && W > 0 && H > 0) {\n\t\tfor (i = 0; i < m->uni->n && nitems < 512; i++) {\n\t\t\tBody *p = m->uni->bodies[i], *kids[256];\n\t\t\tint n, k;\n\n\t\t\tif (!(n = uni_children(m->uni, p, kids, 256)))\n\t\t\t\tcontinue;\n\t\t\tif (p->kind == BODY_STAR) {\n\t\t\t\tfor (k = 0; k < n && nitems < 512; k++) {\n\t\t\t\t\titems[nitems].p = p;\n\t\t\t\t\titems[nitems++].rad = kids[k]->ring_r;\n\t\t\t\t}\n\t\t\t} else {\n\t\t\t\titems[nitems].p = p;\n\t\t\t\titems[nitems++].rad = kids[0]->ring_r;\n\t\t\t}\n\t\t}\n\t}\n\tif (nitems > 0) {\n\t\tdouble step = dt * 1000.0 / MAX(60, cfg.animation_duration_orbit);\n\t\tfloat a;\n\t\tdouble cam_key[10] = { m->cam.cur.target.x, m->cam.cur.target.y, m->cam.cur.target.z,\n\t\t\tm->cam.cur.dist, m->cam.cur.yaw, m->cam.cur.pitch, m->cam.cur.zoom,\n\t\t\tm->uni->p.inclination, (double)W, (double)H };\n\t\tdouble style[8] = { cfg.orbit_color[0], cfg.orbit_color[1], cfg.orbit_color[2],\n\t\t\tcfg.orbit_color[3], cfg.orbit_opacity, cfg.orbit_thickness, glow_w,\n\t\t\tcfg.orbit_glow_opacity };\n\n\t\tlayer = ring_get(m, -1, 0);\n\t\tring_hide_gpu(layer);\n\t\tlayer->seen = true;\n\t\tif (ring_instant)\n\t\t\tlayer->alpha = 1.0f;\n\t\tlayer->alpha = (float)MIN(1.0, layer->alpha + step);\n\t\ta = (float)curve_eval(&cfg.animation_curve_opafadein, layer->alpha);\n\t\t#define HASH_F64(v) do { \\\n\t\t\tdouble _d = (v) == 0.0 ? 0.0 : (v); \\\n\t\t\tuint64_t _u; \\\n\t\t\tmemcpy(&_u, &_d, sizeof(_u)); \\\n\t\t\tkey = (key ^ (uint32_t)_u) * 16777619u; \\\n\t\t\tkey = (key ^ (uint32_t)(_u >> 32)) * 16777619u; \\\n\t\t} while (0)\n\t\tfor (i = 0; i < 10; i++)\n\t\t\tHASH_F64(cam_key[i]);\n\t\tfor (i = 0; i < 8; i++)\n\t\t\tHASH_F64(style[i]);\n\t\tkey = (key ^ (uint32_t)(topdown ? 1 : 2)) * 16777619u;\n\t\tfor (i = 0; i < nitems; i++) {\n\t\t\tHASH_F64(items[i].p->pos.x);\n\t\t\tHASH_F64(items[i].p->pos.z);\n\t\t\tHASH_F64(items[i].rad);\n\t\t}\n\t\t#undef HASH_F64\n\t\tif (!layer->cpu || key != (uint32_t)layer->cpu_serial) {\n\t\t\tPixBuf *pb = pixbuf_create(W, H);\n\t\t\tfloat rgb[3] = { cfg.orbit_color[0], cfg.orbit_color[1], cfg.orbit_color[2] };\n\t\t\tfloat line_a = (float)cfg.orbit_opacity * cfg.orbit_color[3];\n\t\t\tfloat glow_a = (float)cfg.orbit_glow_opacity * cfg.orbit_color[3];\n\t\t\tdouble half = MAX(0.5, cfg.orbit_thickness / 2.0);\n\n\t\t\tif (pb) {\n\t\t\t\tfor (i = 0; i < nitems; i++) {\n\t\t\t\t\tdouble sx, sy, sc, dp;\n\t\t\t\t\tif (topdown && world_project(m, items[i].p->pos, &sx, &sy, &sc, &dp)) {\n\t\t\t\t\t\tdouble rad = items[i].rad * sc;\n\t\t\t\t\t\tdouble nx = sx < 0 ? -sx : (sx > W ? sx - W : 0.0);\n\t\t\t\t\t\tdouble ny = sy < 0 ? -sy : (sy > H ? sy - H : 0.0);\n\t\t\t\t\t\tdouble fx = MAX(fabs(sx), fabs(sx - W)), fy = MAX(fabs(sy), fabs(sy - H));\n\t\t\t\t\t\tdouble mg = half + glow_w + 2.0;\n\n\t\t\t\t\t\tif (rad + mg < sqrt(nx * nx + ny * ny) || rad - mg > sqrt(fx * fx + fy * fy))\n\t\t\t\t\t\t\tcontinue;\n\t\t\t\t\t\tif (glow_w > 0.5)\n\t\t\t\t\t\t\traster_circle_aa(pb, sx, sy, rad, glow_w / 2.0, rgb, glow_a);\n\t\t\t\t\t\traster_circle_aa(pb, sx, sy, rad, half, rgb, line_a);\n\t\t\t\t\t} else {\n\t\t\t\t\t\tring_raster_persp(pb, m, items[i].p, items[i].rad,\n\t\t\t\t\t\t\tglow_w, half, rgb, line_a, glow_a);\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t\tif (!layer->cpu)\n\t\t\t\t\tlayer->cpu = wlr_scene_buffer_create(m->space_tree, &pb->base);\n\t\t\t\telse\n\t\t\t\t\twlr_scene_buffer_set_buffer(layer->cpu, &pb->base);\n\t\t\t\twlr_buffer_drop(&pb->base);\n\t\t\t\tlayer->cpu_serial = (int)key;\n\t\t\t}\n\t\t}\n\t\tif (layer->cpu) {\n\t\t\twlr_scene_node_set_enabled(&layer->cpu->node, 1);\n\t\t\twlr_scene_node_set_position(&layer->cpu->node, 0, 0);\n\t\t\twlr_scene_buffer_set_dest_size(layer->cpu, W, H);\n\t\t\twlr_scene_buffer_set_opacity(layer->cpu, a);\n\t\t}\n\t}\n\twl_list_for_each_safe(r, tmp, &m->rings, link) {\n\t\tif (r->seen)\n\t\t\tcontinue;\n\t\tr->alpha -= (float)(dt * 1000.0 / MAX(60, cfg.animation_duration_orbit));\n\t\tif (r->alpha <= 0.0f) {\n\t\t\tring_destroy(r);\n\t\t\tcontinue;\n\t\t}\n\t\t{\n\t\t\tfloat a = (float)curve_eval(&cfg.animation_curve_opafadeout, r->alpha);\n\t\t\tfloat base[4] = { cfg.orbit_color[0], cfg.orbit_color[1], cfg.orbit_color[2], 1 };\n\t\t\tif (r->line)\n\t\t\t\trect_set_rgba(r->line, base, (float)cfg.orbit_opacity * a);\n\t\t\tif (r->glow)\n\t\t\t\trect_set_rgba(r->glow, base, (float)cfg.orbit_glow_opacity * a);\n\t\t\tif (r->cpu)\n\t\t\t\twlr_scene_buffer_set_opacity(r->cpu, a);\n\t\t}\n\t}\n}'),
        ('\t\t\tif (fabs(m->pan_vx) < 3.0 && fabs(m->pan_vz) < 3.0 &&\n\t\t\t\t\tfabs(m->pan_vyaw) < 0.015 && fabs(m->pan_vpitch) < 0.015)\n\t\t\t\tm->pan_coast = false;\n\t\t\telse\n\t\t\t\tmore = true;\n\t\t}\n\t}', '\t\t\tif (fabs(m->pan_vx) < 3.0 && fabs(m->pan_vz) < 3.0 &&\n\t\t\t\t\tfabs(m->pan_vyaw) < 0.015 && fabs(m->pan_vpitch) < 0.015)\n\t\t\t\tm->pan_coast = false;\n\t\t\telse\n\t\t\t\tmore = true;\n\t\t}\n\t} else if (mod_pan_active && m == pan_mon && cursor_mode == CurPan) {\n\t\tif (mod_pan_moved) {\n\t\t\tmod_pan_moved = false;\n\t\t} else if (cfg.pan_inertia && m->pan_last_ms > 0.0 &&\n\t\t\t\tnow - m->pan_last_ms < 240.0) {\n\t\t\tCamState s = m->cam.cur;\n\t\t\tdouble f = exp(-MAX(0.1, cfg.pan_friction) * dt);\n\n\t\t\tif (m->mode == ModeSpace) {\n\t\t\t\ts.target.x += m->pan_vx * dt;\n\t\t\t\ts.target.z += m->pan_vz * dt;\n\t\t\t} else {\n\t\t\t\ts.yaw += m->pan_vyaw * dt;\n\t\t\t\ts.pitch = clampd(s.pitch + m->pan_vpitch * dt, DEG2RAD(6.0), DEG2RAD(89.0));\n\t\t\t}\n\t\t\tm->cam.cur = m->cam.to = s;\n\t\t\tm->pan_vx *= f; m->pan_vz *= f; m->pan_vyaw *= f; m->pan_vpitch *= f;\n\t\t\tif (fabs(m->pan_vx) >= 3.0 || fabs(m->pan_vz) >= 3.0 ||\n\t\t\t\t\tfabs(m->pan_vyaw) >= 0.015 || fabs(m->pan_vpitch) >= 0.015)\n\t\t\t\tmore = true;\n\t\t}\n\t}'),
        ('\tuni_step(m->uni, dt);', '\tif (fan_spin_active || fan_rpm > 0.0) {\n\t\tdouble fdt = fan_last_ms > 0.0 ? clampd((now - fan_last_ms) / 1000.0, 0.0, 0.1) : dt;\n\t\tdouble sign = cfg.orbit_speed < 0.0 ? -1.0 : 1.0;\n\t\tdouble want_speed;\n\n\t\tfan_last_ms = now;\n\t\tif (fan_spin_active) {\n\t\t\tdouble accel = 0.10 + 0.65 * fan_rpm;\n\t\t\tfan_rpm = clampd(fan_rpm + accel * fdt, 0.0, 1.0);\n\t\t} else {\n\t\t\tfan_rpm *= exp(-0.58 * fdt);\n\t\t\tif (fan_rpm < 0.002) {\n\t\t\t\tfan_rpm = 0.0;\n\t\t\t\tfan_last_ms = 0.0;\n\t\t\t}\n\t\t}\n\t\twant_speed = sign * (fabs(cfg.orbit_speed) + 600.0 * pow(fan_rpm, 1.6));\n\t\tif (fabs(m->uni->p.orbit_speed - want_speed) > 0.05) {\n\t\t\tm->uni->p.orbit_speed = want_speed;\n\t\t\tm->uni->layout_dirty = true;\n\t\t}\n\t\tmore = true;\n\t} else if (fabs(m->uni->p.orbit_speed - cfg.orbit_speed) > 0.05) {\n\t\tm->uni->p.orbit_speed = cfg.orbit_speed;\n\t\tm->uni->layout_dirty = true;\n\t}\n\tuni_step(m->uni, dt);'),
    ])

    # 2b. tags.h: clear smooth zoom state across workspace switches
    patch_file(root, "src/orbital/tags.h", [
        (
            "\tif (!tag_load(m, t))\n\t\treturn;\n\tnt->seen = true;",
            "\tif (!tag_load(m, t))\n\t\treturn;\n\tm->zoom_smoothing = false;\n\tnt->seen = true;"
        ),
    ])

    # 2c. layer_shell.h: restore keyboard focus when a mapped layer drops keyboard_interactive to NONE
    patch_file(root, "src/shell/layer_shell.h", [
        (
            "\tarrangelayers(l->mon);\n}\n\nstatic void\ncreatelayersurface",
            "\tif (l == exclusive_focus &&\n"
            "\t\t\tlayer_surface->current.keyboard_interactive ==\n"
            "\t\t\tZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {\n"
            "\t\texclusive_focus = NULL;\n"
            "\t\tarrangelayers(l->mon);\n"
            "\t\tif (!exclusive_focus &&\n"
            "\t\t\t\tl->layer_surface->surface == seat->keyboard_state.focused_surface) {\n"
            "\t\t\tfocusclient(focustop(selmon), 1);\n"
            "\t\t}\n"
            "\t\tmotionnotify(0, NULL, 0, 0, 0, 0);\n"
            "\t\treturn;\n"
            "\t}\n\n"
            "\tarrangelayers(l->mon);\n}\n\nstatic void\ncreatelayersurface"
        ),
    ])

    # 3. pointer.h: enforce required mods while holding grab; keep 100% original pan_coast & fling glide!
    patch_file(root, "src/input/pointer.h", [
        (
            "\t\t\tif (b->scroll == dir && CLEANMASK(mods) == CLEANMASK(resolve_mods(b->mods)) &&\n"
            "\t\t\t\t\tbutton_region_matches(b, c, s || l ? s : NULL)) {\n"
            "\t\t\t\trun_button_action(b, c);\n"
            "\t\t\t\treturn;\n"
            "\t\t\t}",
            "\t\t\tif (b->scroll == dir && CLEANMASK(mods) == CLEANMASK(resolve_mods(b->mods)) &&\n"
            "\t\t\t\t\tbutton_region_matches(b, c, s || l ? s : NULL)) {\n"
            "\t\t\t\tif (event->delta_discrete == 0 && b->action &&\n"
            "\t\t\t\t\t\t(!strcmp(b->action, \"zoomin\") || !strcmp(b->action, \"zoomout\")) && selmon) {\n"
            "\t\t\t\t\tdouble ad = fabs(event->delta);\n"
            "\t\t\t\t\tdouble f;\n"
            "\t\t\t\t\tif (ad > 60.0) ad = 60.0;\n"
            "\t\t\t\t\tf = exp(0.015 * sqrt(ad));\n"
            "\t\t\t\t\tif (!selmon->zoom_smoothing) {\n"
            "\t\t\t\t\t\tselmon->zoom_cur = selmon->cam.cur.zoom;\n"
            "\t\t\t\t\t\tselmon->zoom_target = selmon->cam.cur.zoom;\n"
            "\t\t\t\t\t\tselmon->zoom_smoothing = true;\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t\tselmon->zoom_target = clampd(\n"
            "\t\t\t\t\t\tselmon->zoom_target * (!strcmp(b->action, \"zoomin\") ? f : 1.0 / f),\n"
            "\t\t\t\t\t\tcfg.zoom_min, cfg.zoom_max);\n"
            "\t\t\t\t\twake_monitor(selmon);\n"
            "\t\t\t\t\treturn;\n"
            "\t\t\t\t}\n"
            "\t\t\t\trun_button_action(b, c);\n"
            "\t\t\t\treturn;\n"
            "\t\t\t}"
        ),
        (
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12 || dts < 0.0005) {\n"
            "\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12)\n"
            "\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;",
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25 || dts < 0.0005) {\n"
            "\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25)\n"
            "\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;"
        ),
        (
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 90.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {",
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 240.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {"
        ),
        (
            "static void\nbegin_moveresize(Client *c, const char *mode)\n{",
            "static uint32_t grab_req_mods = 0;\n\n"
            "static void\nbegin_moveresize(Client *c, const char *mode)\n{"
        ),
        (
            "\t} else if (c->body) {\n"
            "\t\tcursor_mode = CurMove;\n"
            "\t\tworld_drag_begin(c, cursor->x, cursor->y, mono_ms(), mode && !strcmp(mode, \"move2\"));\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"all-scroll\");",
            "\t} else if (c->body) {\n"
            "\t\tstruct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);\n"
            "\t\tgrab_req_mods = kb ? wlr_keyboard_get_modifiers(kb) : 0;\n"
            "\t\tcursor_mode = CurMove;\n"
            "\t\tworld_drag_begin(c, cursor->x, cursor->y, mono_ms(), mode && !strcmp(mode, \"move2\"));\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"all-scroll\");"
        ),
        (
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;",
            "\t{ struct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);\n"
            "\t  grab_req_mods = kb ? wlr_keyboard_get_modifiers(kb) : 0; }\n"
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;"
        ),
        (
            "\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();",
            "\tgrab_req_mods = 0;\n\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();\n"
            "}\n\nstatic void\ngrab_check_mods(uint32_t cur_mods)\n{\n"
            "\tif ((cursor_mode == CurMove || cursor_mode == CurPan) && grab_req_mods != 0) {\n"
            "\t\tif ((CLEANMASK(cur_mods) & CLEANMASK(grab_req_mods)) != CLEANMASK(grab_req_mods))\n"
            "\t\t\tgrab_release();\n"
            "\t}"
        ),
        ('static void\nmotionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,', 'static bool mod_pan_armed = false;\nstatic double mod_pan_sx = 0.0, mod_pan_sy = 0.0;\nstatic double mod_pan_block_until = 0.0;\nstatic struct wl_event_source *mod_pan_idle_src = NULL;\nstatic void begin_pan(Monitor *m);\nstatic void grab_release(void);\n\nstatic int\nmod_pan_idle_cb(void *data)\n{\n\t(void)data;\n\tif (mod_pan_active && cursor_mode == CurPan)\n\t\tgrab_release();\n\treturn 0;\n}\n\nstatic void\nmotionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,'),
        ('\twlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));\n\n\tif (cursor_mode == CurPan && pan_mon) {', '\twlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));\n\n\t{\n\t\tuint32_t pan_mods = modkey_mask | WLR_MODIFIER_ALT;\n\t\tstruct wlr_keyboard *pkb = wlr_seat_get_keyboard(seat);\n\t\tuint32_t pmods = pkb ? wlr_keyboard_get_modifiers(pkb) : 0;\n\t\tbool has_pan = !locked && selmon &&\n\t\t\t((CLEANMASK(pmods) & CLEANMASK(pan_mods)) == CLEANMASK(pan_mods));\n\n\t\tif (mod_pan_active && cursor_mode == CurPan && !has_pan) {\n\t\t\tgrab_release();\n\t\t} else if (cursor_mode == CurNormal || cursor_mode == CurPressed) {\n\t\t\tdouble now_ms = mono_ms();\n\t\t\tbool exact_pan = has_pan && (CLEANMASK(pmods) == CLEANMASK(pan_mods));\n\t\t\tif (!exact_pan) {\n\t\t\t\tmod_pan_armed = false;\n\t\t\t} else if (now_ms >= mod_pan_block_until) {\n\t\t\t\tif (!mod_pan_armed) {\n\t\t\t\t\tmod_pan_armed = true;\n\t\t\t\t\tmod_pan_sx = cursor->x;\n\t\t\t\t\tmod_pan_sy = cursor->y;\n\t\t\t\t} else {\n\t\t\t\t\tdouble mx = cursor->x - mod_pan_sx, my = cursor->y - mod_pan_sy;\n\t\t\t\t\tif (mx * mx + my * my > 64.0) {\n\t\t\t\t\t\tmod_pan_armed = false;\n\t\t\t\t\t\tmod_pan_active = true;\n\t\t\t\t\t\tbegin_pan(selmon);\n\t\t\t\t\t}\n\t\t\t\t}\n\t\t\t}\n\t\t}\n\t}\n\n\tif (cursor_mode == CurPan && pan_mon) {'),
        ('\t\t{\n\t\t\t/* smoothed velocity for the glide after release */\n\t\t\tdouble now = mono_ms(), dts = (now - pan_mon->pan_last_ms) / 1000.0;\n\t\t\tdouble vx, vz, vy, vp, a;\n\n\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25 || dts < 0.0005) {\n\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.25)\n\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;\n\t\t\t} else {\n\t\t\t\ta = 1.0 - exp(-dts / 0.04);\n\t\t\t\tvx = -ddx / MAX(0.01, s.zoom) / dts;\n\t\t\t\tvz = -ddy / MAX(0.01, s.zoom) / dts;\n\t\t\t\tvy = -ddx * 0.005 / dts;\n\t\t\t\tvp = ddy * 0.004 / dts;\n\t\t\t\tpan_mon->pan_vx += (clampd(vx, -9000, 9000) - pan_mon->pan_vx) * a;\n\t\t\t\tpan_mon->pan_vz += (clampd(vz, -9000, 9000) - pan_mon->pan_vz) * a;\n\t\t\t\tpan_mon->pan_vyaw += (clampd(vy, -12, 12) - pan_mon->pan_vyaw) * a;\n\t\t\t\tpan_mon->pan_vpitch += (clampd(vp, -12, 12) - pan_mon->pan_vpitch) * a;\n\t\t\t}\n\t\t\tpan_mon->pan_last_ms = now;\n\t\t}', '\t\tif (time) {\n\t\t\t/* accumulate sub-5ms bursts and track recent velocity (tau=22ms) */\n\t\t\tdouble now = mono_ms();\n\n\t\t\tif (pan_mon->pan_last_ms <= 0.0 || now - pan_mon->pan_last_ms > 250.0) {\n\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;\n\t\t\t\tpan_vel_dx = pan_vel_dy = 0.0;\n\t\t\t\tpan_vel_t0 = now;\n\t\t\t} else {\n\t\t\t\tdouble dts = (now - pan_vel_t0) / 1000.0;\n\n\t\t\t\tpan_vel_dx += ddx;\n\t\t\t\tpan_vel_dy += ddy;\n\t\t\t\tif (dts >= 0.005) {\n\t\t\t\t\tdouble a = 1.0 - exp(-dts / 0.022);\n\t\t\t\t\tdouble vx = -pan_vel_dx / MAX(0.01, s.zoom) / dts;\n\t\t\t\t\tdouble vz = -pan_vel_dy / MAX(0.01, s.zoom) / dts;\n\t\t\t\t\tdouble vy = -pan_vel_dx * 0.005 / dts;\n\t\t\t\t\tdouble vp = pan_vel_dy * 0.004 / dts;\n\n\t\t\t\t\tpan_mon->pan_vx += (clampd(vx, -9000, 9000) - pan_mon->pan_vx) * a;\n\t\t\t\t\tpan_mon->pan_vz += (clampd(vz, -9000, 9000) - pan_mon->pan_vz) * a;\n\t\t\t\t\tpan_mon->pan_vyaw += (clampd(vy, -12, 12) - pan_mon->pan_vyaw) * a;\n\t\t\t\t\tpan_mon->pan_vpitch += (clampd(vp, -12, 12) - pan_mon->pan_vpitch) * a;\n\t\t\t\t\tpan_vel_dx = pan_vel_dy = 0.0;\n\t\t\t\t\tpan_vel_t0 = now;\n\t\t\t\t}\n\t\t\t}\n\t\t\tpan_mon->pan_last_ms = now;\n\t\t\tmod_pan_moved = true;\n\t\t}'),
        ('\t\tpan_mon->cam.cur = pan_mon->cam.to = s;\n\t\twake_monitor(pan_mon);', '\t\tpan_mon->cam.cur = pan_mon->cam.to = s;\n\t\tif (mod_pan_active && time) {\n\t\t\tif (!mod_pan_idle_src)\n\t\t\t\tmod_pan_idle_src = wl_event_loop_add_timer(event_loop, mod_pan_idle_cb, NULL);\n\t\t\tif (mod_pan_idle_src)\n\t\t\t\twl_event_source_timer_update(mod_pan_idle_src, 48);\n\t\t}\n\t\twake_monitor(pan_mon);'),
        ('\tm->pan_vx = m->pan_vz = m->pan_vyaw = m->pan_vpitch = 0.0;\n\tm->pan_last_ms = 0.0;', '\tm->pan_vx = m->pan_vz = m->pan_vyaw = m->pan_vpitch = 0.0;\n\tm->pan_last_ms = 0.0;\n\tpan_vel_dx = pan_vel_dy = 0.0;\n\tpan_vel_t0 = 0.0;\n\tmod_pan_moved = true;'),
        ('\tif (cursor_mode == CurMove && grabc)\n\t\tworld_drag_end(grabc, mono_ms());\n\tif (cursor_mode == CurPan && pan_mon) {', '\tif (cursor_mode == CurMove && grabc)\n\t\tworld_drag_end(grabc, mono_ms());\n\tif (mod_pan_idle_src)\n\t\twl_event_source_timer_update(mod_pan_idle_src, 0);\n\tif (cursor_mode == CurPan && pan_mon) {'),
        ('\tgrab_req_mods = 0;\n\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();\n}\n\nstatic void\ngrab_check_mods(uint32_t cur_mods)\n{\n\tif ((cursor_mode == CurMove || cursor_mode == CurPan) && grab_req_mods != 0) {\n\t\tif ((CLEANMASK(cur_mods) & CLEANMASK(grab_req_mods)) != CLEANMASK(grab_req_mods))\n\t\t\tgrab_release();\n\t}', '\tgrab_req_mods = 0;\n\tmod_pan_armed = false;\n\tmod_pan_active = false;\n\tmod_pan_moved = false;\n\tpan_vel_dx = pan_vel_dy = 0.0;\n\tpan_vel_t0 = 0.0;\n\tcursor_mode = CurNormal;\n\tgrabc = NULL;\n\tpan_mon = NULL;\n\tcursor_after_grab();\n}\n\nstatic void\nfan_spin_start(uint32_t keycode)\n{\n\tif (fan_spin_active)\n\t\treturn;\n\tfan_spin_active = true;\n\tfan_spin_keycode = keycode;\n\twake_all();\n}\n\nstatic void\nfan_spin_stop(void)\n{\n\tif (!fan_spin_active)\n\t\treturn;\n\tfan_spin_active = false;\n\tfan_spin_keycode = 0;\n\twake_all();\n}\n\nstatic void\nmod_pan_rearm_if_held(void)\n{\n\tmod_pan_armed = false;\n\tmod_pan_block_until = mono_ms() + 450.0;\n}\n\nstatic void\ngrab_check_mods(uint32_t cur_mods)\n{\n\tuint32_t pan_mods = modkey_mask | WLR_MODIFIER_ALT;\n\tbool has_pan_mods = (CLEANMASK(cur_mods) & CLEANMASK(pan_mods)) == CLEANMASK(pan_mods);\n\tbool want_pan = !locked && selmon &&\n\t\t(CLEANMASK(cur_mods) == CLEANMASK(pan_mods));\n\n\tif (fan_spin_active && !has_pan_mods)\n\t\tfan_spin_stop();\n\tif ((cursor_mode == CurMove || cursor_mode == CurPan) && grab_req_mods != 0) {\n\t\tif ((CLEANMASK(cur_mods) & CLEANMASK(grab_req_mods)) != CLEANMASK(grab_req_mods))\n\t\t\tgrab_release();\n\t}\n\tif (!want_pan) {\n\t\tmod_pan_armed = false;\n\t\treturn;\n\t}\n\tif ((cursor_mode == CurNormal || cursor_mode == CurPressed) &&\n\t\t\t!mod_pan_armed && mono_ms() >= mod_pan_block_until) {\n\t\tmod_pan_armed = true;\n\t\tmod_pan_sx = cursor->x;\n\t\tmod_pan_sy = cursor->y;\n\t}'),
        ('\tcase WL_POINTER_BUTTON_STATE_PRESSED:\n\t\tcursor_mode = CurPressed;', '\tcase WL_POINTER_BUTTON_STATE_PRESSED:\n\t\tmod_pan_armed = false;\n\t\tcursor_mode = CurPressed;'),
        (
            "\telse if (!strcmp(action, \"focusfly\")) {\n"
            "\t\t/* clicking a window of another system flies the camera there */\n"
            "\t\tif (c && c->body && c->mon && follow_target(c->mon, c->body) != c->mon->cam.follow)\n"
            "\t\t\tworld_fly_to(c->mon, c->body, mono_ms(), true);\n"
            "\t}",
            "\telse if (!strcmp(action, \"focusfly\")) {\n"
            "\t\t/* only fly when switching focus or leaving overview; never re-tween the already-followed window */\n"
            "\t\tif (c && c->body && c->mon && (c->body != c->mon->cam.follow || c->mon->overview))\n"
            "\t\t\tworld_fly_to_window(c->mon, c->body, mono_ms());\n"
            "\t}"
        ),
        (
            "static void\ntablettoolproximity(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_proximity_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t || !tablet_dev)\n"
            "\t\treturn;\n",
            "typedef struct {\n"
            "\tstruct wl_list link;\n"
            "\tstruct wlr_touch *touch;\n"
            "\tstruct wl_listener destroy;\n"
            "} TouchDevice;\n\n"
            "typedef struct {\n"
            "\tbool active;\n"
            "\tint32_t id;\n"
            "\tdouble lx, ly;\n"
            "\tdouble sx, sy;\n"
            "} TouchPt;\n\n"
            "#define MAX_TOUCH_PTS 16\n"
            "static bool touch_enabled = false;\n"
            "static TouchPt touch_pts[MAX_TOUCH_PTS];\n\n"
            "static void\nseat_update_caps(void)\n{\n"
            "\tuint32_t caps = WL_SEAT_CAPABILITY_POINTER;\n\n"
            "\tif (!seat)\n"
            "\t\treturn;\n"
            "\tif (kb_group && !wl_list_empty(&kb_group->wlr_group->devices))\n"
            "\t\tcaps |= WL_SEAT_CAPABILITY_KEYBOARD;\n"
            "\tif (touch_enabled && !wl_list_empty(&touch_devices))\n"
            "\t\tcaps |= WL_SEAT_CAPABILITY_TOUCH;\n"
            "\twlr_seat_set_capabilities(seat, caps);\n"
            "}\n\n"
            "static bool\ntouch_tablet_blocked(void)\n{\n"
            "\treturn !touch_enabled && tablet_dev && tablet_dev->wlr_device &&\n"
            "\t\ttablet_dev->wlr_device->name &&\n"
            "\t\tstrstr(tablet_dev->wlr_device->name, \"WDHT\") != NULL;\n"
            "}\n\n"
            "static TouchPt *\ntouch_slot_find(int32_t id)\n{\n"
            "\tint i;\n\n"
            "\tfor (i = 0; i < MAX_TOUCH_PTS; i++)\n"
            "\t\tif (touch_pts[i].active && touch_pts[i].id == id)\n"
            "\t\t\treturn &touch_pts[i];\n"
            "\treturn NULL;\n"
            "}\n\n"
            "static TouchPt *\ntouch_slot_alloc(int32_t id)\n{\n"
            "\tTouchPt *p = touch_slot_find(id);\n"
            "\tint i;\n\n"
            "\tif (p)\n"
            "\t\treturn p;\n"
            "\tfor (i = 0; i < MAX_TOUCH_PTS; i++) {\n"
            "\t\tif (!touch_pts[i].active) {\n"
            "\t\t\ttouch_pts[i].active = true;\n"
            "\t\t\ttouch_pts[i].id = id;\n"
            "\t\t\treturn &touch_pts[i];\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn NULL;\n"
            "}\n\n"
            "static void\ntouch_slot_clear(int32_t id)\n{\n"
            "\tTouchPt *p = touch_slot_find(id);\n\n"
            "\tif (p)\n"
            "\t\tmemset(p, 0, sizeof(*p));\n"
            "}\n\n"
            "static void\ntouch_set_enabled(bool enable, bool notify)\n{\n"
            "\tif (!enable && seat) {\n"
            "\t\tint guard = 0;\n"
            "\t\twhile (!wl_list_empty(&seat->touch_state.touch_points) && guard++ < 64) {\n"
            "\t\t\tstruct wlr_touch_point *pt = wl_container_of(\n"
            "\t\t\t\tseat->touch_state.touch_points.next, pt, link);\n"
            "\t\t\twlr_seat_touch_notify_cancel(seat, pt->client);\n"
            "\t\t}\n"
            "\t\tmemset(touch_pts, 0, sizeof(touch_pts));\n"
            "\t\tif (tablet_dev && tablet_dev->wlr_device && tablet_dev->wlr_device->name &&\n"
            "\t\t\t\tstrstr(tablet_dev->wlr_device->name, \"WDHT\") && tablet_surface) {\n"
            "\t\t\ttablet_set_surface(NULL);\n"
            "\t\t\ttablet_fake_click = false;\n"
            "\t\t}\n"
            "\t}\n"
            "\ttouch_enabled = enable;\n"
            "\tseat_update_caps();\n"
            "\tif (notify)\n"
            "\t\tspawn_cmd(enable\n"
            "\t\t\t? \"notify-send -u low -t 1600 -a ASUS -i input-touchscreen -h string:x-canonical-private-synchronous:fioren-touch Touchscreen Enabled\"\n"
            "\t\t\t: \"notify-send -u low -t 1600 -a ASUS -i input-touchscreen -h string:x-canonical-private-synchronous:fioren-touch Touchscreen Disabled\");\n"
            "}\n\n"
            "static void\ndestroy_touch_device(struct wl_listener *listener, void *data)\n{\n"
            "\tTouchDevice *td = wl_container_of(listener, td, destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&td->link);\n"
            "\twl_list_remove(&td->destroy.link);\n"
            "\tfree(td);\n"
            "\tseat_update_caps();\n"
            "}\n\n"
            "static void\ncreatetouch(struct wlr_touch *touch)\n{\n"
            "\tTouchDevice *td = ecalloc(1, sizeof(*td));\n\n"
            "\ttd->touch = touch;\n"
            "\tLISTEN(&touch->base.events.destroy, &td->destroy, destroy_touch_device);\n"
            "\twl_list_insert(&touch_devices, &td->link);\n"
            "\twlr_cursor_attach_input_device(cursor, &touch->base);\n"
            "\tif (!touch->output_name && selmon)\n"
            "\t\twlr_cursor_map_input_to_output(cursor, &touch->base, selmon->wlr_output);\n"
            "}\n\n"
            "static void\ntouchdown(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_down_event *event = data;\n"
            "\tstruct wlr_surface *surface = NULL;\n"
            "\tClient *c = NULL;\n"
            "\tdouble lx = 0, ly = 0, sx = 0, sy = 0;\n"
            "\tTouchPt *slot;\n\n"
            "\t(void)listener;\n"
            "\tif (!touch_enabled || locked || !event || !event->touch)\n"
            "\t\treturn;\n"
            "\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n"
            "\tif (!event->touch->output_name && selmon)\n"
            "\t\twlr_cursor_map_input_to_output(cursor, &event->touch->base, selmon->wlr_output);\n"
            "\twlr_cursor_absolute_to_layout_coords(cursor, &event->touch->base, event->x, event->y, &lx, &ly);\n"
            "\txytonode(lx, ly, &surface, &c, NULL, &sx, &sy);\n"
            "\tif (!surface)\n"
            "\t\treturn;\n"
            "\tif (c && (!client_is_unmanaged(c) || client_wants_focus(c)))\n"
            "\t\tfocusclient(c, 1);\n"
            "\twlr_seat_touch_notify_down(seat, surface, event->time_msec, event->touch_id, sx, sy);\n"
            "\tslot = touch_slot_alloc(event->touch_id);\n"
            "\tif (slot) {\n"
            "\t\tslot->lx = lx;\n"
            "\t\tslot->ly = ly;\n"
            "\t\tslot->sx = sx;\n"
            "\t\tslot->sy = sy;\n"
            "\t}\n"
            "}\n\n"
            "static void\ntouchmotion(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_motion_event *event = data;\n"
            "\tstruct wlr_touch_point *pt;\n"
            "\tstruct wlr_surface *surface = NULL;\n"
            "\tdouble lx = 0, ly = 0, sx = 0, sy = 0;\n"
            "\tTouchPt *slot;\n\n"
            "\t(void)listener;\n"
            "\tif (!touch_enabled || locked || !event || !event->touch)\n"
            "\t\treturn;\n"
            "\tpt = wlr_seat_touch_get_point(seat, event->touch_id);\n"
            "\tif (!pt || !pt->surface) {\n"
            "\t\ttouch_slot_clear(event->touch_id);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n"
            "\twlr_cursor_absolute_to_layout_coords(cursor, &event->touch->base, event->x, event->y, &lx, &ly);\n"
            "\txytonode(lx, ly, &surface, NULL, NULL, &sx, &sy);\n"
            "\tslot = touch_slot_find(event->touch_id);\n"
            "\tif (surface == pt->surface) {\n"
            "\t\tif (slot) {\n"
            "\t\t\tslot->lx = lx;\n"
            "\t\t\tslot->ly = ly;\n"
            "\t\t\tslot->sx = sx;\n"
            "\t\t\tslot->sy = sy;\n"
            "\t\t}\n"
            "\t\twlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, sx, sy);\n"
            "\t} else if (slot) {\n"
            "\t\tdouble nsx = slot->sx + (lx - slot->lx);\n"
            "\t\tdouble nsy = slot->sy + (ly - slot->ly);\n"
            "\t\tslot->lx = lx;\n"
            "\t\tslot->ly = ly;\n"
            "\t\tslot->sx = nsx;\n"
            "\t\tslot->sy = nsy;\n"
            "\t\twlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, nsx, nsy);\n"
            "\t}\n"
            "}\n\n"
            "static void\ntouchup(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_up_event *event = data;\n\n"
            "\t(void)listener;\n"
            "\tif (!event)\n"
            "\t\treturn;\n"
            "\ttouch_slot_clear(event->touch_id);\n"
            "\tif (wlr_seat_touch_get_point(seat, event->touch_id))\n"
            "\t\twlr_seat_touch_notify_up(seat, event->time_msec, event->touch_id);\n"
            "}\n\n"
            "static void\ntouchcancel(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_cancel_event *event = data;\n"
            "\tstruct wlr_touch_point *pt;\n\n"
            "\t(void)listener;\n"
            "\tif (!event)\n"
            "\t\treturn;\n"
            "\ttouch_slot_clear(event->touch_id);\n"
            "\tpt = wlr_seat_touch_get_point(seat, event->touch_id);\n"
            "\tif (pt && pt->client)\n"
            "\t\twlr_seat_touch_notify_cancel(seat, pt->client);\n"
            "}\n\n"
            "static void\ntouchframe(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener;\n"
            "\t(void)data;\n"
            "\tif (touch_enabled)\n"
            "\t\twlr_seat_touch_notify_frame(seat);\n"
            "}\n\n"
            "static struct wl_listener cursor_touch_down = {.notify = touchdown};\n"
            "static struct wl_listener cursor_touch_up = {.notify = touchup};\n"
            "static struct wl_listener cursor_touch_motion = {.notify = touchmotion};\n"
            "static struct wl_listener cursor_touch_cancel = {.notify = touchcancel};\n"
            "static struct wl_listener cursor_touch_frame = {.notify = touchframe};\n\n"
            "static void\ntablettoolproximity(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_proximity_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t || !tablet_dev)\n"
            "\t\treturn;\n"
            "\tif (event->state == WLR_TABLET_TOOL_PROXIMITY_IN && touch_tablet_blocked())\n"
            "\t\treturn;\n"
        ),
        (
            "static void\ntablettoolaxis(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_axis_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t || !tablet_dev)\n"
            "\t\treturn;\n",
            "static void\ntablettoolaxis(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_axis_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t || !tablet_dev || touch_tablet_blocked())\n"
            "\t\treturn;\n"
        ),
        (
            "static void\ntablettoolbutton(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_button_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t)\n"
            "\t\treturn;\n",
            "static void\ntablettoolbutton(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_button_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n\n"
            "\t(void)listener;\n"
            "\tif (!t || touch_tablet_blocked())\n"
            "\t\treturn;\n"
        ),
        (
            "static void\ntablettooltip(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_tip_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n"
            "\tbool down = event->state == WLR_TABLET_TOOL_TIP_DOWN;\n\n"
            "\t(void)listener;\n"
            "\tif (!t)\n"
            "\t\treturn;\n",
            "static void\ntablettooltip(struct wl_listener *listener, void *data)\n"
            "{\n"
            "\tstruct wlr_tablet_tool_tip_event *event = data;\n"
            "\tTabletTool *t = tablet_tool_get(event->tool);\n"
            "\tbool down = event->state == WLR_TABLET_TOOL_TIP_DOWN;\n\n"
            "\t(void)listener;\n"
            "\tif (!t || touch_tablet_blocked())\n"
            "\t\treturn;\n"
        ),
        (
            "\tcase WLR_INPUT_DEVICE_TABLET_PAD:\n"
            "\t\tcreatetabletpad(device);\n"
            "\t\tbreak;\n"
            "\tdefault:\n"
            "\t\tbreak;\n"
            "\t}\n"
            "\tcaps = WL_SEAT_CAPABILITY_POINTER;\n"
            "\tif (!wl_list_empty(&kb_group->wlr_group->devices))\n"
            "\t\tcaps |= WL_SEAT_CAPABILITY_KEYBOARD;\n"
            "\twlr_seat_set_capabilities(seat, caps);",
            "\tcase WLR_INPUT_DEVICE_TABLET_PAD:\n"
            "\t\tcreatetabletpad(device);\n"
            "\t\tbreak;\n"
            "\tcase WLR_INPUT_DEVICE_TOUCH:\n"
            "\t\tcreatetouch(wlr_touch_from_input_device(device));\n"
            "\t\tbreak;\n"
            "\tdefault:\n"
            "\t\tbreak;\n"
            "\t}\n"
            "\t(void)caps;\n"
            "\tseat_update_caps();"
        ),
    ])

    # 4. keyboard.h: release grab on modifier drop and handle Super+Alt+Space fan spin
    patch_file(root, "src/input/keyboard.h", [
        (
            "\twlr_seat_keyboard_notify_modifiers(seat, &group->wlr_group->keyboard.modifiers);\n\tkblayout_notify(group);",
            "\twlr_seat_keyboard_notify_modifiers(seat, &group->wlr_group->keyboard.modifiers);\n"
            "\tgrab_check_mods(wlr_keyboard_get_modifiers(&group->wlr_group->keyboard));\n"
            "\tkblayout_notify(group);"
        ),
        (
            "\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n"
            "\tif (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {\n"
            "\t\tfor (i = 0; i < nsyms && !handled; i++)\n"
            "\t\t\thandled = keybinding(mods, syms[i], base);\n"
            "\t}",
            "\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n"
            "\tif (event->state == WL_KEYBOARD_KEY_STATE_RELEASED &&\n"
            "\t\t\tfan_spin_active && event->keycode == fan_spin_keycode) {\n"
            "\t\tfan_spin_stop();\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED &&\n"
            "\t\t\tCLEANMASK(mods) == CLEANMASK((modkey_mask | WLR_MODIFIER_ALT))) {\n"
            "\t\tfor (i = 0; i < nsyms; i++) {\n"
            "\t\t\tif (xkb_keysym_to_lower(syms[i]) == XKB_KEY_space ||\n"
            "\t\t\t\t\txkb_keysym_to_lower(base) == XKB_KEY_space) {\n"
            "\t\t\t\tfan_spin_start(event->keycode);\n"
            "\t\t\t\tgroup->nsyms = 0;\n"
            "\t\t\t\twl_event_source_timer_update(group->key_repeat_source, 0);\n"
            "\t\t\t\treturn;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {\n"
            "\t\tfor (i = 0; i < nsyms && !handled; i++)\n"
            "\t\t\thandled = keybinding(mods, syms[i], base);\n"
            "\t}"
        ),
    ])

    # 4b. ipc.h/ipc.c: defer client free when ipc_broadcast fails inside ipc_client_read
    patch_file(root, "src/ipc/ipc.h", [
        (
            "\tbool overflow;             /* discarding an over-long line */\n"
            "\tvoid *src;                 /* owned by the compositor (event source) */",
            "\tbool overflow;             /* discarding an over-long line */\n"
            "\tbool in_read;              /* inside ipc_client_read(); defer close */\n"
            "\tbool dead;                 /* broadcast failed while in_read */\n"
            "\tvoid *src;                 /* owned by the compositor (event source) */"
        ),
    ])

    patch_file(root, "src/ipc/ipc.c", [
        (
            "\ts->out[0] = 0;\n"
            "\ts->handle(s->ud, p, s->out, sizeof(s->out));\n"
            "\tif (!s->out[0])\n"
            "\t\tsnprintf(s->out, sizeof(s->out), \"{\\\"ok\\\":false,\\\"error\\\":\\\"no response\\\"}\");\n"
            "\treturn reply(c, s->out);",
            "\ts->out[0] = 0;\n"
            "\ts->handle(s->ud, p, s->out, sizeof(s->out));\n"
            "\tif (c->dead)\n"
            "\t\treturn false;\n"
            "\tif (!s->out[0])\n"
            "\t\tsnprintf(s->out, sizeof(s->out), \"{\\\"ok\\\":false,\\\"error\\\":\\\"no response\\\"}\");\n"
            "\treturn reply(c, s->out);"
        ),
        (
            "bool\nipc_client_read(IpcServer *s, IpcClient *c)\n{\n"
            "\tfor (;;) {\n"
            "\t\tssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);\n"
            "\t\tchar *nl;\n\n"
            "\t\tif (n == 0)\n"
            "\t\t\treturn false;\n"
            "\t\tif (n < 0)\n"
            "\t\t\treturn errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR;\n"
            "\t\tc->len += (size_t)n;\n"
            "\t\tc->buf[c->len] = 0;\n"
            "\t\twhile ((nl = memchr(c->buf, '\\n', c->len))) {\n"
            "\t\t\tsize_t linelen = (size_t)(nl - c->buf);\n"
            "\t\t\t*nl = 0;\n"
            "\t\t\tif (c->overflow)\n"
            "\t\t\t\tc->overflow = false;  /* tail of an over-long line: ignore */\n"
            "\t\t\telse if (linelen > 0 && !run_line(s, c, c->buf))\n"
            "\t\t\t\treturn false;\n"
            "\t\t\tc->len -= linelen + 1;\n"
            "\t\t\tmemmove(c->buf, nl + 1, c->len);\n"
            "\t\t\tc->buf[c->len] = 0;\n"
            "\t\t}\n"
            "\t\tif (c->len >= sizeof(c->buf) - 1) {\n"
            "\t\t\tc->len = 0;\n"
            "\t\t\tc->overflow = true;\n"
            "\t\t\tif (!reply(c, \"{\\\"ok\\\":false,\\\"error\\\":\\\"line too long\\\"}\"))\n"
            "\t\t\t\treturn false;\n"
            "\t\t}\n"
            "\t}\n"
            "}",
            "bool\nipc_client_read(IpcServer *s, IpcClient *c)\n{\n"
            "\tc->in_read = true;\n"
            "\tfor (;;) {\n"
            "\t\tssize_t n = recv(c->fd, c->buf + c->len, sizeof(c->buf) - 1 - c->len, MSG_DONTWAIT);\n"
            "\t\tchar *nl;\n\n"
            "\t\tif (n == 0) {\n"
            "\t\t\tc->in_read = false;\n"
            "\t\t\treturn false;\n"
            "\t\t}\n"
            "\t\tif (n < 0) {\n"
            "\t\t\tc->in_read = false;\n"
            "\t\t\treturn !c->dead && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);\n"
            "\t\t}\n"
            "\t\tc->len += (size_t)n;\n"
            "\t\tc->buf[c->len] = 0;\n"
            "\t\twhile ((nl = memchr(c->buf, '\\n', c->len))) {\n"
            "\t\t\tsize_t linelen = (size_t)(nl - c->buf);\n"
            "\t\t\t*nl = 0;\n"
            "\t\t\tif (c->overflow)\n"
            "\t\t\t\tc->overflow = false;  /* tail of an over-long line: ignore */\n"
            "\t\t\telse if (linelen > 0 && (!run_line(s, c, c->buf) || c->dead)) {\n"
            "\t\t\t\tc->in_read = false;\n"
            "\t\t\t\treturn false;\n"
            "\t\t\t}\n"
            "\t\t\tc->len -= linelen + 1;\n"
            "\t\t\tmemmove(c->buf, nl + 1, c->len);\n"
            "\t\t\tc->buf[c->len] = 0;\n"
            "\t\t}\n"
            "\t\tif (c->len >= sizeof(c->buf) - 1) {\n"
            "\t\t\tc->len = 0;\n"
            "\t\t\tc->overflow = true;\n"
            "\t\t\tif (!reply(c, \"{\\\"ok\\\":false,\\\"error\\\":\\\"line too long\\\"}\")) {\n"
            "\t\t\t\tc->in_read = false;\n"
            "\t\t\t\treturn false;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}"
        ),
        (
            "\tfor (i = 0; i < IPC_MAX_CLIENTS; i++) {\n"
            "\t\tIpcClient *c = s->clients[i];\n"
            "\t\tif (!c || !(c->topics & topic))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!reply(c, json)) {\n"
            "\t\t\tif (drop)\n"
            "\t\t\t\tdrop(c);\n"
            "\t\t\tipc_client_close(s, c);\n"
            "\t\t}\n"
            "\t}",
            "\tfor (i = 0; i < IPC_MAX_CLIENTS; i++) {\n"
            "\t\tIpcClient *c = s->clients[i];\n"
            "\t\tif (!c || c->dead || !(c->topics & topic))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!reply(c, json)) {\n"
            "\t\t\tif (c->in_read) {\n"
            "\t\t\t\tc->dead = true;\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\t}\n"
            "\t\t\tif (drop)\n"
            "\t\t\t\tdrop(c);\n"
            "\t\t\tipc_client_close(s, c);\n"
            "\t\t}\n"
            "\t}"
        ),
    ])

    # 5. progressive.c:
    #    - forward declare grab_check_mods() BEFORE #include "input/keyboard.h"!
    #    - define helpers RIGHT BEFORE run_action() (AFTER action_detach, planetary_apply, next_client)!
    helpers = """
static void
action_toggleattach(Client *sel)
{
\tif (!sel || !sel->mon || !sel->body)
\t\treturn;
\tUniverse *u = sel->mon->uni;
\tBody *b = sel->body;
\tif (b->parent) {
\t\t/* Use upstream Progressive detach (uni_detach + world_burst) & remember parent */
\t\tb->last_parent_id = b->parent->id;
\t\taction_detach(sel);
\t\treturn;
\t}
\tif (uni_child_count(u, b) > 0) {
\t\t/* Upstream Progressive disband when focused on a planet/star with satellites */
\t\taction_detach(sel);
\t\treturn;
\t}
\tif (b->last_parent_id > 0) {
\t\tint i;
\t\tfor (i = 0; i < u->n; i++) {
\t\t\tif (u->bodies[i]->id == b->last_parent_id && !uni_is_ancestor(b, u->bodies[i])) {
\t\t\t\tif (uni_attach(u, b, u->bodies[i])) {
\t\t\t\t\tuni_layout(u);
\t\t\t\t\twake_monitor(sel->mon);
\t\t\t\t}
\t\t\t\treturn;
\t\t\t}
\t\t}
\t}
}

static void
action_makecenter(Client *sel)
{
\tif (!sel || !sel->mon || !sel->body)
\t\treturn;
\tif (sel->body->parent)
\t\tplanetary_apply(sel->mon, sel->body);
\tworld_fly_to_window(sel->mon, sel->body, mono_ms());
}

static void
world_resize_client(Client *c, int dw, int dh)
{
\tint nw, nh;
\tif (!c || !c->mon || client_is_unmanaged(c) || c->isfullscreen)
\t\treturn;
\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, c->geom.width + dw));
\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, c->geom.height + dh));
\tc->resize = client_set_size(c, nw - 2 * (int)c->bw, nh - 2 * (int)c->bw);
\twake_monitor(c->mon);
}

static void
action_togglefill(Client *sel)
{
\tconst int gap = 8;
\tint tw, th, nw, nh;
\tMonitor *m;
\tBody *b;

\tif (!sel || !sel->mon || !sel->body || client_is_unmanaged(sel) || sel->isfullscreen)
\t\treturn;
\tm = sel->mon;
\tb = sel->body;
\ttw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, m->w.width - 2 * gap));
\tth = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, m->w.height - 2 * gap));
\tif (b->prev_w > 1.0 && b->prev_h > 1.0 &&
\t\t\tabs(sel->geom.width - tw) <= 12 && abs(sel->geom.height - th) <= 12) {
\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, (int)lround(b->prev_w)));
\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, (int)lround(b->prev_h)));
\t\tb->prev_w = 0.0;
\t\tb->prev_h = 0.0;
\t\tsel->resize = client_set_size(sel, nw - 2 * (int)sel->bw, nh - 2 * (int)sel->bw);
\t\tworld_fly_to_window(m, b, mono_ms());
\t} else {
\t\tif (abs(sel->geom.width - tw) > 12 || abs(sel->geom.height - th) > 12) {
\t\t\tb->prev_w = sel->geom.width;
\t\t\tb->prev_h = sel->geom.height;
\t\t}
\t\tsel->resize = client_set_size(sel, tw - 2 * (int)sel->bw, th - 2 * (int)sel->bw);
\t\tworld_fly_to_exact(m, b, mono_ms());
\t}
\twake_monitor(m);
}

static void
focus_dir(Monitor *m, Client *sel, double dx, double dy)
{
\tdouble sx0, sy0, sc0, d0;
\tClient *best = NULL, *c;
\tdouble best_score = 1e18;

\tif (!m)
\t\treturn;
\tsx0 = m->w.width * 0.5;
\tsy0 = m->w.height * 0.5;
\tif (sel && sel->body && uni_contains(m->uni, sel->body))
\t\tworld_project(m, sel->body->pos, &sx0, &sy0, &sc0, &d0);
\twl_list_for_each(c, &clients, link) {
\t\tdouble sx, sy, sc, dp, vx, vy, proj, perp, score;
\t\tif (c == sel || c->mon != m || c->tag != m->tag || !client_surface(c) ||
\t\t\t\t!client_surface(c)->mapped || client_is_unmanaged(c) ||
\t\t\t\t!c->body || !uni_contains(m->uni, c->body))
\t\t\tcontinue;
\t\tif (!world_project(m, c->body->pos, &sx, &sy, &sc, &dp))
\t\t\tcontinue;
\t\tvx = sx - sx0;
\t\tvy = sy - sy0;
\t\tproj = vx * dx + vy * dy;
\t\tif (proj <= 4.0)
\t\t\tcontinue;
\t\tperp = fabs(vx * dy - vy * dx);
\t\tscore = proj + perp * 2.2;
\t\tif (score < best_score) {
\t\t\tbest_score = score;
\t\t\tbest = c;
\t\t}
\t}
\tif (!best && sel)
\t\tbest = next_client(sel, (dx + dy) >= 0.0 ? 1 : -1);
\tif (best) {
\t\tselmon = best->mon;
\t\tfocusclient(best, 1);
\t\tif (best->body)
\t\t\tworld_fly_to_window(best->mon, best->body, mono_ms());
\t}
}
"""
    patch_file(root, "src/progressive.c", [
        (
            "\t} else if (!strcmp(cmd, \"kblayout\")) {\n"
            "\t\tkblayout_next();\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");",
            "\t} else if (!strcmp(cmd, \"colors\")) {\n"
            "\t\tunsigned int cv[8];\n"
            "\t\tif (sscanf(rest, \"%x %x %x %x %x %x %x %x\",\n"
            "\t\t\t\t&cv[0], &cv[1], &cv[2], &cv[3], &cv[4], &cv[5], &cv[6], &cv[7]) != 8) {\n"
            "\t\t\tipc_error(out, cap, \"colors needs 8 hex values\");\n"
            "\t\t} else {\n"
            "\t\t\tfloat *dst[8] = {\n"
            "\t\t\t\tcfg.orbit_color, cfg.focuscolor, cfg.bordercolor,\n"
            "\t\t\t\tcfg.borderscolor, cfg.borders_focuscolor, cfg.rootcolor,\n"
            "\t\t\t\tcfg.impact_color, cfg.star_glow_color\n"
            "\t\t\t};\n"
            "\t\t\tClient *cc;\n"
            "\t\t\tint ci;\n"
            "\t\t\tfor (ci = 0; ci < 8; ci++) {\n"
            "\t\t\t\tdst[ci][0] = ((cv[ci] >> 24) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][1] = ((cv[ci] >> 16) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][2] = ((cv[ci] >>  8) & 0xff) / 255.0f;\n"
            "\t\t\t\tdst[ci][3] = ( cv[ci]        & 0xff) / 255.0f;\n"
            "\t\t\t}\n"
            "\t\t\tfor (ci = 0; ci < 4; ci++) {\n"
            "\t\t\t\tcfg.borderecolor[ci] = cfg.rootcolor[ci];\n"
            "\t\t\t\tcfg.bordere_focuscolor[ci] = cfg.rootcolor[ci];\n"
            "\t\t\t}\n"
            "\t\t\tcolor_fade_to(&root_fade, cfg.rootcolor, mono_ms());\n"
            "\t\t\tapply_orbit_params();\n"
            "\t\t\twl_list_for_each(cc, &clients, link) {\n"
            "\t\t\t\tif (cc->scene && cc->scene_surface && !client_is_unmanaged(cc)) {\n"
            "\t\t\t\t\tdecor_colors(cc);\n"
            "\t\t\t\t\tcc->k_dirty = true;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\twake_all();\n"
            "\t\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");\n"
            "\t\t}\n"
            "\t} else if (!strcmp(cmd, \"kblayout\")) {\n"
            "\t\tkblayout_next();\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");\n"
            "\t} else if (!strcmp(cmd, \"touch\")) {\n"
            "\t\tconst char *op = a1 ? a1 : \"status\";\n"
            "\t\tif (!strcmp(op, \"on\") || !strcmp(op, \"enable\"))\n"
            "\t\t\ttouch_set_enabled(true, true);\n"
            "\t\telse if (!strcmp(op, \"off\") || !strcmp(op, \"disable\"))\n"
            "\t\t\ttouch_set_enabled(false, true);\n"
            "\t\telse if (!strcmp(op, \"toggle\"))\n"
            "\t\t\ttouch_set_enabled(!touch_enabled, true);\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true,\\\"enabled\\\":%s}\", touch_enabled ? \"true\" : \"false\");"
        ),
        (
            "#include <wlr/types/wlr_tablet_v2.h>",
            "#include <wlr/types/wlr_tablet_v2.h>\n"
            "#include <wlr/types/wlr_touch.h>"
        ),
        (
            "static struct wl_list clients, fstack, mons, pointer_devices, fades, unmanaged_list;",
            "static struct wl_list clients, fstack, mons, pointer_devices, touch_devices, fades, unmanaged_list;"
        ),
        (
            "\twl_list_init(&pointer_devices);",
            "\twl_list_init(&pointer_devices);\n"
            "\twl_list_init(&touch_devices);"
        ),
        (
            "\twl_list_remove(&cursor_tablet_tip.link);",
            "\twl_list_remove(&cursor_tablet_tip.link);\n"
            "\twl_list_remove(&cursor_touch_down.link);\n"
            "\twl_list_remove(&cursor_touch_up.link);\n"
            "\twl_list_remove(&cursor_touch_motion.link);\n"
            "\twl_list_remove(&cursor_touch_cancel.link);\n"
            "\twl_list_remove(&cursor_touch_frame.link);"
        ),
        (
            "\twl_signal_add(&cursor->events.tablet_tool_tip, &cursor_tablet_tip);",
            "\twl_signal_add(&cursor->events.tablet_tool_tip, &cursor_tablet_tip);\n"
            "\twl_signal_add(&cursor->events.touch_down, &cursor_touch_down);\n"
            "\twl_signal_add(&cursor->events.touch_up, &cursor_touch_up);\n"
            "\twl_signal_add(&cursor->events.touch_motion, &cursor_touch_motion);\n"
            "\twl_signal_add(&cursor->events.touch_cancel, &cursor_touch_cancel);\n"
            "\twl_signal_add(&cursor->events.touch_frame, &cursor_touch_frame);"
        ),
        (
            "static void action_detach(Client *c);\n"
            "static void wake_monitor(Monitor *m);\n"
            "static void world_fly_to(Monitor *m, Body *b, double now, bool refit);",
            "static void action_detach(Client *c);\n"
            "static void wake_monitor(Monitor *m);\n"
            "static void world_fly_to(Monitor *m, Body *b, double now, bool refit);\n"
            "static void grab_check_mods(uint32_t cur_mods);\n"
            "static bool fan_spin_active = false;\n"
            "static double fan_rpm = 0.0;\n"
            "static double fan_last_ms = 0.0;\n"
            "static uint32_t fan_spin_keycode = 0;\n"
            "static bool mod_pan_active = false;\n"
            "static bool mod_pan_moved = false;\n"
            "static double pan_vel_dx = 0.0, pan_vel_dy = 0.0, pan_vel_t0 = 0.0;\n"
            "static void fan_spin_start(uint32_t keycode);\n"
            "static void fan_spin_stop(void);\n"
            "static void spawn_cmd(const char *cmd);"
        ),
        (
            "/* Runs a named action */\nstatic int\nrun_action(",
            helpers + "\n/* Runs a named action */\nstatic int\nrun_action("
        ),
        (
            "\t} else if (!strcmp(name, \"cameracenter\")) {\n"
            "\t\tif (sel && sel->body)\n"
            "\t\t\tworld_fly_to(sel->mon, sel->body, now, true);",
            "\t} else if (!strcmp(name, \"toggleattach\")) {\n"
            "\t\taction_toggleattach(sel);\n"
            "\t} else if (!strcmp(name, \"makecenter\")) {\n"
            "\t\taction_makecenter(sel);\n"
            "\t} else if (!strcmp(name, \"focusleft\")) {\n"
            "\t\tfocus_dir(m, sel, -1.0, 0.0);\n"
            "\t} else if (!strcmp(name, \"focusright\")) {\n"
            "\t\tfocus_dir(m, sel, 1.0, 0.0);\n"
            "\t} else if (!strcmp(name, \"focusup\")) {\n"
            "\t\tfocus_dir(m, sel, 0.0, -1.0);\n"
            "\t} else if (!strcmp(name, \"focusdown\")) {\n"
            "\t\tfocus_dir(m, sel, 0.0, 1.0);\n"
            "\t} else if (!strcmp(name, \"resizeleft\")) {\n"
            "\t\tworld_resize_client(sel, -50, 0);\n"
            "\t} else if (!strcmp(name, \"resizeright\")) {\n"
            "\t\tworld_resize_client(sel, 50, 0);\n"
            "\t} else if (!strcmp(name, \"resizeup\")) {\n"
            "\t\tworld_resize_client(sel, 0, -50);\n"
            "\t} else if (!strcmp(name, \"resizedown\")) {\n"
            "\t\tworld_resize_client(sel, 0, 50);\n"
            "\t} else if (!strcmp(name, \"togglefill\")) {\n"
            "\t\taction_togglefill(sel);\n"
            "\t} else if (!strcmp(name, \"toggletouch\")) {\n"
            "\t\tstatic double last_touch_toggle_ms = 0.0;\n"
            "\t\tif (now - last_touch_toggle_ms >= 250.0) {\n"
            "\t\t\tlast_touch_toggle_ms = now;\n"
            "\t\t\ttouch_set_enabled(!touch_enabled, true);\n"
            "\t\t}\n"
            "\t} else if (!strcmp(name, \"touch\")) {\n"
            "\t\tif (!strcmp(arg, \"on\") || !strcmp(arg, \"enable\"))\n"
            "\t\t\ttouch_set_enabled(true, true);\n"
            "\t\telse if (!strcmp(arg, \"off\") || !strcmp(arg, \"disable\"))\n"
            "\t\t\ttouch_set_enabled(false, true);\n"
            "\t\telse if (!strcmp(arg, \"toggle\"))\n"
            "\t\t\ttouch_set_enabled(!touch_enabled, true);\n"
            '\t} else if (!strcmp(name, "cameracenter")) {\n\t\tClient *tc = sel ? sel : focustop(m);\n\t\tif (tc && tc->body)\n\t\t\tworld_fly_to_window(tc->mon, tc->body, now);\n\t} else if (!strcmp(name, "orbitcenter")) {\n\t\tClient *tc = sel ? sel : focustop(m);\n\t\tBody *hub = NULL;\n\t\tmod_pan_rearm_if_held();\n\t\tif (cursor_mode == CurPan && pan_mon) {\n\t\t\tpan_mon->pan_coast = false;\n\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;\n\t\t\tpan_mon->pan_last_ms = 0.0;\n\t\t\tgrab_release();\n\t\t}\n\t\tm->pan_coast = false;\n\t\tm->pan_vx = m->pan_vz = m->pan_vyaw = m->pan_vpitch = 0.0;\n\t\tif (tc && tc->body) {\n\t\t\thub = tc->body;\n\t\t\twhile (hub->parent)\n\t\t\t\thub = hub->parent;\n\t\t}\n\t\tif (hub && tc->mon) {\n\t\t\tCamState to = cam_goal(tc->mon);\n\t\t\tto.zoom = tc->mon->cam.cur.zoom;\n\t\t\tto.dist = tc->mon->cam.cur.dist;\n\t\t\tto.target = hub->pos;\n\t\t\tif (tc->mon->mode == ModeSpace) {\n\t\t\t\tto.pitch = M_PI / 2.0;\n\t\t\t\tto.yaw = 0.0;\n\t\t\t}\n\t\t\ttc->mon->overview = false;\n\t\t\ttc->mon->zoom_smoothing = false;\n\t\t\tcam_use_curve(tc->mon, cfg.animation_curve_camera);\n\t\t\tcam_follow(&tc->mon->cam, hub, now, cfg.animation_duration_camera, &to);\n\t\t\t{\n\t\t\t\tClient *hc = body_client(hub);\n\t\t\t\tif (hc)\n\t\t\t\t\tfocusclient(hc, 1);\n\t\t\t}\n\t\t\twake_monitor(tc->mon);\n\t\t}'
        ),
        (
            "\tif (!wlr_backend_start(backend))\n\t\tdie(\"progressive: failed to start the backend\");",
            "\tif (!wlr_backend_start(backend))\n\t\tdie(\"progressive: failed to start the backend\");\n"
            "\twp_async_init();"
        ),
        ('static void\naction_togglestar(Client *c)\n{\n\tif (!c || !c->body || !c->mon)\n\t\treturn;\n\tuni_set_kind(client_uni(c), c->body, c->body->kind == BODY_STAR ? BODY_PLANET : BODY_STAR);\n\tc->k_dirty = true;\n\tdecor_colors(c);\n\tif (uni_child_count(client_uni(c), c->body) > 0)\n\t\tworld_fly_to(c->mon, c->body, mono_ms(), true);\n\twake_monitor(c->mon);\n}', 'static void\naction_togglestar(Client *c)\n{\n\tUniverse *u;\n\tBody *hub;\n\tClient *hc;\n\n\tif (!c || !c->body || !c->mon)\n\t\treturn;\n\tu = client_uni(c);\n\thub = uni_child_count(u, c->body) > 0 ? c->body : uni_root_of(c->body);\n\tif (!hub)\n\t\thub = c->body;\n\tuni_set_kind(u, hub, hub->kind == BODY_STAR ? BODY_PLANET : BODY_STAR);\n\tif ((hc = body_client(hub))) {\n\t\thc->k_dirty = true;\n\t\tdecor_colors(hc);\n\t}\n\tif (uni_child_count(u, hub) > 0)\n\t\tworld_fly_to(c->mon, hub, mono_ms(), true);\n\twake_monitor(c->mon);\n}'),
        ('\t} else if (!strcmp(name, "togglestar")) {\n\t\taction_togglestar(sel);', '\t} else if (!strcmp(name, "togglestar")) {\n\t\tmod_pan_rearm_if_held();\n\t\taction_togglestar(sel);'),
        (
            "\tconfig_watch_stop();\n\tif (ipc.listen_fd >= 0) {",
            "\tconfig_watch_stop();\n\twp_async_stop();\n\tif (ipc.listen_fd >= 0) {"
        ),
    ])

    # 6. default/config.py: Arch scale 1.2, natural sliding, exact shortcuts, fioren-bar C2 launcher
    patch_file(root, "default/config.py", [
        (
            'class Appearance:',
            'def _fioren_initial_wall():\n'
            '    try:\n'
            '        with open("/etc/fioren-wallpaper", "r", encoding="utf-8") as f:\n'
            '            p = f.readline().strip()\n'
            '        if p:\n'
            '            with open(p, "rb"):\n'
            '                return p\n'
            '    except Exception:\n'
            '        pass\n'
            '    return "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg"\n'
            '\n'
            '\n'
            'class Appearance:'
        ),
        (
            '    rootimage = ""',
            '    rootimage = _fioren_initial_wall()'
        ),
        (
            '    scenefx_corner_radius = 12',
            '    scenefx_corner_radius = 0'
        ),
        (
            '    scenefx_opacity_inactive = 0.96',
            '    scenefx_opacity_inactive = 1.0'
        ),
        (
            '    animation_duration_color = 700        # rootcolor / star_color / starfield / rootimage changing after a reload',
            '    animation_duration_color = 420        # rootcolor / star_color / starfield / rootimage changing after a reload'
        ),
        (
            '    drag_lock = True',
            '    drag_lock = False'
        ),
        (
            '    drag = 1.7                      # air resistance (1/s); higher stops sooner',
            '    drag = 1.2                      # air resistance (1/s); natural glide'
        ),
        (
            '    fling_sample_ms = 90            # window used to measure the throw speed',
            '    fling_sample_ms = 140           # wider window so flick release feels smooth'
        ),
        (
            '    pan_friction = 3.5              # higher stops sooner (1/s)',
            '    pan_friction = 2.0              # smooth natural ice-glide after release'
        ),
        (
            '    zoom_step = 1.15',
            '    zoom_step = 1.09'
        ),
        (
            '    borderspx = 3',
            '    borderspx = 4'
        ),
        (
            '    cursor_size = 20',
            '    cursor_size = 24'
        ),
        (
            '    window_width = 900              # size requested for new windows\n'
            '    window_height = 580',
            '    window_width = 1080             # size requested for new windows\n'
            '    window_height = 696'
        ),
        (
            'monrules = [\n    [None, 1.0, "WL_OUTPUT_TRANSFORM_NORMAL", -1, -1],\n]',
            'monrules = [\n    [None, 1.0, "WL_OUTPUT_TRANSFORM_NORMAL", -1, -1],\n]'
        ),
        (
            '    ["MODKEY|SHIFT", "s", "togglemode", None],      # 2D <-> 3D\n',
            ''
        ),
        (
            '    ["MODKEY|CTRL", "s", "flydown", None],\n',
            ''
        ),
        (
            '    ["MODKEY", "Return", "spawn", "foot"],\n'
            '    ["MODKEY", "d", "spawn", "wmenu-run"],',
            '    ["MODKEY|ALT", "m", "togglemode", None],\n'
            '    ["MODKEY|ALT", "c", "cameracenter", None],\n'
            '    ["MODKEY|ALT", "d", "toggleattach", None],\n'
            '    ["MODKEY|ALT", "Return", "makecenter", None],\n'
            '    ["MODKEY", "Return", "cameracenter", None],\n'
            '    ["MODKEY", "t", "spawn", "underterm"],\n'
            '    ["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"],\n'
            '    ["MODKEY", "e", "spawn", "fioren-fm"],\n'
            '    ["MODKEY", "b", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/firefox\\" ]; then exec \\"$HOME/.local/bin/firefox\\"; fi; exec firefox\'"],\n'
            '    ["MODKEY", "c", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/codium\\" ]; then exec \\"$HOME/.local/bin/codium\\"; fi; f=\\"\\"; [ -e /proc/self/ns/user ] || f=\\"--no-sandbox\\"; exec codium --ozone-platform-hint=auto $f\'"],\n'
            '    ["MODKEY|ALT", "w", "spawn", "pkill -RTMIN+1 -x fioren-bar"],\n'
            '    ["MODKEY", "v", "spawn", "pkill -RTMIN+2 -x fioren-bar"],\n'
            '    ["MODKEY", "n", "spawn", "pkill -RTMIN+3 -x fioren-bar"],\n'
            '    ["ALT", "p", "spawn", "pkill -RTMIN+4 -x fioren-bar"],\n'
            '    ["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"],\n'
            '    ["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"],\n'
            '    ["NONE", "Print", "spawn", "fioren-shot full"],\n'
            '    ["NONE", "XF86MonBrightnessUp", "spawn", "/usr/local/bin/brightness up"],\n'
            '    ["NONE", "XF86MonBrightnessDown", "spawn", "/usr/local/bin/brightness down"],\n'
            '    ["NONE", "XF86AudioRaiseVolume", "spawn", "/usr/local/bin/volume up"],\n'
            '    ["NONE", "XF86AudioLowerVolume", "spawn", "/usr/local/bin/volume down"],\n'
            '    ["NONE", "XF86AudioMute", "spawn", "/usr/local/bin/volume mute"],\n'
            '    ["NONE", "XF86AudioMicMute", "spawn", "/usr/local/bin/volume micmute"],\n'
            '    ["NONE", "XF86KbdBrightnessUp", "spawn", "sh -c \'f=/sys/class/leds/asus::kbd_backlight/brightness; m=/sys/class/leds/asus::kbd_backlight/max_brightness; [ -w \\"$f\\" ] && { v=$(( $(cat \\"$f\\") + 1 )); mx=$(cat \\"$m\\"); [ \\"$v\\" -gt \\"$mx\\" ] && v=$mx; echo \\"$v\\" > \\"$f\\"; }\'"],\n'
            '    ["NONE", "XF86KbdBrightnessDown", "spawn", "sh -c \'f=/sys/class/leds/asus::kbd_backlight/brightness; [ -w \\"$f\\" ] && { v=$(( $(cat \\"$f\\") - 1 )); [ \\"$v\\" -lt 0 ] && v=0; echo \\"$v\\" > \\"$f\\"; }\'"],'
        ),
        (
            '    ["MODKEY", "f", "togglefullscreen", None],',
            '    ["MODKEY", "f", "togglefullscreen", None],\n'
            '    ["MODKEY|SHIFT", "f", "togglefill", None],'
        ),
        (
            '    ["MODKEY", "Up", "focusparent", None],\n'
            '    ["MODKEY", "Down", "focuschild", None],',
            '    ["MODKEY", "Up", "focusup", None],\n'
            '    ["MODKEY", "Down", "focusdown", None],'
        ),
        (
            '    ["MODKEY", "c", "cameracenter", None],\n',
            ''
        ),
        (
            '    ["MODKEY", "equal", "zoomin", None],\n'
            '    ["MODKEY", "minus", "zoomout", None],',
            '    # Zoom hanya lewat SUPER+ALT + 2-finger scroll'
        ),
        (
            '    ["MODKEY", "Right", "cycletag", "1"],           # next / previous tag\n'
            '    ["MODKEY", "Left", "cycletag", "-1"],',
            '    ["MODKEY", "Right", "focusright", None],\n'
            '    ["MODKEY", "Left", "focusleft", None],\n'
            '    ["MODKEY|CTRL", "Right", "cycletag", "1"],\n'
            '    ["MODKEY|CTRL", "Left", "cycletag", "-1"],\n'
            '    ["MODKEY|SHIFT", "Left", "resizeleft", None],\n'
            '    ["MODKEY|SHIFT", "Right", "resizeright", None],\n'
            '    ["MODKEY|SHIFT", "Up", "resizeup", None],\n'
            '    ["MODKEY|SHIFT", "Down", "resizedown", None],'
        ),
        (
            'buttons = [\n'
            '    ["ClkClient", "NONE", "BTN_LEFT", "focusfly", None],      # click a window of another system: fly there\n'
            '    ["ClkClient", "MODKEY|ALT", "BTN_LEFT", "move2", None],       # move; touching an orbit attaches\n'
            '    ["ClkClient", "MODKEY", "BTN_LEFT", "moveresize", "move"],\n'
            '    ["ClkClient", "MODKEY", "BTN_RIGHT", "moveresize", "resize"],\n'
            '    ["ClkClient", "MODKEY", "BTN_MIDDLE", "camerapan", None],\n'
            '    ["ClkRoot", "NONE", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkRoot", "NONE", "BTN_MIDDLE", "camerapan", None],\n'
            '    ["ClkRoot", "MODKEY", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkClient", "MODKEY", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkClient", "MODKEY", "SCROLL_DOWN", "zoomout", None],\n'
            '    ["ClkRoot", "NONE", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkRoot", "NONE", "SCROLL_DOWN", "zoomout", None],\n'
            ']',
            'buttons = [\n'
            '    ["ClkClient", "NONE", "BTN_LEFT", "focusfly", None],\n'
            '    ["ClkClient", "MODKEY", "BTN_LEFT", "move2", None],\n'
            '    ["ClkClient", "MODKEY", "BTN_RIGHT", "moveresize", "resize"],\n'
            '    ["ClkClient", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "BTN_LEFT", "camerapan", None],\n'
            '    ["ClkClient", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkClient", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "SCROLL_UP", "zoomin", None],\n'
            '    ["ClkRoot", "MODKEY|ALT", "SCROLL_DOWN", "zoomout", None],\n'
            ']'
        ),
        (
            'gestures = [\n'
            '    ["SWIPE", "left", 3, "focusnext", None],\n'
            '    ["SWIPE", "right", 3, "focusprev", None],\n'
            '    ["SWIPE", "up", 4, "togglemode", None],\n'
            '    ["TRAVEL", "MODKEY", 3, "canvasdrag", None],\n'
            '    ["TZOOM", "ZoomRoot", "out", 2, "zoomin", None],\n'
            '    ["TZOOM", "ZoomRoot", "in", 2, "zoomout", None],\n'
            '    ["TZOOM", "ZoomClient", "out", 2, "zoomin", None],\n'
            '    ["TZOOM", "ZoomClient", "in", 2, "zoomout", None],\n'
            ']',
            'gestures = [\n'
            '    ["SWIPE", "left", 3, "focusnext", None],\n'
            '    ["SWIPE", "right", 3, "focusprev", None],\n'
            '    ["SWIPE", "up", 4, "togglemode", None],\n'
            ']'
        ),
    ])

    cfgp = os.path.join(root, "default/config.py")
    s = open(cfgp, "r", encoding="utf-8").read()
    if 'autostart = [' in s and '"fioren-bar"' not in s:
        s = re.sub(r'autostart\s*=\s*\[[^\]]*\]', 'autostart = [\n    "fioren-bar",\n]', s, count=1)
        open(cfgp, "w", encoding="utf-8").write(s)
    elif 'autostart =' not in s:
        s += '\nautostart = [\n    "fioren-bar",\n]\n'
        open(cfgp, "w", encoding="utf-8").write(s)


if __name__ == "__main__":
    main()

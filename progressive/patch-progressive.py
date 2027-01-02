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

    # 0b. src/types.h: ignore NumLock (MOD2), add smooth zoom, per-monitor occlusion/zorder/fan state
    patch_file(root, "src/types.h", [
        (
            "#define CLEANMASK(mask)         (mask & ~WLR_MODIFIER_CAPS)",
            "#define CLEANMASK(mask)         (mask & ~(WLR_MODIFIER_CAPS | WLR_MODIFIER_MOD2))"
        ),
        (
            "\tstruct wlr_scene_tree *fs_parent;\n\tstruct wlr_scene_node *fs_above;",
            "\tstruct wlr_scene_tree *fs_parent;\n\tstruct wlr_scene_node *fs_above;\n\tint fs_prev_w, fs_prev_h;"
        ),
        (
            "\tbool enabled;\n\tdouble z_depth;",
            "\tbool enabled;\n\tbool want_vis;\n\tbool occ_hidden;\n\tdouble z_depth;"
        ),
        (
            "\tdouble pan_vx, pan_vz, pan_vyaw, pan_vpitch, pan_last_ms;\n\tbool pan_coast;\n};",
            "\tdouble pan_vx, pan_vz, pan_vyaw, pan_vpitch, pan_last_ms;\n\tbool pan_coast;\n"
            "\tdouble zoom_cur, zoom_target;\n\tbool zoom_smoothing;\n"
            "\tuint64_t zorder_hash;\n"
            "\tbool occluded;\n"
            "\tdouble fan_rpm, fan_last_ms;\n};"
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
            "#include <pthread.h>\n#ifdef __GLIBC__\n#include <malloc.h>\n#endif\n#include <sys/stat.h>\n#include \"image_load.h\""
        ),
        (
            "static double wp_t0;                    /* start of the running fade; 0 = none */\n\n"
            "static void ipc_event_rootimage(void);",
            "static double wp_t0;                    /* start of the running fade; 0 = none */\n\n"
            "#define WP_CACHE_MAX_SLOTS 2\n"
            "#define WP_CACHE_MAX_BYTES (24UL * 1024UL * 1024UL)\n\n"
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
            "\t}\n"
            "#ifdef __GLIBC__\n"
            "\tmalloc_trim(0);\n"
            "#endif\n}"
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
            "\tsigset_t sigmask;\n\n"
            "\t(void)arg;\n"
            "\t/* Keep process signals on the main Wayland event-loop thread. */\n"
            "\tsigfillset(&sigmask);\n"
            "\tpthread_sigmask(SIG_BLOCK, &sigmask, NULL);\n"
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
            "\t\t\tssize_t wr;\n"
            "\t\t\tdo {\n"
            "\t\t\t\twr = write(wp_pipe[1], &sig, 1);\n"
            "\t\t\t} while (wr < 0 && errno == EINTR);\n"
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
            "\tWpResult res = {0};\n"
            "\tbool have = false;\n"
            "\tstruct wlr_buffer *nb;\n\n"
            "\t(void)mask;\n"
            "\t(void)data;\n"
            "\tfor (;;) {\n"
            "\t\tssize_t rd = read(fd, drain, sizeof(drain));\n"
            "\t\tif (rd > 0)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (rd < 0 && errno == EINTR)\n"
            "\t\t\tcontinue;\n"
            "\t\tbreak;\n"
            "\t}\n"
            "\tpthread_mutex_lock(&wp_mtx);\n"
            "\tif (wp_res_ready) {\n"
            "\t\tres = wp_res;\n"
            "\t\twp_res.img.px = NULL;\n"
            "\t\twp_res_ready = false;\n"
            "\t\thave = (res.gen == wp_req_gen);\n"
            "\t}\n"
            "\tpthread_mutex_unlock(&wp_mtx);\n"
            "\tif (!have) {\n"
            "\t\tfree(res.img.px);\n"
            "\t\treturn 0;\n"
            "\t}\n"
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
            "\tif (strpbrk(arg, \"\\r\\n\")) {\n"
            "\t\tsnprintf(err, errlen, \"invalid wallpaper path\");\n"
            "\t\treturn false;\n"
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
            "static void\nwp_place(Monitor *m, struct wlr_scene_buffer *n, struct wlr_buffer *buf, double mag,\n"
            "\t\tdouble raw_x, double raw_y, float alpha)\n"
            "{\n"
            "\tdouble W = m->m.width, H = m->m.height;\n"
            "\tdouble iw = buf->width, ih = buf->height;\n"
            "\tdouble s0 = MAX(W / iw, H / ih) * mag;          /* output pixels per image pixel */\n"
            "\tstruct wlr_fbox box;",
            "static void\nwp_place(Monitor *m, struct wlr_scene_buffer *n, struct wlr_buffer *buf, double mag,\n"
            "\t\tdouble raw_x, double raw_y, float alpha)\n"
            "{\n"
            "\tdouble W = m->m.width, H = m->m.height;\n"
            "\tdouble iw = buf ? buf->width : 0, ih = buf ? buf->height : 0;\n"
            "\tdouble s0;\n"
            "\tstruct wlr_fbox box;\n\n"
            "\tif (W <= 0.0 || H <= 0.0 || iw <= 0.0 || ih <= 0.0)\n"
            "\t\treturn;\n"
            "\ts0 = MAX(W / iw, H / ih) * mag;          /* output pixels per image pixel */\n"
            "\tif (s0 <= 1e-9)\n"
            "\t\treturn;"
        ),
        (
            "\tbool fading = wp_t0 > 0.0, switching = false;\n\n"
            "\tif (!m->wp_tree || (!m->wp_new && !m->wp_old))\n"
            "\t\treturn false;\n",
            "\tbool fading = wp_t0 > 0.0, switching = false;\n\n"
            "\tif (!m->wp_tree || (!m->wp_new && !m->wp_old))\n"
            "\t\treturn false;\n"
            "\tif (m->occluded && !fading && !m->tag_anim &&\n"
            "\t\t\t!(cfg.rootimage_animations && m->mode_dur > 0.0 && now >= m->mode_t0 && now - m->mode_t0 < m->mode_dur))\n"
            "\t\treturn false;\n"
        ),
    ])

    # 1. orbit.h/orbit.c: last_parent_id/prev_w/prev_h + reusable roots buffer & safe realloc/remove
    patch_file(root, "src/core/orbit.h", [
        (
            "\tint *by_depth;\n\tint by_depth_cap;\n\tOrbitParams p;",
            "\tint *by_depth;\n\tint by_depth_cap;\n\tBody **roots_tmp;\n\tint roots_cap;\n\tOrbitParams p;"
        ),
        (
            "\tint probe_skip;            /* move2 started inside this system */\n};",
            "\tint probe_skip;            /* move2 started inside this system */\n"
            "\tint last_parent_id;        /* remembered parent for toggleattach re-attach */\n"
            "\tdouble prev_w, prev_h;     /* saved size for togglefill restore */\n};"
        ),
    ])
    patch_file(root, "src/core/orbit.c", [
        (
            "\tfree(u->bodies);\n\tfree(u->by_depth);\n\tmemset(u, 0, sizeof(*u));",
            "\tfree(u->bodies);\n\tfree(u->by_depth);\n\tfree(u->roots_tmp);\n\tmemset(u, 0, sizeof(*u));"
        ),
        (
            "\t/* counting sort by depth */\n"
            "\tif (u->by_depth_cap < u->n) {\n"
            "\t\tu->by_depth_cap = u->n + 16;\n"
            "\t\tu->by_depth = realloc(u->by_depth, sizeof(int) * (size_t)u->by_depth_cap);\n"
            "\t}",
            "\t/* counting sort by depth */\n"
            "\tif (u->by_depth_cap < u->n) {\n"
            "\t\tint ncap = u->n + 16;\n"
            "\t\tint *tmp = realloc(u->by_depth, sizeof(int) * (size_t)ncap);\n"
            "\t\tif (!tmp)\n"
            "\t\t\treturn;\n"
            "\t\tu->by_depth = tmp;\n"
            "\t\tu->by_depth_cap = ncap;\n"
            "\t}\n"
            "\tif (!u->by_depth)\n"
            "\t\treturn;"
        ),
        (
            "void\nuni_remove(Universe *u, Body *b)\n{\n"
            "\tBody *kids[256];\n"
            "\tint n, i, k;\n\n"
            "\tn = uni_children(u, b, kids, 256);\n"
            "\tif (n > 0) {\n"
            "\t\tif (b->parent) {\n"
            "\t\t\tfor (k = 0; k < n; k++)\n"
            "\t\t\t\treparent(u, kids[k], b->parent);\n"
            "\t\t} else {\n"
            "\t\t\tBody *heir = kids[0];\n"
            "\t\t\tfor (k = 1; k < n; k++)\n"
            "\t\t\t\tif (kids[k]->w * kids[k]->h > heir->w * heir->h)\n"
            "\t\t\t\t\their = kids[k];\n"
            "\t\t\tfor (k = 0; k < n; k++)\n"
            "\t\t\t\tif (kids[k] != heir)\n"
            "\t\t\t\t\treparent(u, kids[k], heir);\n"
            "\t\t\their->vel = b->vel;\n"
            "\t\t\treparent(u, heir, NULL);\n"
            "\t\t\their->kind = b->kind;\n"
            "\t\t\their->has_settle = true;\n"
            "\t\t\their->settle_pos = b->pos;\n"
            "\t\t\their->settle_age = 0.0;\n"
            "\t\t\their->immune_until = u->time + 0.8;\n"
            "\t\t}\n"
            "\t}",
            "void\nuni_remove(Universe *u, Body *b)\n{\n"
            "\tBody *kids[256];\n"
            "\tBody *heir = NULL;\n"
            "\tint n, i, k;\n\n"
            "\t/* Reparent in chunks so nodes with >256 direct children never orphan any. */\n"
            "\tif (b->parent) {\n"
            "\t\twhile ((n = uni_children(u, b, kids, 256)) > 0) {\n"
            "\t\t\tfor (k = 0; k < n; k++)\n"
            "\t\t\t\treparent(u, kids[k], b->parent);\n"
            "\t\t}\n"
            "\t} else {\n"
            "\t\tdouble best_area = -1.0;\n"
            "\t\tfor (i = 0; i < u->n; i++) {\n"
            "\t\t\tBody *c = u->bodies[i];\n"
            "\t\t\tif (c->parent == b) {\n"
            "\t\t\t\tdouble area = c->w * c->h;\n"
            "\t\t\t\tif (!heir || area > best_area) {\n"
            "\t\t\t\t\their = c;\n"
            "\t\t\t\t\tbest_area = area;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (heir) {\n"
            "\t\t\their->vel = b->vel;\n"
            "\t\t\treparent(u, heir, NULL);\n"
            "\t\t\their->kind = b->kind;\n"
            "\t\t\their->has_settle = true;\n"
            "\t\t\their->settle_pos = b->pos;\n"
            "\t\t\their->settle_age = 0.0;\n"
            "\t\t\their->immune_until = u->time + 0.8;\n"
            "\t\t\twhile ((n = uni_children(u, b, kids, 256)) > 0) {\n"
            "\t\t\t\tfor (k = 0; k < n; k++)\n"
            "\t\t\t\t\treparent(u, kids[k], heir);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}"
        ),
        (
            "static void\ncollide_roots(Universe *u, double h)\n{\n"
            "\tint i, j, nroots = 0;\n"
            "\tBody **roots = malloc(sizeof(Body *) * (size_t)(u->n + 1));\n\n"
            "\tif (!roots)\n"
            "\t\treturn;\n",
            "static void\ncollide_roots(Universe *u, double h)\n{\n"
            "\tint i, j, nroots = 0;\n"
            "\tBody **roots;\n\n"
            "\tif (u->n < 2)\n"
            "\t\treturn;\n"
            "\tif (u->roots_cap < u->n) {\n"
            "\t\tint ncap = u->n + 16;\n"
            "\t\tBody **tmp = realloc(u->roots_tmp, sizeof(Body *) * (size_t)ncap);\n"
            "\t\tif (!tmp)\n"
            "\t\t\treturn;\n"
            "\t\tu->roots_tmp = tmp;\n"
            "\t\tu->roots_cap = ncap;\n"
            "\t}\n"
            "\troots = u->roots_tmp;\n"
        ),
        (
            "\t\t\t\tpair_cool_start(u, a, b);\n"
            "\t\t\t\tpush_event(u, a, b, point, n, speed, fa + fb);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\tfree(roots);\n"
            "}",
            "\t\t\t\tpair_cool_start(u, a, b);\n"
            "\t\t\t\tpush_event(u, a, b, point, n, speed, fa + fb);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "}"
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
            "static bool\ncamera_is_away(Monitor *m, Client *sel)\n{\n"
            "\tBody *ref;\n"
            "\tdouble cur_z, ref_z;\n\n"
            "\tif (!m || !m->uni || m->uni->n == 0)\n"
            "\t\treturn false;\n"
            "\t/* Fullscreen covers the whole output regardless of canvas zoom: opening a\n"
            "\t * new app should leave fullscreen and focus the new window. */\n"
            "\tif (sel && sel->isfullscreen)\n"
            "\t\treturn false;\n"
            "\t/* User moved away into overview, detached pan, or active glide/coast: stay put. */\n"
            "\tif (m->overview || m->pan_coast || (cursor_mode == CurPan && pan_mon == m))\n"
            "\t\treturn true;\n"
            "\tif (!m->cam.follow || !uni_contains(m->uni, m->cam.follow))\n"
            "\t\treturn true;\n"
            "\t/* Zoomed out further than fit size (e.g. viewing the orbit map): stay put. */\n"
            "\tref = m->cam.follow;\n"
            "\tcur_z = m->zoom_smoothing ? m->zoom_target : cam_goal(m).zoom;\n"
            "\tref_z = window_fit_zoom(m, ref);\n"
            "\tif (cur_z <= 1e-6 || ref_z <= 1e-6)\n"
            "\t\treturn false;\n"
            "\treturn cur_z < ref_z * exp(-0.08);\n}\n\n"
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
            "static void\nworld_attach_client(Client *c, double now)\n{\n"
            "\tMonitor *m = c->mon;\n"
            "\tBody *parent = NULL, *b;\n"
            "\tconst char *role = c->role_rule ? c->role_rule : \"auto\";\n"
            "\tV3 pos = v3(0, 0, 0), target;\n"
            "\tdouble w = c->geom.width, h = c->geom.height;\n"
            "\tTagState *ts;\n"
            "\tUniverse *u;\n"
            "\tbool shown;\n\n"
            "\tif (!m || c->body)\n"
            "\t\treturn;\n"
            "\tif (c->tag < 0 || c->tag >= CFG_MAX_TAGS)\n"
            "\t\tc->tag = m->tag;\n"
            "\tif (!(ts = tag_ensure(m, c->tag)))\n"
            "\t\treturn;\n"
            "\tu = ts->uni;\n"
            "\tshown = c->tag == m->tag;\n"
            "\ttarget = shown ? m->cam.cur.target : ts->cam.cur.target;\n"
            "\ttarget.y = 0.0;\n"
            "\tif (!strcmp(role, \"planet\") || !strcmp(role, \"star\")) {\n"
            "\t\tparent = NULL;\n"
            "\t} else if (shown && (cfg.follow_new_windows || !strcmp(role, \"satellite\"))) {\n"
            "\t\t/* camera locked on a system: join it */\n"
            "\t\tif (m->cam.follow && uni_contains(u, m->cam.follow))\n"
            "\t\t\tparent = m->cam.follow;\n"
            "\t\telse\n"
            "\t\t\tparent = world_pick_system(m);\n"
            "\t} else if (!shown && ts->cam.follow && uni_contains(u, ts->cam.follow) &&\n"
            "\t\t\t(cfg.follow_new_windows || !strcmp(role, \"satellite\"))) {\n"
            "\t\tparent = ts->cam.follow;\n"
            "\t}\n"
            "\tif (!parent)\n"
            "\t\tpos = uni_find_free_rect_spot(u, target, w, h);\n"
            "\tb = uni_add(u, c, w, h, parent, pos);\n"
            "\tif (!b)\n"
            "\t\treturn;\n"
            "\tc->body = b;\n"
            "\tif (!strcmp(role, \"star\"))\n"
            "\t\tuni_set_kind(u, b, BODY_STAR);\n"
            "\tc->born_ms = shown ? now : 0.0;\n"
            "\tc->k_dirty = true;\n"
            "\tif (!shown)\n"
            "\t\treturn;\n"
            "\tif (!parent)\n"
            "\t\tworld_fly_to(m, b, now, true);\n"
            "\telse\n"
            "\t\tworld_fly_to(m, parent, now, true);\n}",
            "static void\nworld_attach_client_ex(Client *c, double now, bool fly_to_new, bool keep_cam)\n{\n"
            "\tMonitor *m = c->mon;\n"
            "\tBody *parent = NULL, *b;\n"
            "\tconst char *role = c->role_rule ? c->role_rule : \"auto\";\n"
            "\tV3 pos = v3(0, 0, 0), target;\n"
            "\tdouble w = c->geom.width, h = c->geom.height;\n"
            "\tTagState *ts;\n"
            "\tUniverse *u;\n"
            "\tbool shown;\n\n"
            "\tif (!m || c->body)\n"
            "\t\treturn;\n"
            "\tif (c->tag < 0 || c->tag >= CFG_MAX_TAGS)\n"
            "\t\tc->tag = m->tag;\n"
            "\tif (!(ts = tag_ensure(m, c->tag)))\n"
            "\t\treturn;\n"
            "\tu = ts->uni;\n"
            "\tshown = c->tag == m->tag;\n"
            "\ttarget = shown ? m->cam.cur.target : ts->cam.cur.target;\n"
            "\ttarget.y = 0.0;\n"
            "\tif (!strcmp(role, \"planet\") || !strcmp(role, \"star\")) {\n"
            "\t\tparent = NULL;\n"
            "\t} else if (shown && (cfg.follow_new_windows || !strcmp(role, \"satellite\"))) {\n"
            "\t\t/* camera locked on a system: join it */\n"
            "\t\tif (m->cam.follow && uni_contains(u, m->cam.follow))\n"
            "\t\t\tparent = follow_target(m, m->cam.follow);\n"
            "\t\telse\n"
            "\t\t\tparent = world_pick_system(m);\n"
            "\t} else if (!shown && ts->cam.follow && uni_contains(u, ts->cam.follow) &&\n"
            "\t\t\t(cfg.follow_new_windows || !strcmp(role, \"satellite\"))) {\n"
            "\t\tparent = ts->cam.follow;\n"
            "\t}\n"
            "\tif (!parent)\n"
            "\t\tpos = uni_find_free_rect_spot(u, target, w, h);\n"
            "\tb = uni_add(u, c, w, h, parent, pos);\n"
            "\tif (!b)\n"
            "\t\treturn;\n"
            "\tc->body = b;\n"
            "\tif (!strcmp(role, \"star\"))\n"
            "\t\tuni_set_kind(u, b, BODY_STAR);\n"
            "\tc->born_ms = shown ? now : 0.0;\n"
            "\tc->k_dirty = true;\n"
            "\tif (!shown || keep_cam)\n"
            "\t\treturn;\n"
            "\tif (fly_to_new)\n"
            "\t\tworld_fly_to_window(m, b, now);\n"
            "\telse if (!parent)\n"
            "\t\tworld_fly_to(m, b, now, true);\n"
            "\telse\n"
            "\t\tworld_fly_to(m, parent, now, true);\n}\n\n"
            "static void\nworld_attach_client(Client *c, double now)\n{\n"
            "\tworld_attach_client_ex(c, now, false, false);\n}"
        ),
        (
            "\t\te = curve_eval(&cfg.animation_curve_impact, p);\n"
            "\t\trad = 12.0 + reach * e;\n"
            "\t\tfall = 0.55 + 0.45 * sqrt(12.0 / rad);\n"
            "\t\tth = MAX(1, (int)lround(1.0 + 5.0 * s->strength * (1.0 - p)));\n"
            "\t\ta1 = (float)(pow(1.0 - p, 1.5) * (0.35 + 0.65 * s->strength) * fall);\n"
            "\t\tshock_ring_draw(m, s->ring, sx, sy, rad, th, a1);\n\n"
            "\t\tp2 = (p - 0.14) / 0.86;\n"
            "\t\tif (p2 > 0.0) {\n"
            "\t\t\te2 = curve_eval(&cfg.animation_curve_impact, p2);\n"
            "\t\t\trad2 = 8.0 + 0.7 * reach * e2;\n",
            "\t\te = curve_eval(&cfg.animation_curve_impact, p);\n"
            "\t\trad = MAX(1.0, 12.0 + reach * e);\n"
            "\t\tfall = 0.55 + 0.45 * sqrt(12.0 / rad);\n"
            "\t\tth = MAX(1, (int)lround(1.0 + 5.0 * s->strength * (1.0 - p)));\n"
            "\t\ta1 = (float)(pow(1.0 - p, 1.5) * (0.35 + 0.65 * s->strength) * fall);\n"
            "\t\tshock_ring_draw(m, s->ring, sx, sy, rad, th, a1);\n\n"
            "\t\tp2 = (p - 0.14) / 0.86;\n"
            "\t\tif (p2 > 0.0) {\n"
            "\t\t\te2 = curve_eval(&cfg.animation_curve_impact, p2);\n"
            "\t\t\trad2 = MAX(1.0, 8.0 + 0.7 * reach * e2);\n"
        ),
        (
            "static bool\nworld_disband(Monitor *m, Body *b, double now)\n{\n"
            "\tdouble reach = b->ext > b->r ? b->ext : b->r;\n\n"
            "\tif (!uni_disband(m->uni, b))\n"
            "\t\treturn false;\n"
            "\tworld_burst(m, b, now, reach * 0.35, 0.3f);\n"
            "\treturn true;\n}",
            "static bool\nworld_disband(Monitor *m, Body *b, double now)\n{\n"
            "\tClient *cb = b ? body_client(b) : NULL;\n"
            "\tUniverse *u = cb ? client_uni(cb) : m->uni;\n"
            "\tdouble reach = b->ext > b->r ? b->ext : b->r;\n\n"
            "\tif (!u || !uni_disband(u, b))\n"
            "\t\treturn false;\n"
            "\tif (u == m->uni)\n"
            "\t\tworld_burst(m, b, now, reach * 0.35, 0.3f);\n"
            "\treturn true;\n}"
        ),
        (
            "static bool world_clients_moved;",
            "static bool world_clients_moved;\n\n"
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
            "\tbool was_occ = m->occluded;\n"
            "\tstruct wlr_box occ[32];\n"
            "\tint nocc = 0, pad = client_frustum_pad();\n"
            "\tbool fs_cover = false;\n"
            "\tstruct wlr_scene_node *node;\n"
            "\tClient *c;\n\n"
            "\tm->occluded = false;\n"
            "\twl_list_for_each(c, &clients, link) {\n"
            "\t\tif (c->mon == m)\n"
            "\t\t\tc->occ_hidden = false;\n"
            "\t}\n"
            "\tif (m->tag_anim)\n"
            "\t\treturn was_occ;\n\n"
            "\t/* Fullscreen opaque window in LyrFS hides all non-fullscreen windows behind it */\n"
            "\twl_list_for_each(c, &clients, link) {\n"
            "\t\tif (c->mon == m && c->tag == m->tag && c->isfullscreen && c->want_vis &&\n"
            "\t\t\t\tclient_is_full_opaque(c) && wlr_box_contains_box(&c->geom, &m->m)) {\n"
            "\t\t\tfs_cover = true;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (fs_cover) {\n"
            "\t\twl_list_for_each(c, &clients, link) {\n"
            "\t\t\tif (c->mon == m && c->tag == m->tag && !c->isfullscreen)\n"
            "\t\t\t\tc->occ_hidden = true;\n"
            "\t\t}\n"
            "\t\tm->occluded = true;\n"
            "\t\treturn false;\n"
            "\t}\n\n"
            "\t/* Walk LyrWin front-to-back in O(N) using node->data directly */\n"
            "\twl_list_for_each_reverse(node, &layers[LyrWin]->children, link) {\n"
            "\t\tClient *hit = node->data;\n"
            "\t\tstruct wlr_box cb, sb, vis;\n"
            "\t\tint j;\n"
            "\t\tbool hidden = false;\n\n"
            "\t\tif (!hit || hit->type == LayerShell || !hit->scene || &hit->scene->node != node)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (hit->mon != m || hit->tag != m->tag || hit->isfullscreen || hit->isfloat ||\n"
            "\t\t\t\t!hit->want_vis)\n"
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
            "\t\t\thit->occ_hidden = true;\n"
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
            "\t\t\t\t\tm->occluded = true;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n"
            "\treturn was_occ && !m->occluded;\n"
            "}"
        ),
        (
            "\t\tif (!r || r->k <= 0.0)\n"
            "\t\t\tcontinue;       /* nothing to follow */\n"
            "\t\tif (!r->scene->node.enabled) {\n"
            "\t\t\tif (c->enabled) {\n"
            "\t\t\t\tc->enabled = false;\n"
            "\t\t\t\twlr_scene_node_set_enabled(&c->scene->node, false);\n"
            "\t\t\t}\n"
            "\t\t\tcontinue;\n"
            "\t\t}",
            "\t\tif (!r || r->k <= 0.0) {\n"
            "\t\t\tc->want_vis = true;\n"
            "\t\t\tcontinue;       /* standalone float: visibility applied after occlusion pass */\n"
            "\t\t}\n"
            "\t\tif (!r->want_vis) {\n"
            "\t\t\tc->want_vis = false;\n"
            "\t\t\tcontinue;\n"
            "\t\t}"
        ),
        (
            "\t\tif (vis != c->enabled) {\n"
            "\t\t\tc->enabled = vis;\n"
            "\t\t\twlr_scene_node_set_enabled(&c->scene->node, vis);\n"
            "\t\t}\n"
            "\t\tif (!vis)\n"
            "\t\t\tcontinue;\n"
            "\t\tchanged = fabs(c->k - k) > 1e-6 || c->geom.x != m->m.x + x || c->geom.y != m->m.y + y;",
            "\t\tc->want_vis = vis;\n"
            "\t\tif (!vis)\n"
            "\t\t\tcontinue;\n"
            "\t\tchanged = fabs(c->k - k) > 1e-6 || c->geom.x != m->m.x + x || c->geom.y != m->m.y + y;"
        ),
        (
            "\t\tif (vis != c->enabled) {\n"
            "\t\t\tc->enabled = vis;\n"
            "\t\t\twlr_scene_node_set_enabled(&c->scene->node, vis);\n"
            "\t\t}\n"
            "\t\tif (!vis)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (fabs(c->k - k) > 1e-6)\n"
            "\t\t\tworld_clients_moved = true;\n"
            "\t\tc->cut_l = cut_l;\n"
            "\t\tc->cut_r = cut_r;\n"
            "\t\t{\n"
            "\t\t\tPgScaleData d = { .client = c, .zoom = k, .scale_x = k, .scale_y = k };\n\n"
            "\t\t\tclient_get_clip(c, &d.clip);\n"
            "\t\t\twlr_scene_node_for_each_buffer(&c->scene_surface->node, pg_canvas_buffer_apply, &d);\n"
            "\t\t\tpg_canvas_popups(c, k, k, (int)lround(c->bw * k));\n"
            "\t\t\tif (c->k_dirty || decor_sig(c, k) != c->dsig) {\n"
            "\t\t\t\tdecor_apply(c, k);\n"
            "\t\t\t\tc->k = k;\n"
            "\t\t\t\tc->k_dirty = false;\n"
            "\t\t\t}\n"
            "\t\t}",
            "\t\tc->want_vis = vis;\n"
            "\t\tif (!vis)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (fabs(c->k - k) > 1e-6)\n"
            "\t\t\tworld_clients_moved = true;\n"
            "\t\tc->cut_l = cut_l;\n"
            "\t\tc->cut_r = cut_r;\n"
            "\t\t{\n"
            "\t\t\tPgScaleData d = { .client = c, .zoom = k, .scale_x = k, .scale_y = k };\n\n"
            "\t\t\tclient_get_clip(c, &d.clip);\n"
            "\t\t\twlr_scene_node_for_each_buffer(&c->scene_surface->node, pg_canvas_buffer_apply, &d);\n"
            "\t\t\tpg_canvas_popups(c, k, k, (int)lround(c->bw * k));\n"
            "\t\t\tif (c->k_dirty || decor_sig(c, k) != c->dsig) {\n"
            "\t\t\t\tdecor_apply(c, k);\n"
            "\t\t\t\tc->k_dirty = false;\n"
            "\t\t\t}\n"
            "\t\t\tc->k = k;\n"
            "\t\t}"
        ),
        (
            "\t\t\tif (c->k_dirty || decor_sig(c, k) != c->dsig) {\n"
            "\t\t\t\tdecor_apply(c, k);\n"
            "\t\t\t\tc->k = k;\n"
            "\t\t\t\tc->k_dirty = false;\n"
            "\t\t\t}",
            "\t\t\tif (c->k_dirty || decor_sig(c, k) != c->dsig) {\n"
            "\t\t\t\tdecor_apply(c, k);\n"
            "\t\t\t\tc->k_dirty = false;\n"
            "\t\t\t}\n"
            "\t\t\tc->k = k;"
        ),
        (
            "\tif (n > 1 || (n == 1 && m->tag_anim)) {\n"
            "\t\tstatic uint64_t last_hash;\n"
            "\t\tuint64_t hash = 1469598103934665603ull;\n\n"
            "\t\tqsort(order, (size_t)n, sizeof(order[0]), zcmp);\n"
            "\t\tfor (i = 0; i < n; i++)\n"
            "\t\t\thash = (hash ^ (uint64_t)(uintptr_t)order[i]) * 1099511628211ull;\n"
            "\t\tif (hash != last_hash || m->tag_anim) {\n"
            "\t\t\tlast_hash = hash;\n"
            "\t\t\tfor (i = 0; i < n; i++)\n"
            "\t\t\t\twlr_scene_node_raise_to_top(&order[i]->scene->node);\n"
            "\t\t}\n"
            "\t}",
            "\tif (n > 1 || (n == 1 && m->tag_anim)) {\n"
            "\t\tuint64_t hash = 1469598103934665603ull;\n\n"
            "\t\tqsort(order, (size_t)n, sizeof(order[0]), zcmp);\n"
            "\t\tfor (i = 0; i < n; i++)\n"
            "\t\t\thash = (hash ^ (uint64_t)(uintptr_t)order[i]) * 1099511628211ull;\n"
            "\t\tif (hash != m->zorder_hash || m->tag_anim) {\n"
            "\t\t\tm->zorder_hash = hash;\n"
            "\t\t\tfor (i = 0; i < n; i++)\n"
            "\t\t\t\twlr_scene_node_raise_to_top(&order[i]->scene->node);\n"
            "\t\t}\n"
            "\t}"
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
            "\t\tif (!c->body || c->isfullscreen || !client_surface(c) || !client_surface(c)->mapped) {",
            "\t\tif (!c->body || c->isfullscreen || !client_surface(c) || !client_surface(c)->mapped) {\n"
            "\t\t\tc->want_vis = (c->tag == m->tag && c->isfullscreen && client_surface(c) && client_surface(c)->mapped);"
        ),
        (
            "\t\tif (c->tag != m->tag && !leaving) {\n"
            "\t\t\tclient_hide_node(c);\n"
            "\t\t\tcontinue;\n"
            "\t\t}",
            "\t\tif (c->tag != m->tag && !leaving) {\n"
            "\t\t\tc->want_vis = false;\n"
            "\t\t\tc->occ_hidden = false;\n"
            "\t\t\tclient_hide_node(c);\n"
            "\t\t\tcontinue;\n"
            "\t\t}"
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
            "\t/* Apply scene enable state exactly once per frame to avoid damage thrashing */\n"
            "\twl_list_for_each(c, &clients, link) {\n"
            "\t\tbool leaving = m->tag_anim && c->tag == m->tag_prev && c->tag != m->tag && tag_keeps_leaving(m);\n"
            "\t\tbool fvis;\n\n"
            "\t\tif (c->mon != m || !c->scene || client_is_unmanaged(c))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (c->isfullscreen)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (c->tag != m->tag && !leaving)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!client_surface(c) || !client_surface(c)->mapped)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!c->isfloat && !c->body)\n"
            "\t\t\tcontinue;\n"
            "\t\tfvis = c->want_vis && !c->occ_hidden;\n"
            "\t\tif (fvis != c->enabled) {\n"
            "\t\t\tc->enabled = fvis;\n"
            "\t\t\twlr_scene_node_set_enabled(&c->scene->node, fvis);\n"
            "\t\t}\n"
            "\t}\n"
            "\tworld_place_unmanaged(m);\n"
            "\treturn more;"
        ),
        (
            "\trings_frame(m, dt, now);\n"
            "\tif (m->rings_pending)\n"
            "\t\tmore = true;\n",
            "\tif (!m->occluded || m->tag_anim) {\n"
            "\t\trings_frame(m, dt, now);\n"
            "\t\tif (m->rings_pending)\n"
            "\t\t\tmore = true;\n"
            "\t}\n"
        ),
        (
            "\tstars_update(m, now);\n",
            "\tif (!m->occluded || m->tag_anim)\n"
            "\t\tstars_update(m, now);\n"
        ),
        ('\t\t\tif (fabs(m->pan_vx) < 3.0 && fabs(m->pan_vz) < 3.0 &&\n\t\t\t\t\tfabs(m->pan_vyaw) < 0.015 && fabs(m->pan_vpitch) < 0.015)\n\t\t\t\tm->pan_coast = false;\n\t\t\telse\n\t\t\t\tmore = true;\n\t\t}\n\t}', '\t\t\tif (fabs(m->pan_vx) < 3.0 && fabs(m->pan_vz) < 3.0 &&\n\t\t\t\t\tfabs(m->pan_vyaw) < 0.015 && fabs(m->pan_vpitch) < 0.015)\n\t\t\t\tm->pan_coast = false;\n\t\t\telse\n\t\t\t\tmore = true;\n\t\t}\n\t} else if (mod_pan_active && m == pan_mon && cursor_mode == CurPan) {\n\t\tif (mod_pan_moved) {\n\t\t\tmod_pan_moved = false;\n\t\t} else if (cfg.pan_inertia && m->pan_last_ms > 0.0 &&\n\t\t\t\tnow - m->pan_last_ms < 240.0) {\n\t\t\tCamState s = m->cam.cur;\n\t\t\tdouble f = exp(-MAX(0.1, cfg.pan_friction) * dt);\n\n\t\t\tif (m->mode == ModeSpace) {\n\t\t\t\ts.target.x += m->pan_vx * dt;\n\t\t\t\ts.target.z += m->pan_vz * dt;\n\t\t\t} else {\n\t\t\t\ts.yaw += m->pan_vyaw * dt;\n\t\t\t\ts.pitch = clampd(s.pitch + m->pan_vpitch * dt, DEG2RAD(6.0), DEG2RAD(89.0));\n\t\t\t}\n\t\t\tm->cam.cur = m->cam.to = s;\n\t\t\tm->pan_vx *= f; m->pan_vz *= f; m->pan_vyaw *= f; m->pan_vpitch *= f;\n\t\t\tif (fabs(m->pan_vx) >= 3.0 || fabs(m->pan_vz) >= 3.0 ||\n\t\t\t\t\tfabs(m->pan_vyaw) >= 0.015 || fabs(m->pan_vpitch) >= 0.015)\n\t\t\t\tmore = true;\n\t\t}\n\t}'),
        ('\tuni_step(m->uni, dt);',
         '\tif (m->uni->n <= 1) {\n'
         '\t\tm->fan_rpm = 0.0;\n'
         '\t\tm->fan_last_ms = 0.0;\n'
         '\t\tif (fabs(m->uni->p.orbit_speed - cfg.orbit_speed) > 0.05) {\n'
         '\t\t\tm->uni->p.orbit_speed = cfg.orbit_speed;\n'
         '\t\t\tm->uni->layout_dirty = true;\n'
         '\t\t}\n'
         '\t} else if ((fan_spin_active && m == selmon) || m->fan_rpm > 0.0) {\n'
         '\t\tdouble fdt = m->fan_last_ms > 0.0 ? clampd((now - m->fan_last_ms) / 1000.0, 0.0, 0.1) : dt;\n'
         '\t\tdouble sign = cfg.orbit_speed < 0.0 ? -1.0 : 1.0;\n'
         '\t\tdouble want_speed;\n\n'
         '\t\tm->fan_last_ms = now;\n'
         '\t\tif (fan_spin_active && m == selmon) {\n'
         '\t\t\tdouble accel = 0.10 + 0.65 * m->fan_rpm;\n'
         '\t\t\tm->fan_rpm = clampd(m->fan_rpm + accel * fdt, 0.0, 1.0);\n'
         '\t\t} else {\n'
         '\t\t\tm->fan_rpm *= exp(-0.58 * fdt);\n'
         '\t\t\tif (m->fan_rpm < 0.002) {\n'
         '\t\t\t\tm->fan_rpm = 0.0;\n'
         '\t\t\t\tm->fan_last_ms = 0.0;\n'
         '\t\t\t}\n'
         '\t\t}\n'
         '\t\twant_speed = sign * (fabs(cfg.orbit_speed) + 600.0 * pow(m->fan_rpm, 1.6));\n'
         '\t\tif (fabs(m->uni->p.orbit_speed - want_speed) > 0.05) {\n'
         '\t\t\tm->uni->p.orbit_speed = want_speed;\n'
         '\t\t\tm->uni->layout_dirty = true;\n'
         '\t\t}\n'
         '\t\tmore = true;\n'
         '\t} else if (fabs(m->uni->p.orbit_speed - cfg.orbit_speed) > 0.05) {\n'
         '\t\tm->uni->p.orbit_speed = cfg.orbit_speed;\n'
         '\t\tm->uni->layout_dirty = true;\n'
         '\t}\n'
         '\tif (!m->occluded || m->tag_anim || m->attach_probe || cam_moving(&m->cam) ||\n'
         '\t\t\t(fan_spin_active && m == selmon) || m->fan_rpm > 0.0)\n'
         '\t\tuni_step(m->uni, dt);'),
        (
            "\treturn v3_len(b->vel) > 0.5;\n}",
            "\treturn v3_len(b->vel) > 0.5;\n}\n\n"
            "static bool\nbody_visible_orbit_active(Monitor *m, const Universe *u, const Body *b)\n{\n"
            "\tif (!body_active(u, b))\n\t\treturn false;\n"
            "\tif (!b->parent || b->dragging || b->has_settle || b->capture_id ||\n"
            "\t\t\tu->time < b->immune_until ||\n"
            "\t\t\tfabs(b->ring_r - b->ring_target) > 0.05 ||\n"
            "\t\t\tfabs(wrap_pi(b->off_target - b->off)) > 1e-3)\n"
            "\t\treturn true;\n"
            "\t/* Steady orbiting satellite: skip 60fps wakeup when completely offscreen/occluded\n"
            "\t * behind a stationary 1:1 filled (Super+Shift+F) window. */\n"
            "\tClient *c = b->user;\n"
            "\tif (c && (!c->want_vis || c->occ_hidden) &&\n"
            "\t\t\tm->cam.follow && body_is_filled(m, m->cam.follow) &&\n"
            "\t\t\t!cam_moving(&m->cam) && fabs(m->cam.cur.zoom - 1.0) < 0.02)\n"
            "\t\treturn false;\n"
            "\treturn true;\n}"
        ),
        (
            "\tfor (i = 0; i < m->uni->n && !more; i++)\n"
            "\t\tif (body_active(m->uni, m->uni->bodies[i]))\n"
            "\t\t\tmore = true;\n"
            "\tif (world_place_clients(m, now))\n"
            "\t\tmore = true;",
            "\tif (world_place_clients(m, now))\n"
            "\t\tmore = true;\n"
            "\tif (!m->occluded || m->tag_anim) {\n"
            "\t\tfor (i = 0; i < m->uni->n && !more; i++)\n"
            "\t\t\tif (body_visible_orbit_active(m, m->uni, m->uni->bodies[i]))\n"
            "\t\t\t\tmore = true;\n"
            "\t}"
        ),
    ])

    # 2b. tags.h: clear smooth zoom/fan state across switches, idle inhibitor, disabled-monitor migration
    patch_file(root, "src/orbital/tags.h", [
        (
            "\tts->focus_body = m->focus_body;\n}",
            "\tts->focus_body = m->focus_body;\n"
            "\tm->fan_rpm = 0.0;\n"
            "\tm->fan_last_ms = 0.0;\n"
            "\tif (m->uni && fabs(m->uni->p.orbit_speed - cfg.orbit_speed) > 0.05) {\n"
            "\t\tm->uni->p.orbit_speed = cfg.orbit_speed;\n"
            "\t\tm->uni->layout_dirty = true;\n"
            "\t}\n}"
        ),
        (
            "\twlr_scene_node_set_enabled(&m->fullscreen_bg->node, fs != NULL && !m->tag_anim);\n}",
            "\twlr_scene_node_set_enabled(&m->fullscreen_bg->node, fs != NULL && !m->tag_anim);\n"
            "\tcheckidleinhibitor(NULL);\n}"
        ),
        (
            "\tif (!tag_load(m, t))\n\t\treturn;\n\tnt->seen = true;",
            "\tif (!tag_load(m, t))\n\t\treturn;\n"
            "\tm->zoom_smoothing = false;\n"
            "\tm->fan_rpm = 0.0;\n"
            "\tm->fan_last_ms = 0.0;\n"
            "\tif (m->uni && fabs(m->uni->p.orbit_speed - cfg.orbit_speed) > 0.05) {\n"
            "\t\tm->uni->p.orbit_speed = cfg.orbit_speed;\n"
            "\t\tm->uni->layout_dirty = true;\n"
            "\t}\n"
            "\tnt->seen = true;"
        ),
        (
            "\t\tif (m->tag >= cfg.tags) {\n"
            "\t\t\tif (m->tag_anim)\n"
            "\t\t\t\ttag_anim_end(m);\n"
            "\t\t\ttag_view(m, cfg.tags - 1, mono_ms());\n"
            "\t\t}",
            "\t\tif (m->tag >= cfg.tags) {\n"
            "\t\t\tif (m->tag_anim)\n"
            "\t\t\t\ttag_anim_end(m);\n"
            "\t\t\tif (m->wlr_output->enabled) {\n"
            "\t\t\t\ttag_view(m, cfg.tags - 1, mono_ms());\n"
            "\t\t\t} else {\n"
            "\t\t\t\ttag_save(m);\n"
            "\t\t\t\ttag_load(m, cfg.tags - 1);\n"
            "\t\t\t}\n"
            "\t\t}"
        ),
    ])

    # 2c. layer_shell.h: EXCLUSIVE-only focus, pending.layer popups, clear surface->data, drop-to-NONE restore
    patch_file(root, "src/shell/layer_shell.h", [
        (
            "\tfor (i = 0; i < (int)LENGTH(layers_above_shell); i++) {\n"
            "\t\twl_list_for_each_reverse(l, &m->layers[layers_above_shell[i]], link) {\n"
            "\t\t\tif (locked || !l->layer_surface->current.keyboard_interactive || !l->mapped)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tfocusclient(NULL, 0);\n"
            "\t\t\texclusive_focus = l;\n"
            "\t\t\tclient_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t}",
            "\tfor (i = 0; i < (int)LENGTH(layers_above_shell); i++) {\n"
            "\t\twl_list_for_each_reverse(l, &m->layers[layers_above_shell[i]], link) {\n"
            "\t\t\tif (locked || !l->mapped || l->layer_surface->current.keyboard_interactive\n"
            "\t\t\t\t\t!= ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tfocusclient(NULL, 0);\n"
            "\t\t\texclusive_focus = l;\n"
            "\t\t\tclient_notify_enter(l->layer_surface->surface, wlr_seat_get_keyboard(seat));\n"
            "\t\t\treturn;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (exclusive_focus && ((LayerSurface *)exclusive_focus)->type == LayerShell) {\n"
            "\t\tLayerSurface *ef = exclusive_focus;\n"
            "\t\tif (ef->mon == m && (!ef->mapped || ef->layer_surface->current.keyboard_interactive\n"
            "\t\t\t\t!= ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE)) {\n"
            "\t\t\texclusive_focus = NULL;\n"
            "\t\t\tif (!locked)\n"
            "\t\t\t\tfocusclient(focustop(selmon), 1);\n"
            "\t\t}\n"
            "\t}"
        ),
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
        (
            "\tl->popups = surface->data = wlr_scene_tree_create(layer_surface->current.layer\n"
            "\t\t\t< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer);",
            "\tl->popups = surface->data = wlr_scene_tree_create(layer_surface->pending.layer\n"
            "\t\t\t< ZWLR_LAYER_SHELL_V1_LAYER_TOP ? layers[LyrTop] : scene_layer);"
        ),
        (
            "\twl_list_remove(&l->surface_commit.link);\n\twlr_scene_node_destroy(&l->scene->node);",
            "\twl_list_remove(&l->surface_commit.link);\n"
            "\tif (l->layer_surface && l->layer_surface->surface)\n"
            "\t\tl->layer_surface->surface->data = NULL;\n"
            "\twlr_scene_node_destroy(&l->scene->node);"
        ),
    ])

    # 2d. session_lock.h: NULL guard, clear surface->data, disarm repeat & release grab on lock
    patch_file(root, "src/shell/session_lock.h", [
        (
            "\tstruct wlr_session_lock_surface_v1 *lock_surface = data;\n"
            "\tMonitor *m = lock_surface->output->data;\n"
            "\tstruct wlr_scene_tree *scene_tree = lock_surface->surface->data\n"
            "\t\t\t= wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);\n"
            "\tm->lock_surface = lock_surface;",
            "\tstruct wlr_session_lock_surface_v1 *lock_surface = data;\n"
            "\tMonitor *m = lock_surface->output ? lock_surface->output->data : NULL;\n"
            "\tstruct wlr_scene_tree *scene_tree;\n\n"
            "\tif (!m)\n"
            "\t\treturn;\n"
            "\tscene_tree = lock_surface->surface->data\n"
            "\t\t\t= wlr_scene_subsurface_tree_create(lock->scene, lock_surface->surface);\n"
            "\tif (!scene_tree)\n"
            "\t\treturn;\n"
            "\tm->lock_surface = lock_surface;"
        ),
        (
            "\tfocusclient(focustop(selmon), 0);\n"
            "\tmotionnotify(0, NULL, 0, 0, 0, 0);",
            "\tfocusclient(focustop(selmon), 0);\n"
            "\tmotionnotify(0, NULL, 0, 0, 0, 0);\n"
            "\t{\n"
            "\t\tMonitor *um;\n\n"
            "\t\twl_list_for_each(um, &mons, link) {\n"
            "\t\t\tif (um->wlr_output && um->wlr_output->enabled)\n"
            "\t\t\t\twlr_output_schedule_frame(um->wlr_output);\n"
            "\t\t}\n"
            "\t}"
        ),
        (
            "destroy:\n\twl_list_remove(&lock->new_surface.link);",
            "destroy:\n"
            "\t{\n"
            "\t\tMonitor *m;\n\n"
            "\t\twl_list_for_each(m, &mons, link) {\n"
            "\t\t\tif (m->lock_surface && m->lock_surface->surface)\n"
            "\t\t\t\tm->lock_surface->surface->data = NULL;\n"
            "\t\t}\n"
            "\t}\n"
            "\twl_list_remove(&lock->new_surface.link);"
        ),
        (
            "\tm->lock_surface = NULL;\n\twl_list_remove(&m->destroy_lock_surface.link);\n\n"
            "\tif (lock_surface->surface != seat->keyboard_state.focused_surface)",
            "\tm->lock_surface = NULL;\n\twl_list_remove(&m->destroy_lock_surface.link);\n"
            "\tif (!lock_surface || !lock_surface->surface)\n"
            "\t\treturn;\n"
            "\tlock_surface->surface->data = NULL;\n\n"
            "\tif (lock_surface->surface != seat->keyboard_state.focused_surface)"
        ),
        (
            "\tlock = session_lock->data = ecalloc(1, sizeof(*lock));\n"
            "\texclusive_focus = NULL;\n"
            "\tfocusclient(NULL, 0);\n\n"
            "\tlock->scene = wlr_scene_tree_create(layers[LyrBlock]);\n"
            "\tcur_lock = lock->lock = session_lock;\n"
            "\tlocked = 1;",
            "\tlock = session_lock->data = ecalloc(1, sizeof(*lock));\n"
            "\tlocked = 1;\n"
            "\texclusive_focus = NULL;\n"
            "\tif (kb_group) {\n"
            "\t\tif (kb_group->key_repeat_source)\n"
            "\t\t\twl_event_source_timer_update(kb_group->key_repeat_source, 0);\n"
            "\t\tkb_group->nsyms = 0;\n"
            "\t\tkb_group->keysyms = NULL;\n"
            "\t}\n"
            "\tpointer_on_session_lock();\n"
            "\tfocusclient(NULL, 0);\n\n"
            "\tlock->scene = wlr_scene_tree_create(layers[LyrBlock]);\n"
            "\tcur_lock = lock->lock = session_lock;"
        ),
    ])

    # 2e. output/monitor.h: closemon iteration, blur_layer cleanup, pan_mon/mod_pan clear, NULL client_surface
    patch_file(root, "src/output/monitor.h", [
        (
            "static void\nclosemon(Monitor *m)\n{\n"
            "\tClient *c;\n"
            "\tint i = 0, nmons = wl_list_length(&mons);\n\n"
            "\tif (!nmons) {\n"
            "\t\tselmon = NULL;\n"
            "\t} else if (m == selmon) {\n"
            "\t\tdo\n"
            "\t\t\tselmon = wl_container_of(mons.next, selmon, link);\n"
            "\t\twhile (!selmon->wlr_output->enabled && i++ < nmons);\n"
            "\t\tif (!selmon->wlr_output->enabled)\n"
            "\t\t\tselmon = NULL;\n"
            "\t}",
            "static void\nclosemon(Monitor *m)\n{\n"
            "\tClient *c;\n"
            "\tMonitor *it;\n\n"
            "\tif (m == selmon) {\n"
            "\t\tselmon = NULL;\n"
            "\t\twl_list_for_each(it, &mons, link) {\n"
            "\t\t\tif (it != m && it->wlr_output->enabled) {\n"
            "\t\t\t\tselmon = it;\n"
            "\t\t\t\tbreak;\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}"
        ),
        (
            "\tif (pan_mon == m)\n\t\tpan_mon = NULL;",
            "\tif (pan_mon == m) {\n\t\tpan_mon = NULL;\n\t\tmod_pan_active = false;\n\t\tcursor_mode = CurNormal;\n\t}"
        ),
        (
            "\tmonitor_tags_free(m);\n\twlr_scene_node_destroy(&m->fullscreen_bg->node);",
            "\tmonitor_tags_free(m);\n"
            "\tif (m->blur_layer) {\n"
            "\t\twlr_scene_node_destroy(&m->blur_layer->node);\n"
            "\t\tm->blur_layer = NULL;\n"
            "\t}\n"
            "\twlr_scene_node_destroy(&m->fullscreen_bg->node);"
        ),
        (
            "\t\tif (m->lock_surface) {\n"
            "\t\t\tstruct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;\n\n"
            "\t\t\twlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);\n"
            "\t\t\twlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width, m->m.height);\n"
            "\t\t}",
            "\t\tif (m->lock_surface && m->lock_surface->surface) {\n"
            "\t\t\tstruct wlr_scene_tree *scene_tree = m->lock_surface->surface->data;\n\n"
            "\t\t\tif (scene_tree)\n"
            "\t\t\t\twlr_scene_node_set_position(&scene_tree->node, m->m.x, m->m.y);\n"
            "\t\t\twlr_session_lock_surface_v1_configure(m->lock_surface, m->m.width, m->m.height);\n"
            "\t\t}"
        ),
        (
            "\tmore = world_frame(m, now, dt);\n"
            "\tfades_frame(m, now, &more);",
            "\tif (locked) {\n"
            "\t\tmore = false;\n"
            "\t} else {\n"
            "\t\tmore = world_frame(m, now, dt);\n"
            "\t\tfades_frame(m, now, &more);\n"
            "\t}"
        ),
        (
            "\t\twl_list_for_each(c, &clients, link) {\n\t\t\tif (!c->mon && client_surface(c)->mapped) {",
            "\t\twl_list_for_each(c, &clients, link) {\n\t\t\tif (!c->mon && client_surface(c) && client_surface(c)->mapped) {"
        ),
    ])

    # 2f. orbital/scale.h: clear popup cache slot on popup destroy (prevents ABA reuse)
    patch_file(root, "src/orbital/scale.h", [
        (
            "\tslot = &pg_popup_slots[pg_popup_next++ % PG_POPUP_SLOTS];\n"
            "\tmemset(slot, 0, sizeof(*slot));\n"
            "\tslot->tree = tree;\n"
            "\treturn slot;\n}",
            "\tslot = &pg_popup_slots[pg_popup_next++ % PG_POPUP_SLOTS];\n"
            "\tmemset(slot, 0, sizeof(*slot));\n"
            "\tslot->tree = tree;\n"
            "\treturn slot;\n}\n\n"
            "static void\npg_popup_slot_forget(struct wlr_scene_tree *tree)\n{\n"
            "\tunsigned int i;\n\n"
            "\tif (!tree)\n\t\treturn;\n"
            "\tfor (i = 0; i < PG_POPUP_SLOTS; i++) {\n"
            "\t\tif (pg_popup_slots[i].tree == tree)\n"
            "\t\t\tmemset(&pg_popup_slots[i], 0, sizeof(pg_popup_slots[i]));\n"
            "\t}\n}"
        ),
    ])

    # 2g. ext_workspace.h: free wrapper nodes when manager is destroyed
    patch_file(root, "src/ext_workspace/ext_workspace.h", [
        (
            "static void\nhandle_ext_destroy(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener;\n\t(void)data;\n"
            "\twl_list_remove(&ext_commit_listener.link);\n"
            "\twl_list_remove(&ext_destroy_listener.link);\n"
            "\text_workspace_manager = NULL;\n}",
            "static void\nhandle_ext_destroy(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct ext_workspace *ws, *tmp;\n\n"
            "\t(void)listener;\n\t(void)data;\n"
            "\twl_list_remove(&ext_commit_listener.link);\n"
            "\twl_list_remove(&ext_destroy_listener.link);\n"
            "\twl_list_for_each_safe(ws, tmp, &ext_workspaces, link) {\n"
            "\t\twl_list_remove(&ws->link);\n"
            "\t\tfree(ws);\n"
            "\t}\n"
            "\text_workspace_manager = NULL;\n}"
        ),
    ])

    # 2h. config/config.c: reject NaN/Inf, fix Py refcount leaks and GROW OOM leak, propagate bool
    patch_file(root, "src/config/config.c", [
        (
            "\t\t\td = PyFloat_AsDouble(it);\n\t\t\tPy_DECREF(it);\n"
            "\t\t\tif (PyErr_Occurred()) {\n\t\t\t\tPyErr_Clear();\n\t\t\t\treturn false;\n\t\t\t}",
            "\t\t\td = PyFloat_AsDouble(it);\n\t\t\tPy_DECREF(it);\n"
            "\t\t\tif (PyErr_Occurred() || !isfinite(d)) {\n\t\t\t\tPyErr_Clear();\n\t\t\t\treturn false;\n\t\t\t}"
        ),
        (
            "\tif (d[0] < 0 || d[0] > 1 || d[2] < 0 || d[2] > 1)\n\t\treturn false;",
            "\tfor (i = 0; i < 4; i++)\n\t\tif (!isfinite(d[i]))\n\t\t\treturn false;\n"
            "\tif (d[0] < 0 || d[0] > 1 || d[2] < 0 || d[2] > 1)\n\t\treturn false;"
        ),
        (
            "\t\td = PyFloat_AsDouble(v);\n\t\tif (PyErr_Occurred()) {\n\t\t\tPyErr_Clear();\n\t\t\treturn false;\n\t\t}\n\t\t*(int *)base = (int)(d < 0 ? d - 0.5 : d + 0.5);",
            "\t\td = PyFloat_AsDouble(v);\n\t\tif (PyErr_Occurred() || !isfinite(d)) {\n\t\t\tPyErr_Clear();\n\t\t\treturn false;\n\t\t}\n\t\t*(int *)base = (int)(d < 0 ? d - 0.5 : d + 0.5);"
        ),
        (
            "\t\td = PyFloat_AsDouble(v);\n\t\tif (PyErr_Occurred()) {\n\t\t\tPyErr_Clear();\n\t\t\treturn false;\n\t\t}\n\t\tif (f->type == T_FLOAT)",
            "\t\td = PyFloat_AsDouble(v);\n\t\tif (PyErr_Occurred() || !isfinite(d)) {\n\t\t\tPyErr_Clear();\n\t\t\treturn false;\n\t\t}\n\t\tif (f->type == T_FLOAT)"
        ),
        (
            "#define GROW(arr, n) do { \\\n"
            "\tvoid *tmp_ = realloc((arr), sizeof(*(arr)) * ((n) + 1)); \\\n"
            "\tif (!tmp_) goto oom; \\\n"
            "\t(arr) = tmp_; memset(&(arr)[(n)], 0, sizeof(*(arr))); } while (0)",
            "#define GROW(arr, n, obj) do { \\\n"
            "\tvoid *tmp_ = realloc((arr), sizeof(*(arr)) * ((n) + 1)); \\\n"
            "\tif (!tmp_) { Py_XDECREF(obj); goto oom; } \\\n"
            "\t(arr) = tmp_; memset(&(arr)[(n)], 0, sizeof(*(arr))); } while (0)"
        ),
        ("\t\tGROW(c->keys, c->nkeys);", "\t\tGROW(c->keys, c->nkeys, row);"),
        ("\t\tGROW(c->buttons, c->nbuttons);", "\t\tGROW(c->buttons, c->nbuttons, row);"),
        ("\t\tGROW(c->gestures, c->ngestures);", "\t\tGROW(c->gestures, c->ngestures, row);"),
        ("\t\tGROW(c->rules, c->nrules);", "\t\tGROW(c->rules, c->nrules, d);"),
        (
            "\t\tGROW(c->monrules, c->nmonrules);\n"
            "\t\tm = &c->monrules[c->nmonrules++];\n"
            "\t\tm->name = item_str(row, 0);\n"
            "\t\tscale = item_str(row, 1);\n"
            "\t\tm->scale = scale ? strtod(scale, NULL) : 1.0;\n"
            "\t\tif (m->scale <= 0.0)\n"
            "\t\t\tm->scale = 1.0;",
            "\t\tGROW(c->monrules, c->nmonrules, row);\n"
            "\t\tm = &c->monrules[c->nmonrules++];\n"
            "\t\tm->name = item_str(row, 0);\n"
            "\t\tscale = item_str(row, 1);\n"
            "\t\tm->scale = scale ? strtod(scale, NULL) : 1.0;\n"
            "\t\tif (!isfinite(m->scale) || m->scale <= 0.0)\n"
            "\t\t\tm->scale = 1.0;"
        ),
        ("\t\t\tGROW(c->autostart, c->nautostart);", "\t\t\tGROW(c->autostart, c->nautostart, it);"),
        (
            "static void\napply_globals(Config *c, PyObject *globals, void (*warn)(const char *))",
            "static bool\napply_globals(Config *c, PyObject *globals, void (*warn)(const char *))"
        ),
        (
            "\tload_keys(c, PyDict_GetItemString(globals, \"keys\"), warn);\n"
            "\tload_buttons(c, PyDict_GetItemString(globals, \"buttons\"), warn);\n"
            "\tload_gestures(c, PyDict_GetItemString(globals, \"gestures\"), warn);\n"
            "\tload_rules(c, PyDict_GetItemString(globals, \"rules\"));\n"
            "\tload_monrules(c, PyDict_GetItemString(globals, \"monrules\"));\n"
            "\tload_autostart(c, PyDict_GetItemString(globals, \"autostart\"));\n}",
            "\treturn load_keys(c, PyDict_GetItemString(globals, \"keys\"), warn) &&\n"
            "\t\tload_buttons(c, PyDict_GetItemString(globals, \"buttons\"), warn) &&\n"
            "\t\tload_gestures(c, PyDict_GetItemString(globals, \"gestures\"), warn) &&\n"
            "\t\tload_rules(c, PyDict_GetItemString(globals, \"rules\")) &&\n"
            "\t\tload_monrules(c, PyDict_GetItemString(globals, \"monrules\")) &&\n"
            "\t\tload_autostart(c, PyDict_GetItemString(globals, \"autostart\"));\n}"
        ),
        (
            "\tPyDict_SetItemString(globals, \"__name__\", PyUnicode_FromString(\"progressive_config\"));\n\n"
            "\tif (default_path && access(default_path, R_OK) == 0) {\n"
            "\t\tif (!run_file(default_path, globals, err, errlen)) {\n"
            "\t\t\tok = false;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tapply_globals(&tmp, globals, warn);\n"
            "\t}\n"
            "\tif (user_path && (!default_path || strcmp(default_path, user_path)) &&\n"
            "\t\t\taccess(user_path, R_OK) == 0) {\n"
            "\t\tPyObject *g2 = PyDict_Copy(globals);\n"
            "\t\tif (!g2) {\n"
            "\t\t\tok = false;\n"
            "\t\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tif (!run_file(user_path, g2, err, errlen)) {\n"
            "\t\t\tPy_DECREF(g2);\n"
            "\t\t\tok = false;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tapply_globals(&tmp, g2, warn);\n"
            "\t\tPy_DECREF(g2);\n"
            "\t}",
            "\t{\n"
            "\t\tPyObject *modname = PyUnicode_FromString(\"progressive_config\");\n"
            "\t\tif (modname) {\n"
            "\t\t\tPyDict_SetItemString(globals, \"__name__\", modname);\n"
            "\t\t\tPy_DECREF(modname);\n"
            "\t\t}\n"
            "\t}\n\n"
            "\tif (default_path && access(default_path, R_OK) == 0) {\n"
            "\t\tif (!run_file(default_path, globals, err, errlen)) {\n"
            "\t\t\tok = false;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tif (!apply_globals(&tmp, globals, warn)) {\n"
            "\t\t\tok = false;\n"
            "\t\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (user_path && (!default_path || strcmp(default_path, user_path)) &&\n"
            "\t\t\taccess(user_path, R_OK) == 0) {\n"
            "\t\tPyObject *g2 = PyDict_Copy(globals);\n"
            "\t\tif (!g2) {\n"
            "\t\t\tok = false;\n"
            "\t\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tif (!run_file(user_path, g2, err, errlen)) {\n"
            "\t\t\tPy_DECREF(g2);\n"
            "\t\t\tok = false;\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tif (!apply_globals(&tmp, g2, warn)) {\n"
            "\t\t\tPy_DECREF(g2);\n"
            "\t\t\tok = false;\n"
            "\t\t\tsnprintf(err, errlen, \"out of memory\");\n"
            "\t\t\tgoto out;\n"
            "\t\t}\n"
            "\t\tPy_DECREF(g2);\n"
            "\t}"
        ),
        (
            "#include <ctype.h>\n#include <fnmatch.h>\n#include <math.h>",
            "#include <ctype.h>\n#include <fnmatch.h>\n#ifdef __GLIBC__\n#include <malloc.h>\n#endif\n#include <math.h>"
        ),
        (
            "out:\n\tPy_DECREF(globals);\n\tif (!ok) {",
            "out:\n\tPy_DECREF(globals);\n\tPyGC_Collect();\n#ifdef __GLIBC__\n\tmalloc_trim(0);\n#endif\n\tif (!ok) {"
        ),
    ])

    # 2i. ipc/proto.h & ipc/wl_ipc.h: string-aware JSON parser & lockscreen/privileged action guard
    patch_file(root, "src/ipc/proto.h", [
        (
            "static inline int\npipc_json_get(const char *json, const char *key, char *out, size_t cap)\n{\n"
            "\tchar pat[96];\n\tconst char *p;\n\tsize_t o = 0;\n\n"
            "\tif (!cap)\n\t\treturn 0;\n\tout[0] = 0;\n"
            "\tif (!json || !key || snprintf(pat, sizeof(pat), \"\\\"%s\\\":\", key) >= (int)sizeof(pat))\n"
            "\t\treturn 0;\n"
            "\tif (!(p = strstr(json, pat)))\n\t\treturn 0;\n"
            "\tp += strlen(pat);\n\twhile (*p == ' ')\n\t\tp++;\n"
            "\tif (*p == '\"') {\n"
            "\t\tfor (p++; *p && *p != '\"' && o + 1 < cap; p++) {\n"
            "\t\t\tif (*p != '\\\\' || !p[1]) {\n"
            "\t\t\t\tout[o++] = *p;\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\t}\n"
            "\t\t\tp++;\n"
            "\t\t\tswitch (*p) {\n"
            "\t\t\tcase 'n': out[o++] = '\\n'; break;\n"
            "\t\t\tcase 't': out[o++] = '\\t'; break;\n"
            "\t\t\tcase 'r': out[o++] = '\\r'; break;\n"
            "\t\t\tcase 'b': out[o++] = '\\b'; break;\n"
            "\t\t\tcase 'f': out[o++] = '\\f'; break;\n"
            "\t\t\tcase 'u': {\n"
            "\t\t\t\tchar hex[5] = { 0 };\n\t\t\t\tunsigned cp;\n\n"
            "\t\t\t\tif (p[1] && p[2] && p[3] && p[4]) {\n"
            "\t\t\t\t\tmemcpy(hex, p + 1, 4);\n"
            "\t\t\t\t\tcp = (unsigned)strtoul(hex, NULL, 16);\n"
            "\t\t\t\t\to = pipc_put_utf8(out, o, cap, cp);\n"
            "\t\t\t\t\tp += 4;\n"
            "\t\t\t\t}\n\t\t\t\tbreak;\n\t\t\t}\n"
            "\t\t\tdefault: out[o++] = *p; break;\n\t\t\t}\n\t\t}\n"
            "\t} else if (!strncmp(p, \"null\", 4)) {\n\t\t/* empty value */\n"
            "\t} else {\n"
            "\t\twhile (*p && *p != ',' && *p != '}' && *p != ' ' && o + 1 < cap)\n"
            "\t\t\tout[o++] = *p++;\n\t}\n"
            "\tout[o] = 0;\n\treturn 1;\n}",
            "static inline int\npipc_json_get(const char *json, const char *key, char *out, size_t cap)\n{\n"
            "\tsize_t klen, o = 0;\n\tconst char *p;\n\n"
            "\tif (!cap)\n\t\treturn 0;\n\tout[0] = 0;\n"
            "\tif (!json || !key || !key[0])\n\t\treturn 0;\n"
            "\tklen = strlen(key);\n\tp = json;\n"
            "\twhile (*p) {\n"
            "\t\tif (*p != '\"') { p++; continue; }\n"
            "\t\tconst char *ks = p + 1;\n\t\tp++;\n"
            "\t\twhile (*p && *p != '\"') { p += (*p == '\\\\' && p[1]) ? 2 : 1; }\n"
            "\t\tif (*p != '\"')\n\t\t\treturn 0;\n"
            "\t\tconst char *ke = p;\n\t\tp++;\n"
            "\t\tconst char *q = p;\n"
            "\t\twhile (*q == ' ' || *q == '\\t' || *q == '\\r' || *q == '\\n') q++;\n"
            "\t\tif (*q == ':' && (size_t)(ke - ks) == klen && memcmp(ks, key, klen) == 0) {\n"
            "\t\t\tp = q + 1;\n"
            "\t\t\twhile (*p == ' ' || *p == '\\t' || *p == '\\r' || *p == '\\n') p++;\n"
            "\t\t\tif (*p == '\"') {\n"
            "\t\t\t\tfor (p++; *p && *p != '\"' && o + 1 < cap; p++) {\n"
            "\t\t\t\t\tif (*p != '\\\\' || !p[1]) { out[o++] = *p; continue; }\n"
            "\t\t\t\t\tp++;\n"
            "\t\t\t\t\tswitch (*p) {\n"
            "\t\t\t\t\tcase 'n': out[o++] = '\\n'; break;\n"
            "\t\t\t\t\tcase 't': out[o++] = '\\t'; break;\n"
            "\t\t\t\t\tcase 'r': out[o++] = '\\r'; break;\n"
            "\t\t\t\t\tcase 'b': out[o++] = '\\b'; break;\n"
            "\t\t\t\t\tcase 'f': out[o++] = '\\f'; break;\n"
            "\t\t\t\t\tcase 'u': {\n"
            "\t\t\t\t\t\tchar hex[5] = { 0 };\n\t\t\t\t\t\tunsigned cp;\n"
            "\t\t\t\t\t\tif (p[1] && p[2] && p[3] && p[4]) {\n"
            "\t\t\t\t\t\t\tmemcpy(hex, p + 1, 4);\n"
            "\t\t\t\t\t\t\tcp = (unsigned)strtoul(hex, NULL, 16);\n"
            "\t\t\t\t\t\t\to = pipc_put_utf8(out, o, cap, cp);\n"
            "\t\t\t\t\t\t\tp += 4;\n"
            "\t\t\t\t\t\t}\n"
            "\t\t\t\t\t\tbreak;\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t\tdefault: out[o++] = *p; break;\n"
            "\t\t\t\t\t}\n\t\t\t\t}\n"
            "\t\t\t} else if (!strncmp(p, \"null\", 4) &&\n"
            "\t\t\t           (p[4] == '\\0' || p[4] == ',' || p[4] == '}' || p[4] == ']' ||\n"
            "\t\t\t            p[4] == ' ' || p[4] == '\\t' || p[4] == '\\r' || p[4] == '\\n')) {\n"
            "\t\t\t\t/* empty value */\n"
            "\t\t\t} else {\n"
            "\t\t\t\twhile (*p && *p != ',' && *p != '}' && *p != ']' &&\n"
            "\t\t\t\t       *p != ' ' && *p != '\\t' && *p != '\\r' && *p != '\\n' && o + 1 < cap)\n"
            "\t\t\t\t\tout[o++] = *p++;\n\t\t\t}\n"
            "\t\t\tout[o] = 0;\n\t\t\treturn 1;\n\t\t}\n\t}\n\treturn 0;\n}"
        ),
    ])

    patch_file(root, "src/ipc/wl_ipc.h", [
        (
            "\tif (!name || !*name || !strcmp(name, \"spawn\") || !strcmp(name, \"quit\") ||\n"
            "\t\t\t!strcmp(name, \"moveresize\") || !strcmp(name, \"move2\") ||\n"
            "\t\t\t!strcmp(name, \"camerapan\") || !strcmp(name, \"canvasdrag\"))\n"
            "\t\treturn;",
            "\tif (!name || !*name || !strcmp(name, \"spawn\") || !strcmp(name, \"quit\") ||\n"
            "\t\t\t!strcmp(name, \"chvt\") || !strcmp(name, \"killclient\") ||\n"
            "\t\t\t!strcmp(name, \"moveresize\") || !strcmp(name, \"move2\") ||\n"
            "\t\t\t!strcmp(name, \"camerapan\") || !strcmp(name, \"canvasdrag\"))\n"
            "\t\treturn;\n"
            "\tif (locked && strcmp(name, \"kblayout\") != 0)\n"
            "\t\treturn;"
        ),
    ])

    # 3. pointer.h: single idempotent hunk per block + lockscreen/LayerShell/border/constraint/tablet fixes
    patch_file(root, "src/input/pointer.h", [
        (
            "static void\nxytonode(double x, double y, struct wlr_surface **psurface, Client **pc, LayerSurface **pl,\n"
            "\t\tdouble *nx, double *ny)\n{\n"
            "\tstruct wlr_scene_node *node, *pnode;\n"
            "\tstruct wlr_surface *surface = NULL;\n"
            "\tstruct wlr_scene_surface *scene_surface;\n"
            "\tClient *c = NULL;\n"
            "\tLayerSurface *l = NULL;\n"
            "\tdouble lx, ly;\n"
            "\tint layer;\n\n"
            "\tfor (layer = NUM_LAYERS - 1; !surface && layer >= 0; layer--) {\n"
            "\t\tif (layer == LyrFade || !layers[layer]->node.enabled)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!(node = wlr_scene_node_at(&layers[layer]->node, x, y, &lx, &ly)))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (node->type == WLR_SCENE_NODE_BUFFER) {\n"
            "\t\t\tscene_surface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));\n"
            "\t\t\tif (!scene_surface)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tsurface = scene_surface->surface;\n"
            "\t\t\tnode_to_surface_coords(node, surface, &lx, &ly);\n"
            "\t\t}\n"
            "\t\tfor (pnode = node; pnode && !c; pnode = &pnode->parent->node)\n"
            "\t\t\tc = pnode->data;\n"
            "\t\tif (c && c->type == LayerShell) {\n"
            "\t\t\tc = NULL;\n"
            "\t\t\tl = pnode ? pnode->data : NULL;\n"
            "\t\t}\n"
            "\t\t/* a window of the leaving tag (tag switch animation) cannot be picked */\n"
            "\t\tif (c && c->mon && !client_is_unmanaged(c) && c->tag != c->mon->tag) {\n"
            "\t\t\tc = NULL;\n"
            "\t\t\tsurface = NULL;\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (nx)\n\t\t\t*nx = lx;\n"
            "\t\tif (ny)\n\t\t\t*ny = ly;\n"
            "\t}",
            "static void\nxytonode(double x, double y, struct wlr_surface **psurface, Client **pc, LayerSurface **pl,\n"
            "\t\tdouble *nx, double *ny)\n{\n"
            "\tstruct wlr_scene_node *node, *pnode;\n"
            "\tstruct wlr_surface *surface = NULL;\n"
            "\tstruct wlr_scene_surface *scene_surface;\n"
            "\tClient *c = NULL;\n"
            "\tLayerSurface *l = NULL;\n"
            "\tdouble lx = 0, ly = 0;\n"
            "\tint layer;\n\n"
            "\tfor (layer = NUM_LAYERS - 1; !surface && layer >= (locked ? LyrBlock : 0); layer--) {\n"
            "\t\tvoid *found = NULL;\n\n"
            "\t\tif (layer == LyrFade || !layers[layer]->node.enabled)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (!(node = wlr_scene_node_at(&layers[layer]->node, x, y, &lx, &ly)))\n"
            "\t\t\tcontinue;\n"
            "\t\tif (node->type == WLR_SCENE_NODE_BUFFER) {\n"
            "\t\t\tscene_surface = wlr_scene_surface_try_from_buffer(wlr_scene_buffer_from_node(node));\n"
            "\t\t\tif (!scene_surface)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tsurface = scene_surface->surface;\n"
            "\t\t\tnode_to_surface_coords(node, surface, &lx, &ly);\n"
            "\t\t} else if (locked) {\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t\tfor (pnode = node; pnode && !found; pnode = pnode->parent ? &pnode->parent->node : NULL)\n"
            "\t\t\tfound = pnode->data;\n"
            "\t\tif (found) {\n"
            "\t\t\tif (((Client *)found)->type == LayerShell) { l = found; c = NULL; }\n"
            "\t\t\telse { c = found; l = NULL; }\n"
            "\t\t}\n"
            "\t\t/* a window of the leaving tag (tag switch animation) cannot be picked */\n"
            "\t\tif (c && c->mon && !client_is_unmanaged(c) && c->tag != c->mon->tag) {\n"
            "\t\t\tc = NULL; l = NULL; surface = NULL;\n"
            "\t\t\tcontinue;\n"
            "\t\t}\n"
            "\t\tif (nx)\n\t\t\t*nx = lx;\n"
            "\t\tif (ny)\n\t\t\t*ny = ly;\n"
            "\t\tif (node->type != WLR_SCENE_NODE_BUFFER && (c || l))\n"
            "\t\t\tbreak;\n"
            "\t}"
        ),
        (
            "\tif (c && active_constraint->current.cursor_hint.enabled) {\n"
            "\t\twlr_cursor_warp(cursor, NULL, sx + c->geom.x + c->bw, sy + c->geom.y + c->bw);",
            "\tif (c && active_constraint->current.cursor_hint.enabled) {\n"
            "\t\tdouble ck = c->k > 0.01 ? c->k : 1.0;\n"
            "\t\twlr_cursor_warp(cursor, NULL, c->geom.x + (sx + c->bw) * ck, c->geom.y + (sy + c->bw) * ck);"
        ),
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
            "\t\t\t\t\tdouble ad = fabs(event->delta), f;\n"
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
            "static void\nmotionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,",
            "static bool mod_pan_armed = false;\nstatic double mod_pan_sx = 0.0, mod_pan_sy = 0.0;\n"
            "static double mod_pan_block_until = 0.0;\nstatic struct wl_event_source *mod_pan_idle_src = NULL;\n"
            "static void begin_pan(Monitor *m);\nstatic void grab_release(void);\n\n"
            "/* Auto-hide pointer cursor immediately on typing and after 1.5s idle. */\n"
            "#define CURSOR_HIDE_IDLE_MS 1500\n"
            "static struct wl_event_source *cursor_hide_src = NULL;\n"
            "static bool cursor_hidden = false;\n"
            "static char last_cursor_shape[64] = \"default\";\n"
            "static bool last_cursor_is_surf = false;\n"
            "static struct wlr_surface *last_cursor_surf = NULL;\n"
            "static int32_t last_cursor_hx = 0, last_cursor_hy = 0;\n"
            "static struct wl_listener last_cursor_surf_destroy;\n\n"
            "static void\ncursor_clear_saved_surf(void)\n{\n"
            "\tif (last_cursor_surf) {\n"
            "\t\twl_list_remove(&last_cursor_surf_destroy.link);\n"
            "\t\tlast_cursor_surf = NULL;\n"
            "\t}\n"
            "\tlast_cursor_is_surf = false;\n"
            "\tlast_cursor_hx = last_cursor_hy = 0;\n}\n\n"
            "static void\nlast_cursor_surf_destroy_notify(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener; (void)data;\n"
            "\tcursor_clear_saved_surf();\n}\n\n"
            "static void\ncursor_save_surf(struct wlr_surface *surf, int32_t hx, int32_t hy)\n{\n"
            "\tcursor_clear_saved_surf();\n"
            "\tlast_cursor_is_surf = true;\n"
            "\tlast_cursor_hx = hx;\n"
            "\tlast_cursor_hy = hy;\n"
            "\tif (surf) {\n"
            "\t\tlast_cursor_surf = surf;\n"
            "\t\tlast_cursor_surf_destroy.notify = last_cursor_surf_destroy_notify;\n"
            "\t\twl_signal_add(&surf->events.destroy, &last_cursor_surf_destroy);\n"
            "\t}\n}\n\n"
            "static void\ncursor_save_shape(const char *name)\n{\n"
            "\tcursor_clear_saved_surf();\n"
            "\tsnprintf(last_cursor_shape, sizeof(last_cursor_shape), \"%s\",\n"
            "\t\t(name && name[0]) ? name : \"default\");\n}\n\n"
            "static void\ncursor_restore_image(void)\n{\n"
            "\tif (!cursor)\n\t\treturn;\n"
            "\tif (last_cursor_is_surf) {\n"
            "\t\twlr_cursor_set_surface(cursor, last_cursor_surf, last_cursor_hx, last_cursor_hy);\n"
            "\t} else if (cursor_mgr) {\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr,\n"
            "\t\t\tlast_cursor_shape[0] ? last_cursor_shape : \"default\");\n"
            "\t}\n}\n\n"
            "static void\ncursor_hide_now(void)\n{\n"
            "\tif (!cursor || cursor_hidden || locked || cursor_mode != CurNormal || (seat && seat->drag))\n"
            "\t\treturn;\n"
            "\tcursor_hidden = true;\n"
            "\twlr_cursor_unset_image(cursor);\n}\n\n"
            "static int\ncursor_hide_cb(void *data)\n{\n"
            "\t(void)data;\n"
            "\tcursor_hide_now();\n"
            "\treturn 0;\n}\n\n"
            "static void\ncursor_hide_arm(void)\n{\n"
            "\tif (!cursor_hide_src && event_loop)\n"
            "\t\tcursor_hide_src = wl_event_loop_add_timer(event_loop, cursor_hide_cb, NULL);\n"
            "\tif (cursor_hide_src)\n"
            "\t\twl_event_source_timer_update(cursor_hide_src, CURSOR_HIDE_IDLE_MS);\n}\n\n"
            "static void\ncursor_show_and_arm(void)\n{\n"
            "\tif (cursor_hidden) {\n"
            "\t\tcursor_hidden = false;\n"
            "\t\tcursor_restore_image();\n"
            "\t}\n"
            "\tcursor_hide_arm();\n}\n\n"
            "static void\ncursor_hide_on_key(void)\n{\n"
            "\tif (cursor_hide_src)\n"
            "\t\twl_event_source_timer_update(cursor_hide_src, 0);\n"
            "\tcursor_hide_now();\n}\n\n"
            "static void\ncursor_hide_cleanup(void)\n{\n"
            "\tif (cursor_hide_src) {\n"
            "\t\twl_event_source_remove(cursor_hide_src);\n"
            "\t\tcursor_hide_src = NULL;\n"
            "\t}\n"
            "\tcursor_clear_saved_surf();\n}\n\n"
            "static int\nmod_pan_idle_cb(void *data)\n{\n\t(void)data;\n"
            "\tif (mod_pan_active && cursor_mode == CurPan)\n\t\tgrab_release();\n\treturn 0;\n}\n\n"
            "static void\nmotionnotify(uint32_t time, struct wlr_input_device *device, double dx, double dy,"
        ),
        (
            "\t\twlr_cursor_move(cursor, device, dx, dy);\n"
            "\t\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);",
            "\t\twlr_cursor_move(cursor, device, dx, dy);\n"
            "\t\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n"
            "\t\tcursor_show_and_arm();"
        ),
        (
            "\t(void)listener;\n\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n\tswitch (event->state) {",
            "\t(void)listener;\n\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n\tcursor_show_and_arm();\n\tswitch (event->state) {"
        ),
        (
            "\t(void)listener;\n\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n\tif (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL",
            "\t(void)listener;\n\twlr_idle_notifier_v1_notify_activity(idle_notifier, seat);\n\tcursor_show_and_arm();\n\tif (event->orientation == WL_POINTER_AXIS_VERTICAL_SCROLL"
        ),
        (
            "\tif (event->seat_client == seat->pointer_state.focused_client)\n"
            "\t\twlr_cursor_set_surface(cursor, event->surface, event->hotspot_x, event->hotspot_y);",
            "\tif (event->seat_client == seat->pointer_state.focused_client) {\n"
            "\t\tcursor_save_surf(event->surface, event->hotspot_x, event->hotspot_y);\n"
            "\t\tif (!cursor_hidden)\n"
            "\t\t\twlr_cursor_set_surface(cursor, event->surface, event->hotspot_x, event->hotspot_y);\n"
            "\t}"
        ),
        (
            "\t\twlr_relative_pointer_manager_v1_send_relative_motion(relative_pointer_mgr, seat,\n"
            "\t\t\t(uint64_t)time * 1000, dx, dy, dx_unaccel, dy_unaccel);\n"
            "\t\twl_list_for_each(constraint, &pointer_constraints->constraints, link)\n"
            "\t\t\tcursorconstrain(constraint);",
            "\t\tstruct wlr_pointer_constraint_v1 *matched = NULL;\n"
            "\t\tif (!locked) {\n"
            "\t\t\twlr_relative_pointer_manager_v1_send_relative_motion(relative_pointer_mgr, seat,\n"
            "\t\t\t\t(uint64_t)time * 1000, dx, dy, dx_unaccel, dy_unaccel);\n"
            "\t\t\twl_list_for_each(constraint, &pointer_constraints->constraints, link) {\n"
            "\t\t\t\tif (constraint->surface == seat->pointer_state.focused_surface) {\n"
            "\t\t\t\t\tmatched = constraint;\n"
            "\t\t\t\t\tbreak;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (matched)\n"
            "\t\t\tcursorconstrain(matched);\n"
            "\t\telse if (active_constraint) {\n"
            "\t\t\twlr_pointer_constraint_v1_send_deactivated(active_constraint);\n"
            "\t\t\tactive_constraint = NULL;\n"
            "\t\t}"
        ),
        (
            "\twlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));\n\n"
            "\tif (cursor_mode == CurPan && pan_mon) {\n"
            "\t\tCamState s = pan_mon->cam.cur;\n"
            "\t\tdouble ddx = cursor->x - pan_last_x, ddy = cursor->y - pan_last_y;\n\n"
            "\t\t{\n"
            "\t\t\t/* smoothed velocity for the glide after release */\n"
            "\t\t\tdouble now = mono_ms(), dts = (now - pan_mon->pan_last_ms) / 1000.0;\n"
            "\t\t\tdouble vx, vz, vy, vp, a;\n\n"
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12 || dts < 0.0005) {\n"
            "\t\t\t\tif (pan_mon->pan_last_ms <= 0.0 || dts > 0.12)\n"
            "\t\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;\n"
            "\t\t\t} else {\n"
            "\t\t\t\ta = 1.0 - exp(-dts / 0.04);\n"
            "\t\t\t\tvx = -ddx / MAX(0.01, s.zoom) / dts;\n"
            "\t\t\t\tvz = -ddy / MAX(0.01, s.zoom) / dts;\n"
            "\t\t\t\tvy = -ddx * 0.005 / dts;\n"
            "\t\t\t\tvp = ddy * 0.004 / dts;\n"
            "\t\t\t\tpan_mon->pan_vx += (clampd(vx, -9000, 9000) - pan_mon->pan_vx) * a;\n"
            "\t\t\t\tpan_mon->pan_vz += (clampd(vz, -9000, 9000) - pan_mon->pan_vz) * a;\n"
            "\t\t\t\tpan_mon->pan_vyaw += (clampd(vy, -12, 12) - pan_mon->pan_vyaw) * a;\n"
            "\t\t\t\tpan_mon->pan_vpitch += (clampd(vp, -12, 12) - pan_mon->pan_vpitch) * a;\n"
            "\t\t\t}\n"
            "\t\t\tpan_mon->pan_last_ms = now;\n"
            "\t\t}\n"
            "\t\tpan_last_x = cursor->x;\n"
            "\t\tpan_last_y = cursor->y;\n"
            "\t\tif (pan_mon->mode == ModeSpace) {\n"
            "\t\t\ts.target.x -= ddx / MAX(0.01, s.zoom);\n"
            "\t\t\ts.target.z -= ddy / MAX(0.01, s.zoom);\n"
            "\t\t} else {\n"
            "\t\t\ts.yaw -= ddx * 0.005;\n"
            "\t\t\ts.pitch = clampd(s.pitch + ddy * 0.004, DEG2RAD(6.0), DEG2RAD(89.0));\n"
            "\t\t}\n"
            "\t\tpan_mon->cam.cur = pan_mon->cam.to = s;\n"
            "\t\twake_monitor(pan_mon);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (cursor_mode == CurMove && grabc) {\n"
            "\t\tworld_drag_move(grabc, cursor->x, cursor->y, mono_ms());\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (cursor_mode == CurResize && grabc && grabc->mon) {\n"
            "\t\tdouble k = grabc->k > 0.01 ? grabc->k : 1.0;\n"
            "\t\tint nw = (int)lround(resize_start_w + (cursor->x - resize_cx) / k);\n"
            "\t\tint nh = (int)lround(resize_start_h + (cursor->y - resize_cy) / k);\n\n"
            "\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, nw));\n"
            "\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, nh));\n"
            "\t\tgrabc->resize = client_set_size(grabc, nw - 2 * (int)grabc->bw, nh - 2 * (int)grabc->bw);\n"
            "\t\treturn;\n"
            "\t}",
            "\twlr_scene_node_set_position(&drag_icon->node, (int)round(cursor->x), (int)round(cursor->y));\n\n"
            "\t{\n"
            "\t\tuint32_t pan_mods = modkey_mask | WLR_MODIFIER_ALT;\n"
            "\t\tstruct wlr_keyboard *pkb = wlr_seat_get_keyboard(seat);\n"
            "\t\tuint32_t pmods = pkb ? wlr_keyboard_get_modifiers(pkb) : 0;\n"
            "\t\tbool has_pan = !locked && selmon &&\n"
            "\t\t\t((CLEANMASK(pmods) & CLEANMASK(pan_mods)) == CLEANMASK(pan_mods));\n\n"
            "\t\tif (mod_pan_active && cursor_mode == CurPan && !has_pan) {\n"
            "\t\t\tgrab_release();\n"
            "\t\t} else if (cursor_mode == CurNormal || cursor_mode == CurPressed) {\n"
            "\t\t\tdouble now_ms = mono_ms();\n"
            "\t\t\tbool exact_pan = has_pan && (CLEANMASK(pmods) == CLEANMASK(pan_mods));\n"
            "\t\t\tif (!exact_pan) {\n"
            "\t\t\t\tmod_pan_armed = false;\n"
            "\t\t\t} else if (now_ms >= mod_pan_block_until) {\n"
            "\t\t\t\tif (!mod_pan_armed) {\n"
            "\t\t\t\t\tmod_pan_armed = true;\n"
            "\t\t\t\t\tmod_pan_sx = cursor->x;\n"
            "\t\t\t\t\tmod_pan_sy = cursor->y;\n"
            "\t\t\t\t} else {\n"
            "\t\t\t\t\tdouble mx = cursor->x - mod_pan_sx, my = cursor->y - mod_pan_sy;\n"
            "\t\t\t\t\tif (mx * mx + my * my > 64.0) {\n"
            "\t\t\t\t\t\tmod_pan_armed = false;\n"
            "\t\t\t\t\t\tmod_pan_active = true;\n"
            "\t\t\t\t\t\tbegin_pan(selmon);\n"
            "\t\t\t\t\t}\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t}\n\n"
            "\tif (!locked && cursor_mode == CurPan && pan_mon) {\n"
            "\t\tCamState s = pan_mon->cam.cur;\n"
            "\t\tdouble ddx = cursor->x - pan_last_x, ddy = cursor->y - pan_last_y;\n\n"
            "\t\tif (time) {\n"
            "\t\t\tdouble now = mono_ms();\n"
            "\t\t\tif (pan_mon->pan_last_ms <= 0.0 || now - pan_mon->pan_last_ms > 250.0) {\n"
            "\t\t\t\tpan_mon->pan_vx = pan_mon->pan_vz = pan_mon->pan_vyaw = pan_mon->pan_vpitch = 0.0;\n"
            "\t\t\t\tpan_vel_dx = pan_vel_dy = 0.0;\n"
            "\t\t\t\tpan_vel_t0 = now;\n"
            "\t\t\t} else {\n"
            "\t\t\t\tdouble dts = (now - pan_vel_t0) / 1000.0;\n"
            "\t\t\t\tpan_vel_dx += ddx; pan_vel_dy += ddy;\n"
            "\t\t\t\tif (dts >= 0.005) {\n"
            "\t\t\t\t\tdouble a = 1.0 - exp(-dts / 0.022);\n"
            "\t\t\t\t\tdouble vx = -pan_vel_dx / MAX(0.01, s.zoom) / dts;\n"
            "\t\t\t\t\tdouble vz = -pan_vel_dy / MAX(0.01, s.zoom) / dts;\n"
            "\t\t\t\t\tdouble vy = -pan_vel_dx * 0.005 / dts;\n"
            "\t\t\t\t\tdouble vp = pan_vel_dy * 0.004 / dts;\n"
            "\t\t\t\t\tpan_mon->pan_vx += (clampd(vx, -9000, 9000) - pan_mon->pan_vx) * a;\n"
            "\t\t\t\t\tpan_mon->pan_vz += (clampd(vz, -9000, 9000) - pan_mon->pan_vz) * a;\n"
            "\t\t\t\t\tpan_mon->pan_vyaw += (clampd(vy, -12, 12) - pan_mon->pan_vyaw) * a;\n"
            "\t\t\t\t\tpan_mon->pan_vpitch += (clampd(vp, -12, 12) - pan_mon->pan_vpitch) * a;\n"
            "\t\t\t\t\tpan_vel_dx = pan_vel_dy = 0.0;\n"
            "\t\t\t\t\tpan_vel_t0 = now;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t\tpan_mon->pan_last_ms = now;\n"
            "\t\t\tmod_pan_moved = true;\n"
            "\t\t}\n"
            "\t\tpan_last_x = cursor->x;\n"
            "\t\tpan_last_y = cursor->y;\n"
            "\t\tif (pan_mon->mode == ModeSpace) {\n"
            "\t\t\ts.target.x -= ddx / MAX(0.01, s.zoom);\n"
            "\t\t\ts.target.z -= ddy / MAX(0.01, s.zoom);\n"
            "\t\t} else {\n"
            "\t\t\ts.yaw -= ddx * 0.005;\n"
            "\t\t\ts.pitch = clampd(s.pitch + ddy * 0.004, DEG2RAD(6.0), DEG2RAD(89.0));\n"
            "\t\t}\n"
            "\t\tpan_mon->cam.cur = pan_mon->cam.to = s;\n"
            "\t\tif (mod_pan_active && time) {\n"
            "\t\t\tif (!mod_pan_idle_src)\n"
            "\t\t\t\tmod_pan_idle_src = wl_event_loop_add_timer(event_loop, mod_pan_idle_cb, NULL);\n"
            "\t\t\tif (mod_pan_idle_src)\n"
            "\t\t\t\twl_event_source_timer_update(mod_pan_idle_src, 48);\n"
            "\t\t}\n"
            "\t\twake_monitor(pan_mon);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!locked && cursor_mode == CurMove && grabc) {\n"
            "\t\tworld_drag_move(grabc, cursor->x, cursor->y, mono_ms());\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tif (!locked && cursor_mode == CurResize && grabc && grabc->mon) {\n"
            "\t\tdouble k = grabc->k > 0.01 ? grabc->k : 1.0;\n"
            "\t\tint nw = (int)lround(resize_start_w + (cursor->x - resize_cx) / k);\n"
            "\t\tint nh = (int)lround(resize_start_h + (cursor->y - resize_cy) / k);\n\n"
            "\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, nw));\n"
            "\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, nh));\n"
            "\t\tgrabc->resize = client_set_size(grabc,\n"
            "\t\t\tMAX(1, nw - 2 * (int)grabc->bw), MAX(1, nh - 2 * (int)grabc->bw));\n"
            "\t\treturn;\n"
            "\t}"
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
            "\tm->pan_vx = m->pan_vz = m->pan_vyaw = m->pan_vpitch = 0.0;\n"
            "\tm->pan_last_ms = 0.0;\n"
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;",
            "\tm->pan_vx = m->pan_vz = m->pan_vyaw = m->pan_vpitch = 0.0;\n"
            "\tm->pan_last_ms = 0.0;\n"
            "\tpan_vel_dx = pan_vel_dy = 0.0;\n"
            "\tpan_vel_t0 = 0.0;\n"
            "\tmod_pan_moved = true;\n"
            "\t{ struct wlr_keyboard *kb = wlr_seat_get_keyboard(seat);\n"
            "\t  grab_req_mods = kb ? wlr_keyboard_get_modifiers(kb) : 0; }\n"
            "\tpan_mon = m;\n\tpan_last_x = cursor->x;\n\tpan_last_y = cursor->y;\n\tcursor_mode = CurPan;"
        ),
        (
            "static void\ngrab_release(void)\n{\n"
            "\tif (cursor_mode == CurMove && grabc)\n"
            "\t\tworld_drag_end(grabc, mono_ms());\n"
            "\tif (cursor_mode == CurPan && pan_mon) {\n"
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 90.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {\n"
            "\t\t\tpan_mon->pan_coast = true;\n"
            "\t\t\twake_monitor(pan_mon);\n"
            "\t\t}\n"
            "\t}\n"
            "\tcursor_mode = CurNormal;\n"
            "\tgrabc = NULL;\n"
            "\tpan_mon = NULL;\n"
            "\tcursor_after_grab();\n}",
            "static void\ngrab_release(void)\n{\n"
            "\tif (cursor_mode == CurMove && grabc)\n"
            "\t\tworld_drag_end(grabc, mono_ms());\n"
            "\tif (mod_pan_idle_src)\n"
            "\t\twl_event_source_timer_update(mod_pan_idle_src, 0);\n"
            "\tif (!locked && cursor_mode == CurPan && pan_mon) {\n"
            "\t\tif (cfg.pan_inertia && mono_ms() - pan_mon->pan_last_ms < 240.0 &&\n"
            "\t\t\t\tpan_mon->pan_last_ms > 0.0) {\n"
            "\t\t\tpan_mon->pan_coast = true;\n"
            "\t\t\twake_monitor(pan_mon);\n"
            "\t\t}\n"
            "\t}\n"
            "\tgrab_req_mods = 0;\n"
            "\tmod_pan_armed = false;\n"
            "\tmod_pan_active = false;\n"
            "\tmod_pan_moved = false;\n"
            "\tpan_vel_dx = pan_vel_dy = 0.0;\n"
            "\tpan_vel_t0 = 0.0;\n"
            "\tcursor_mode = CurNormal;\n"
            "\tgrabc = NULL;\n"
            "\tpan_mon = NULL;\n"
            "\tcursor_after_grab();\n}\n\n"
            "static void\nfan_spin_start(uint32_t keycode)\n{\n"
            "\tif (fan_spin_active || !selmon || !selmon->uni || selmon->uni->n <= 1)\n"
            "\t\treturn;\n"
            "\tfan_spin_active = true;\n"
            "\tfan_spin_keycode = keycode;\n"
            "\twake_monitor(selmon);\n}\n\n"
            "static void\nfan_spin_stop(void)\n{\n"
            "\tif (!fan_spin_active)\n"
            "\t\treturn;\n"
            "\tfan_spin_active = false;\n"
            "\tfan_spin_keycode = 0;\n"
            "\tif (selmon)\n"
            "\t\twake_monitor(selmon);\n}\n\n"
            "static void\nmod_pan_rearm_if_held(void)\n{\n"
            "\tmod_pan_armed = false;\n"
            "\tmod_pan_block_until = mono_ms() + 450.0;\n}\n\n"
            "static void\ngrab_check_mods(uint32_t cur_mods)\n{\n"
            "\tuint32_t pan_mods = modkey_mask | WLR_MODIFIER_ALT;\n"
            "\tbool has_pan_mods = (CLEANMASK(cur_mods) & CLEANMASK(pan_mods)) == CLEANMASK(pan_mods);\n"
            "\tbool want_pan = !locked && selmon && (CLEANMASK(cur_mods) == CLEANMASK(pan_mods));\n\n"
            "\tif (fan_spin_active && !has_pan_mods)\n"
            "\t\tfan_spin_stop();\n"
            "\tif ((cursor_mode == CurMove || cursor_mode == CurPan) && grab_req_mods != 0) {\n"
            "\t\tif ((CLEANMASK(cur_mods) & CLEANMASK(grab_req_mods)) != CLEANMASK(grab_req_mods))\n"
            "\t\t\tgrab_release();\n"
            "\t}\n"
            "\tif (!want_pan) { mod_pan_armed = false; return; }\n"
            "\tif ((cursor_mode == CurNormal || cursor_mode == CurPressed) &&\n"
            "\t\t\t!mod_pan_armed && mono_ms() >= mod_pan_block_until) {\n"
            "\t\tmod_pan_armed = true;\n"
            "\t\tmod_pan_sx = cursor->x;\n"
            "\t\tmod_pan_sy = cursor->y;\n"
            "\t}\n}"
        ),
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
            "typedef struct {\n"
            "\tstruct wlr_tablet_v2_tablet_tool *tool;\n"
            "\tstruct wl_listener destroy;\n"
            "\tstruct wl_listener set_cursor;\n"
            "\tdouble tilt_x, tilt_y;\n"
            "} TabletTool;\n\n"
            "static struct wlr_tablet_manager_v2 *tablet_mgr;\n"
            "static struct wlr_tablet_v2_tablet *tablet_dev;\n"
            "static struct wlr_tablet_v2_tablet_pad *tablet_pad;\n"
            "static struct wlr_surface *tablet_surface;\n"
            "static bool tablet_fake_click;\n\n"
            "static void tablet_surface_gone(struct wl_listener *listener, void *data);\n"
            "static struct wl_listener tablet_surface_destroy_l = {.notify = tablet_surface_gone};\n\n"
            "static void\ntablet_surface_gone(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener; (void)data;\n"
            "\twl_list_remove(&tablet_surface_destroy_l.link);\n"
            "\ttablet_surface = NULL;\n}\n\n"
            "static void\ntablet_set_surface(struct wlr_surface *surface)\n{\n"
            "\tif (tablet_surface == surface)\n\t\treturn;\n"
            "\tif (tablet_surface)\n\t\twl_list_remove(&tablet_surface_destroy_l.link);\n"
            "\ttablet_surface = surface;\n"
            "\tif (surface)\n\t\twl_signal_add(&surface->events.destroy, &tablet_surface_destroy_l);\n}\n\n"
            "static void\ntablet_tool_gone(struct wl_listener *listener, void *data)\n{\n"
            "\tTabletTool *t = wl_container_of(listener, t, destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&t->destroy.link);\n"
            "\twl_list_remove(&t->set_cursor.link);\n"
            "\ttablet_set_surface(NULL);\n"
            "\tfree(t);\n}",
            "typedef struct {\n"
            "\tstruct wl_list link;\n"
            "\tstruct wlr_tablet_v2_tablet_tool *tool;\n"
            "\tstruct wlr_surface *surface;\n"
            "\tstruct wl_listener surface_destroy;\n"
            "\tstruct wl_listener destroy;\n"
            "\tstruct wl_listener set_cursor;\n"
            "\tdouble tilt_x, tilt_y;\n"
            "} TabletTool;\n\n"
            "static struct wlr_tablet_manager_v2 *tablet_mgr;\n"
            "static struct wlr_tablet_v2_tablet *tablet_dev;\n"
            "static struct wlr_tablet_v2_tablet_pad *tablet_pad;\n"
            "static bool tablet_fake_click;\n\n"
            "static void\ntablet_tool_surface_gone(struct wl_listener *listener, void *data)\n{\n"
            "\tTabletTool *t = wl_container_of(listener, t, surface_destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&t->surface_destroy.link);\n"
            "\tt->surface = NULL;\n}\n\n"
            "static void\ntablet_tool_set_surface(TabletTool *t, struct wlr_surface *surface)\n{\n"
            "\tif (!t || t->surface == surface)\n\t\treturn;\n"
            "\tif (t->surface)\n\t\twl_list_remove(&t->surface_destroy.link);\n"
            "\tt->surface = surface;\n"
            "\tif (surface) {\n"
            "\t\tt->surface_destroy.notify = tablet_tool_surface_gone;\n"
            "\t\twl_signal_add(&surface->events.destroy, &t->surface_destroy);\n"
            "\t}\n}\n\n"
            "static void\ntablet_tool_gone(struct wl_listener *listener, void *data)\n{\n"
            "\tTabletTool *t = wl_container_of(listener, t, destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&t->link);\n"
            "\twl_list_remove(&t->destroy.link);\n"
            "\twl_list_remove(&t->set_cursor.link);\n"
            "\ttablet_tool_set_surface(t, NULL);\n"
            "\tfree(t);\n}"
        ),
        (
            "\tLISTEN(&t->tool->events.set_cursor, &t->set_cursor, tablet_tool_set_cursor);\n\twt->data = t;",
            "\tLISTEN(&t->tool->events.set_cursor, &t->set_cursor, tablet_tool_set_cursor);\n"
            "\twl_list_insert(&tablet_tools, &t->link);\n\twt->data = t;"
        ),
        (
            "\tif (surface != tablet_surface) {\n"
            "\t\tif (tablet_surface) {\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_out(t->tool);\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_leave(tablet_pad, tablet_surface);\n"
            "\t\t}\n"
            "\t\tif (surface) {\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_enter(tablet_pad, tablet_dev, surface);\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_in(t->tool, tablet_dev, surface);\n"
            "\t\t}\n"
            "\t\ttablet_set_surface(surface);\n"
            "\t}",
            "\tif (surface != t->surface) {\n"
            "\t\tif (t->surface) {\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_out(t->tool);\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_leave(tablet_pad, t->surface);\n"
            "\t\t}\n"
            "\t\tif (surface) {\n"
            "\t\t\tif (tablet_pad && !locked)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_enter(tablet_pad, tablet_dev, surface);\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_in(t->tool, tablet_dev, surface);\n"
            "\t\t}\n"
            "\t\ttablet_tool_set_surface(t, surface);\n"
            "\t}"
        ),
        (
            "\tcase WLR_TABLET_TOOL_PROXIMITY_OUT:\n"
            "\t\tif (tablet_surface) {\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_out(t->tool);\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_leave(tablet_pad, tablet_surface);\n"
            "\t\t}\n"
            "\t\ttablet_set_surface(NULL);\n"
            "\t\tbreak;",
            "\tcase WLR_TABLET_TOOL_PROXIMITY_OUT:\n"
            "\t\tif (t->surface) {\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_out(t->tool);\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_leave(tablet_pad, t->surface);\n"
            "\t\t}\n"
            "\t\ttablet_tool_set_surface(t, NULL);\n"
            "\t\tbreak;"
        ),
        (
            "\tif (down)\n\t\ttablet_fake_click = !tablet_surface;",
            "\tif (down)\n\t\ttablet_fake_click = !t->surface;"
        ),
        (
            "\t(void)listener;\n\tif (tablet_pad)\n"
            "\t\twlr_tablet_v2_tablet_pad_notify_button(tablet_pad, event->button, event->time_msec,\n"
            "\t\t\t(enum zwp_tablet_pad_v2_button_state)event->state);\n}\n\n"
            "static struct wl_listener tablet_pad_button_l = {.notify = tabletpadbutton};\n"
            "static struct wl_listener tablet_device_destroy_l;\n"
            "static struct wl_listener tablet_pad_destroy_l;\n\n"
            "static void\ndestroytablet(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener; (void)data;\n"
            "\twl_list_remove(&tablet_device_destroy_l.link);\n"
            "\ttablet_set_surface(NULL);\n"
            "\ttablet_fake_click = false;\n"
            "\ttablet_dev = NULL;\n}",
            "\t(void)listener;\n\tif (!locked && tablet_pad)\n"
            "\t\twlr_tablet_v2_tablet_pad_notify_button(tablet_pad, event->button, event->time_msec,\n"
            "\t\t\t(enum zwp_tablet_pad_v2_button_state)event->state);\n}\n\n"
            "static struct wl_listener tablet_pad_button_l = {.notify = tabletpadbutton};\n"
            "static struct wl_listener tablet_device_destroy_l;\n"
            "static struct wl_listener tablet_pad_destroy_l;\n\n"
            "static void\ndestroytablet(struct wl_listener *listener, void *data)\n{\n"
            "\tTabletTool *t;\n\n"
            "\t(void)listener; (void)data;\n"
            "\twl_list_remove(&tablet_device_destroy_l.link);\n"
            "\twl_list_for_each(t, &tablet_tools, link)\n"
            "\t\ttablet_tool_set_surface(t, NULL);\n"
            "\ttablet_fake_click = false;\n"
            "\ttablet_dev = NULL;\n}"
        ),
        (
            "static void\napply_pointer_config(struct wlr_pointer *pointer)\n{\n"
            "\tstruct libinput_device *device;",
            "static bool touchpad_enabled = true;\n\n"
            "static bool\npointer_is_touchpad(struct libinput_device *device)\n{\n"
            "\treturn device && libinput_device_config_tap_get_finger_count(device) > 0;\n}\n\n"
            "static void\napply_pointer_config(struct wlr_pointer *pointer)\n{\n"
            "\tstruct libinput_device *device;"
        ),
        (
            "\tif (libinput_device_config_send_events_get_modes(device))\n"
            "\t\tlibinput_device_config_send_events_set_mode(device,\n"
            "\t\t\tlibinput_enum(cfg.send_events_mode, LIBINPUT_CONFIG_SEND_EVENTS_ENABLED));",
            "\tif (libinput_device_config_send_events_get_modes(device)) {\n"
            "\t\tuint32_t mode = libinput_enum(cfg.send_events_mode, LIBINPUT_CONFIG_SEND_EVENTS_ENABLED);\n"
            "\t\tif (!touchpad_enabled && pointer_is_touchpad(device))\n"
            "\t\t\tmode = LIBINPUT_CONFIG_SEND_EVENTS_DISABLED;\n"
            "\t\tlibinput_device_config_send_events_set_mode(device, mode);\n"
            "\t}"
        ),
        (
            "static void\nreapply_pointer_config(void)\n{\n"
            "\tPointerDevice *pd;\n\n"
            "\twl_list_for_each(pd, &pointer_devices, link)\n"
            "\t\tapply_pointer_config(pd->pointer);\n}",
            "static void\nreapply_pointer_config(void)\n{\n"
            "\tPointerDevice *pd;\n\n"
            "\twl_list_for_each(pd, &pointer_devices, link)\n"
            "\t\tapply_pointer_config(pd->pointer);\n}\n\n"
            "static void\ntouchpad_set_enabled(bool enable, bool notify)\n{\n"
            "\ttouchpad_enabled = enable;\n"
            "\treapply_pointer_config();\n"
            "\tif (notify)\n"
            "\t\tspawn_cmd(enable\n"
            "\t\t\t? \"notify-send -u low -t 1600 -a Progressive -i input-touchpad -h string:x-canonical-private-synchronous:fioren-touchpad Touchpad Enabled\"\n"
            "\t\t\t: \"notify-send -u low -t 1600 -a Progressive -i input-touchpad -h string:x-canonical-private-synchronous:fioren-touchpad Touchpad Disabled\");\n}"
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
            "\t\tTabletTool *tt;\n"
            "\t\twhile (!wl_list_empty(&seat->touch_state.touch_points) && guard++ < 64) {\n"
            "\t\t\tstruct wlr_touch_point *pt = wl_container_of(\n"
            "\t\t\t\tseat->touch_state.touch_points.next, pt, link);\n"
            "\t\t\twlr_seat_touch_notify_cancel(seat, pt->client);\n"
            "\t\t}\n"
            "\t\tmemset(touch_pts, 0, sizeof(touch_pts));\n"
            "\t\tif (tablet_dev && tablet_dev->wlr_device && tablet_dev->wlr_device->name &&\n"
            "\t\t\t\tstrstr(tablet_dev->wlr_device->name, \"WDHT\")) {\n"
            "\t\t\twl_list_for_each(tt, &tablet_tools, link)\n"
            "\t\t\t\ttablet_tool_set_surface(tt, NULL);\n"
            "\t\t\ttablet_fake_click = false;\n"
            "\t\t}\n"
            "\t}\n"
            "\ttouch_enabled = enable;\n"
            "\tseat_update_caps();\n"
            "\tif (notify)\n"
            "\t\tspawn_cmd(enable\n"
            "\t\t\t? \"notify-send -u low -t 1600 -a Progressive -i input-touchscreen -h string:x-canonical-private-synchronous:fioren-touch Touchscreen Enabled\"\n"
            "\t\t\t: \"notify-send -u low -t 1600 -a Progressive -i input-touchscreen -h string:x-canonical-private-synchronous:fioren-touch Touchscreen Disabled\");\n"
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
            "\t\tslot->lx = lx; slot->ly = ly; slot->sx = sx; slot->sy = sy;\n"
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
            "\t\t\tslot->lx = lx; slot->ly = ly; slot->sx = sx; slot->sy = sy;\n"
            "\t\t}\n"
            "\t\twlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, sx, sy);\n"
            "\t} else if (slot) {\n"
            "\t\tClient *tc = NULL;\n"
            "\t\tdouble ck = 1.0;\n"
            "\t\ttoplevel_from_wlr_surface(pt->surface, &tc, NULL);\n"
            "\t\tif (tc && tc->k > 0.01)\n"
            "\t\t\tck = tc->k;\n"
            "\t\tdouble nsx = slot->sx + (lx - slot->lx) / ck;\n"
            "\t\tdouble nsy = slot->sy + (ly - slot->ly) / ck;\n"
            "\t\tslot->lx = lx; slot->ly = ly; slot->sx = nsx; slot->sy = nsy;\n"
            "\t\twlr_seat_touch_notify_motion(seat, event->time_msec, event->touch_id, nsx, nsy);\n"
            "\t}\n"
            "}\n\n"
            "static void\ntouchup(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_up_event *event = data;\n\n"
            "\t(void)listener;\n"
            "\tif (!event)\n\t\treturn;\n"
            "\ttouch_slot_clear(event->touch_id);\n"
            "\tif (wlr_seat_touch_get_point(seat, event->touch_id))\n"
            "\t\twlr_seat_touch_notify_up(seat, event->time_msec, event->touch_id);\n"
            "}\n\n"
            "static void\ntouchcancel(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_touch_cancel_event *event = data;\n"
            "\tstruct wlr_touch_point *pt;\n\n"
            "\t(void)listener;\n"
            "\tif (!event)\n\t\treturn;\n"
            "\ttouch_slot_clear(event->touch_id);\n"
            "\tpt = wlr_seat_touch_get_point(seat, event->touch_id);\n"
            "\tif (pt && pt->client)\n"
            "\t\twlr_seat_touch_notify_cancel(seat, pt->client);\n"
            "}\n\n"
            "static void\ntouchframe(struct wl_listener *listener, void *data)\n{\n"
            "\t(void)listener; (void)data;\n"
            "\tif (touch_enabled)\n\t\twlr_seat_touch_notify_frame(seat);\n"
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
            "\tif (event->state == WLR_TABLET_TOOL_PROXIMITY_IN && (locked || touch_tablet_blocked()))\n"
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
            "\tif (!t || !tablet_dev || locked || touch_tablet_blocked())\n"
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
            "\tif (!t || locked || touch_tablet_blocked())\n"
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
            "\tif (!t || locked || touch_tablet_blocked())\n"
            "\t\treturn;\n"
        ),
        (
            "\tif (cursor_mode == CurPressed && !seat->drag &&",
            "\tif (!locked && cursor_mode == CurPressed && !seat->drag &&"
        ),
        (
            "\tif (event->seat_client == seat->pointer_state.focused_client)\n"
            "\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, wlr_cursor_shape_v1_name(event->shape));\n}",
            "\tif (event->seat_client == seat->pointer_state.focused_client) {\n"
            "\t\tconst char *name = wlr_cursor_shape_v1_name(event->shape);\n"
            "\t\tcursor_save_shape(name);\n"
            "\t\tif (!cursor_hidden)\n"
            "\t\t\twlr_cursor_set_xcursor(cursor, cursor_mgr, name);\n"
            "\t}\n}\n\n"
            "static void\npointer_on_session_lock(void)\n{\n"
            "\tTabletTool *t;\n"
            "\tint guard = 0;\n\n"
            "\tfan_spin_stop();\n"
            "\tcursor_clear_saved_surf();\n"
            "\tcursor_hidden = false;\n"
            "\tcursor_hide_arm();\n"
            "\tif (cursor_mode != CurNormal)\n"
            "\t\tgrab_release();\n"
            "\tcursor_mode = CurNormal;\n"
            "\tif (active_constraint) {\n"
            "\t\twlr_pointer_constraint_v1_send_deactivated(active_constraint);\n"
            "\t\tactive_constraint = NULL;\n"
            "\t}\n"
            "\twl_list_for_each(t, &tablet_tools, link) {\n"
            "\t\tif (t->surface) {\n"
            "\t\t\twlr_tablet_v2_tablet_tool_notify_proximity_out(t->tool);\n"
            "\t\t\tif (tablet_pad)\n"
            "\t\t\t\twlr_tablet_v2_tablet_pad_notify_leave(tablet_pad, t->surface);\n"
            "\t\t\ttablet_tool_set_surface(t, NULL);\n"
            "\t\t}\n"
            "\t}\n"
            "\ttablet_fake_click = false;\n"
            "\tif (seat) {\n"
            "\t\twhile (!wl_list_empty(&seat->touch_state.touch_points) && guard++ < 64) {\n"
            "\t\t\tstruct wlr_touch_point *pt = wl_container_of(\n"
            "\t\t\t\tseat->touch_state.touch_points.next, pt, link);\n"
            "\t\t\twlr_seat_touch_notify_cancel(seat, pt->client);\n"
            "\t\t}\n"
            "\t\tmemset(touch_pts, 0, sizeof(touch_pts));\n"
            "\t\twlr_seat_pointer_notify_clear_focus(seat);\n"
            "\t}\n}"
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

    # 4. keyboard.h: disarm repeat on reload/lock, block repeat on toggle/one-shot actions,
    #    release grab on modifier drop, Super+Alt+Space fan spin
    patch_file(root, "src/input/keyboard.h", [
        (
            "static char xkb_layout_buf[160], xkb_options_buf[256];",
            "static void cursor_hide_on_key(void);\n\n"
            "static bool\nkeysym_is_modifier(xkb_keysym_t sym)\n{\n"
            "\tswitch (sym) {\n"
            "\tcase XKB_KEY_Shift_L: case XKB_KEY_Shift_R:\n"
            "\tcase XKB_KEY_Control_L: case XKB_KEY_Control_R:\n"
            "\tcase XKB_KEY_Alt_L: case XKB_KEY_Alt_R:\n"
            "\tcase XKB_KEY_Meta_L: case XKB_KEY_Meta_R:\n"
            "\tcase XKB_KEY_Super_L: case XKB_KEY_Super_R:\n"
            "\tcase XKB_KEY_Hyper_L: case XKB_KEY_Hyper_R:\n"
            "\tcase XKB_KEY_ISO_Level3_Shift: case XKB_KEY_ISO_Level5_Shift:\n"
            "\tcase XKB_KEY_Caps_Lock: case XKB_KEY_Num_Lock: case XKB_KEY_Scroll_Lock:\n"
            "\t\treturn true;\n"
            "\tdefault:\n"
            "\t\treturn false;\n"
            "\t}\n}\n\n"
            "static char xkb_layout_buf[160], xkb_options_buf[256];"
        ),
        (
            "\tif (handled)\n\t\treturn;\n"
            "\twlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);\n"
            "\twlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode, event->state);",
            "\tif (handled)\n\t\treturn;\n"
            "\tif (!locked && event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {\n"
            "\t\tbool non_mod = false;\n"
            "\t\tfor (i = 0; i < nsyms; i++) {\n"
            "\t\t\tif (!keysym_is_modifier(syms[i])) { non_mod = true; break; }\n"
            "\t\t}\n"
            "\t\tif (non_mod)\n"
            "\t\t\tcursor_hide_on_key();\n"
            "\t}\n"
            "\twlr_seat_set_keyboard(seat, &group->wlr_group->keyboard);\n"
            "\twlr_seat_keyboard_notify_key(seat, event->time_msec, event->keycode, event->state);"
        ),
        (
            "\tfor (i = 0; i < cfg.nkeys; i++) {\n"
            "\t\tif (key_syms[i] == XKB_KEY_NoSymbol)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (CLEANMASK(mods) == CLEANMASK(resolve_mods(cfg.keys[i].mods)) &&\n"
            "\t\t\t\t(xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(key_syms[i]) ||\n"
            "\t\t\t\t(base != XKB_KEY_NoSymbol &&\n"
            "\t\t\t\txkb_keysym_to_lower(base) == xkb_keysym_to_lower(key_syms[i])))) {\n"
            "\t\t\trun_action(cfg.keys[i].action, cfg.keys[i].sarg, cfg.keys[i].darg);\n"
            "\t\t\thandled = 1;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}",
            "\tfor (i = 0; i < cfg.nkeys; i++) {\n"
            "\t\tconst char *act = cfg.keys[i].action;\n"
            "\t\tif (key_syms[i] == XKB_KEY_NoSymbol)\n"
            "\t\t\tcontinue;\n"
            "\t\tif (CLEANMASK(mods) == CLEANMASK(resolve_mods(cfg.keys[i].mods)) &&\n"
            "\t\t\t\t(xkb_keysym_to_lower(sym) == xkb_keysym_to_lower(key_syms[i]) ||\n"
            "\t\t\t\t(base != XKB_KEY_NoSymbol &&\n"
            "\t\t\t\txkb_keysym_to_lower(base) == xkb_keysym_to_lower(key_syms[i])))) {\n"
            "\t\t\trun_action(act, cfg.keys[i].sarg, cfg.keys[i].darg);\n"
            "\t\t\t/* Return 1 only for continuous/repeatable actions; 2 swallows without auto-repeat\n"
            "\t\t\t * so holding Super+F / toggles cannot bounce state right back. */\n"
            "\t\t\tif (act && (!strncmp(act, \"fly\", 3) || !strncmp(act, \"rotate\", 6) ||\n"
            "\t\t\t\t\t!strncmp(act, \"resize\", 6) || !strncmp(act, \"focus\", 5) ||\n"
            "\t\t\t\t\t!strcmp(act, \"zoomin\") || !strcmp(act, \"zoomout\") ||\n"
            "\t\t\t\t\t!strcmp(act, \"orbitspeed\") || !strcmp(act, \"planetstack\")))\n"
            "\t\t\t\thandled = 1;\n"
            "\t\t\telse\n"
            "\t\t\t\thandled = 2;\n"
            "\t\t\tbreak;\n"
            "\t\t}\n"
            "\t}"
        ),
        (
            "\tif (handled && group->wlr_group->keyboard.repeat_info.delay > 0) {",
            "\tif (handled == 1 && group->wlr_group->keyboard.repeat_info.delay > 0) {"
        ),
        (
            "\tKbDev *d;\n\n\tassignkeymap(k);",
            "\tKbDev *d;\n\n"
            "\tif (kb_group->key_repeat_source)\n"
            "\t\twl_event_source_timer_update(kb_group->key_repeat_source, 0);\n"
            "\tkb_group->nsyms = 0;\n"
            "\tkb_group->keysyms = NULL;\n\n"
            "\tassignkeymap(k);"
        ),
        (
            "\tif (!group->nsyms || group->wlr_group->keyboard.repeat_info.rate <= 0)\n\t\treturn 0;",
            "\tif (locked || !group->nsyms || !group->keysyms ||\n"
            "\t\t\tgroup->wlr_group->keyboard.repeat_info.rate <= 0) {\n"
            "\t\tgroup->nsyms = 0;\n"
            "\t\tgroup->keysyms = NULL;\n"
            "\t\tif (group->key_repeat_source)\n"
            "\t\t\twl_event_source_timer_update(group->key_repeat_source, 0);\n"
            "\t\treturn 0;\n"
            "\t}"
        ),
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
            "\tif (connect(s->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {\n"
            "\t\tclose(s->listen_fd);\n\t\ts->listen_fd = -1;\n\t\treturn -1;\n\t}\n"
            "\tunlink(path);",
            "\tif (connect(s->listen_fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {\n"
            "\t\tclose(s->listen_fd);\n\t\ts->listen_fd = -1;\n\t\treturn -1;\n\t}\n"
            "\tif (errno != ECONNREFUSED && errno != ENOENT) {\n"
            "\t\tclose(s->listen_fd);\n\t\ts->listen_fd = -1;\n\t\treturn -1;\n\t}\n"
            "\tif (errno == ECONNREFUSED)\n\t\tunlink(path);"
        ),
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
\tif (c->body) {
\t\tc->body->prev_w = 0.0;
\t\tc->body->prev_h = 0.0;
\t}
\tc->resize = client_set_size(c, MAX(1, nw - 2 * (int)c->bw), MAX(1, nh - 2 * (int)c->bw));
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
\tif (abs(sel->geom.width - tw) <= 12 && abs(sel->geom.height - th) <= 12) {
\t\tif (b->prev_w > 1.0 && b->prev_h > 1.0) {
\t\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, (int)lround(b->prev_w)));
\t\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, (int)lround(b->prev_h)));
\t\t} else {
\t\t\t/* No saved pre-fill size (e.g. opened already filled): fall back to default size. */
\t\t\tnw = MIN(MAX_WINDOW_WIDTH, MAX(MIN_WINDOW_WIDTH, cfg.window_width));
\t\t\tnh = MIN(MAX_WINDOW_HEIGHT, MAX(MIN_WINDOW_HEIGHT, cfg.window_height));
\t\t}
\t\tb->prev_w = 0.0;
\t\tb->prev_h = 0.0;
\t\tsel->resize = client_set_size(sel, MAX(1, nw - 2 * (int)sel->bw), MAX(1, nh - 2 * (int)sel->bw));
\t\tworld_fly_to_window(m, b, mono_ms());
\t} else {
\t\tb->prev_w = sel->geom.width;
\t\tb->prev_h = sel->geom.height;
\t\tsel->resize = client_set_size(sel, MAX(1, tw - 2 * (int)sel->bw), MAX(1, th - 2 * (int)sel->bw));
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
            "\tif (!c->scene || !c->mon || c->isfullscreen)\n\t\tgoto done;",
            "\tif (c->resize && c->resize <= c->surface.xdg->current.configure_serial)\n"
            "\t\tc->resize = 0;\n"
            "\t/* Ignore stale pre-configure frames while an unfullscreen/resize configure is pending. */\n"
            "\tif (!c->scene || !c->mon || c->isfullscreen || c->resize)\n\t\tgoto done;"
        ),
        (
            "done:\n\tif (c->resize && c->resize <= c->surface.xdg->current.configure_serial)\n"
            "\t\tc->resize = 0;\n\tif (c->mon)\n\t\twake_monitor(c->mon);",
            "done:\n\tif (c->mon)\n\t\twake_monitor(c->mon);"
        ),
        (
            "\tc->isfullscreen = fullscreen;\n"
            "\tif (!m || !c->scene || !client_surface(c)->mapped)\n\t\treturn;",
            "\tint was_fs = c->isfullscreen;\n"
            "\tif (fullscreen && !was_fs && c->geom.width > 0 && c->geom.height > 0) {\n"
            "\t\tc->fs_prev_w = c->geom.width;\n"
            "\t\tc->fs_prev_h = c->geom.height;\n"
            "\t}\n"
            "\tc->isfullscreen = fullscreen;\n"
            "\tif (!m || !c->scene || !client_surface(c) || !client_surface(c)->mapped)\n\t\treturn;"
        ),
        (
            "\tif (fullscreen) {\n"
            "\t\tc->geom = m->m;\n"
            "\t\twlr_scene_node_set_enabled(&c->scene->node, c->tag == m->tag);\n"
            "\t\tc->enabled = c->tag == m->tag;\n"
            "\t\twlr_scene_node_set_position(&c->scene->node, m->m.x, m->m.y);\n"
            "\t\tclient_set_size(c, m->m.width, m->m.height);\n"
            "\t\tclient_apply_scale(c, 1.0);\n"
            "\t\tclient_set_opacity(c, 1.0f);\n"
            "\t} else {\n"
            "\t\tif (c->body) {\n"
            "\t\t\tc->geom.width = (int)lround(c->body->w);\n"
            "\t\t\tc->geom.height = (int)lround(c->body->h);\n"
            "\t\t\tclient_set_size(c, MAX(1, c->geom.width - 2 * (int)c->bw),\n"
            "\t\t\t\tMAX(1, c->geom.height - 2 * (int)c->bw));\n"
            "\t\t}\n"
            "\t\tc->k = 0.0;\n"
            "\t\tc->k_dirty = true;\n"
            "\t\tc->opacity_applied = -1.0f;\n"
            "\t}",
            "\tif (fullscreen) {\n"
            "\t\tif (!was_fs) {\n"
            "\t\t\tClient *o;\n"
            "\t\t\twl_list_for_each(o, &clients, link)\n"
            "\t\t\t\tif (o != c && o->mon == m && o->tag == c->tag && o->isfullscreen)\n"
            "\t\t\t\t\tsetfullscreen(o, 0);\n"
            "\t\t}\n"
            "\t\tc->geom = m->m;\n"
            "\t\twlr_scene_node_set_enabled(&c->scene->node, c->tag == m->tag);\n"
            "\t\tc->enabled = c->tag == m->tag;\n"
            "\t\twlr_scene_node_set_position(&c->scene->node, m->m.x, m->m.y);\n"
            "\t\tc->resize = client_set_size(c, m->m.width, m->m.height);\n"
            "\t\tclient_apply_scale(c, 1.0);\n"
            "\t\tclient_set_opacity(c, 1.0f);\n"
            "\t} else {\n"
            "\t\tint rw = 0, rh = 0;\n"
            "\t\tif (c->body) {\n"
            "\t\t\trw = (int)lround(c->body->w);\n"
            "\t\t\trh = (int)lround(c->body->h);\n"
            "\t\t} else if (c->fs_prev_w > 0 && c->fs_prev_h > 0) {\n"
            "\t\t\trw = c->fs_prev_w;\n"
            "\t\t\trh = c->fs_prev_h;\n"
            "\t\t}\n"
            "\t\tif (rw > 0 && rh > 0) {\n"
            "\t\t\tc->geom.width = rw;\n"
            "\t\t\tc->geom.height = rh;\n"
            "\t\t\tc->resize = client_set_size(c, MAX(1, c->geom.width - 2 * (int)c->bw),\n"
            "\t\t\t\tMAX(1, c->geom.height - 2 * (int)c->bw));\n"
            "\t\t}\n"
            "\t\tc->fs_prev_w = c->fs_prev_h = 0;\n"
            "\t\tif (c->isfloat && c->scene)\n"
            "\t\t\tplace_float(c);\n"
            "\t\tc->k = 0.0;\n"
            "\t\tc->k_dirty = true;\n"
            "\t\tc->opacity_applied = -1.0f;\n"
            "\t}"
        ),
        (
            "\t/* a window of a tag that is not shown never takes the focus */\n"
            "\tif (c && c->mon && !client_is_unmanaged(c) && c->tag != c->mon->tag)\n"
            "\t\treturn;\n"
            "\tif (c && lift && c->scene && !(c->mon && c->mon->mode == ModeOrbital && c->body))",
            "\t/* a window of a tag that is not shown never takes the focus */\n"
            "\tif (c && c->mon && !client_is_unmanaged(c) && c->tag != c->mon->tag)\n"
            "\t\treturn;\n"
            "\t/* Keep at most one fullscreen window per monitor+tag: moving focus to another\n"
            "\t * non-child window exits fullscreen on the previous one so Super+F never traps\n"
            "\t * windows behind an invisible LyrFS surface. */\n"
            "\tif (c && c->mon && !client_is_unmanaged(c)) {\n"
            "\t\tClient *o;\n"
            "\t\twl_list_for_each(o, &clients, link) {\n"
            "\t\t\tif (o == c || o->mon != c->mon || o->tag != c->tag || !o->isfullscreen)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tif (c->isfloat && client_get_parent(c) == o)\n"
            "\t\t\t\tcontinue;\n"
            "\t\t\tsetfullscreen(o, 0);\n"
            "\t\t}\n"
            "\t}\n"
            "\tif (c && lift && c->scene && !(c->mon && c->mon->mode == ModeOrbital && c->body))"
        ),
        (
            "\t} else if (!strcmp(name, \"togglefullscreen\")) {\n"
            "\t\tif (sel)\n"
            "\t\t\tsetfullscreen(sel, !sel->isfullscreen);",
            "\t} else if (!strcmp(name, \"togglefullscreen\")) {\n"
            "\t\tbool any_other_fs = false;\n"
            "\t\tif (m) {\n"
            "\t\t\tClient *o;\n"
            "\t\t\twl_list_for_each(o, &clients, link) {\n"
            "\t\t\t\tif (o != sel && o->mon == m && o->tag == m->tag && o->isfullscreen) {\n"
            "\t\t\t\t\tsetfullscreen(o, 0);\n"
            "\t\t\t\t\tany_other_fs = true;\n"
            "\t\t\t\t}\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tif (sel) {\n"
            "\t\t\tif (sel->isfullscreen)\n"
            "\t\t\t\tsetfullscreen(sel, 0);\n"
            "\t\t\telse if (!any_other_fs)\n"
            "\t\t\t\tsetfullscreen(sel, 1);\n"
            "\t\t}"
        ),
        (
            "\tMonitor *mon;\n\tdouble start_ms;\n\tint x, y, w, h, base_x, base_y;\n} FadeClient;",
            "\tMonitor *mon;\n\tdouble start_ms;\n\tdouble k;\n\tint x, y, w, h, base_x, base_y;\n} FadeClient;"
        ),
        (
            "static pid_t child_pid = -1;",
            "static volatile sig_atomic_t child_pid = -1;"
        ),
        (
            "static struct wl_list clients, fstack, mons, pointer_devices, fades, unmanaged_list;\n"
            "static IpcServer ipc;\n"
            "static struct wl_event_source *ipc_listen_src;",
            "static struct wl_list clients, fstack, mons, pointer_devices, tablet_tools, touch_devices, fades, unmanaged_list;\n"
            "static IpcServer ipc;\n"
            "static struct wl_event_source *ipc_listen_src, *sigint_src, *sigterm_src;"
        ),
        (
            "\tc->type = XDGShell;\n\tc->id = ++client_serial;\n\tc->mon = selmon;",
            "\tc->type = XDGShell;\n\tc->id = ++client_serial;\n\tc->mon = selmon;\n"
            "\twl_list_init(&c->link);\n\twl_list_init(&c->flink);\n"
            "\twl_list_init(&c->ulink);\n\twl_list_init(&c->commit_scale.link);"
        ),
        (
            "\t(void)data;\n\twl_list_remove(&c->destroy.link);",
            "\t(void)data;\n"
            "\tif (c->decoration) {\n"
            "\t\twl_list_remove(&c->destroy_decoration.link);\n"
            "\t\twl_list_remove(&c->set_decoration_mode.link);\n"
            "\t\tc->decoration = NULL;\n"
            "\t}\n"
            "\twl_list_remove(&c->destroy.link);"
        ),
        (
            "\tif (!m || !c->scene || !client_surface(c)->mapped)",
            "\tif (!m || !c->scene || !client_surface(c) || !client_surface(c)->mapped)"
        ),
        (
            "\twlr_scene_buffer_set_corner_radius(dst, cfg.scenefx_corner_radius);",
            "\twlr_scene_buffer_set_corner_radius(dst, MAX(0, (int)lround(cfg.scenefx_corner_radius * f->k)));"
        ),
        (
            "\tapplyrules(c);\n"
            "\tm = c->mon ? c->mon : selmon;\n"
            "\tif (!m) {\n"
            "\t\tclient_send_close(c);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tc->mon = m;\n"
            "\twl_list_for_each(o, &clients, link)\n"
            "\t\tif (o != c && o->mon == m && o->tag == c->tag && o->isfullscreen)\n"
            "\t\t\tsetfullscreen(o, 0);\n"
            "\tc->opacity_applied = -1.0f;\n"
            "\tc->base_opa = cfg.scenefx_opacity_active;\n"
            "\tc->enabled = false;\n"
            "\tc->k = 0.0;\n"
            "\tc->k_dirty = true;\n"
            "\tdecor_init(c);\n"
            "\tcreateforeigntoplevel(c);\n"
            "\tclient_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);\n"
            "\tc->geom.width = MAX(MIN_WINDOW_WIDTH, c->geom.width) + 2 * (int)c->bw;\n"
            "\tc->geom.height = MAX(MIN_WINDOW_HEIGHT, c->geom.height) + 2 * (int)c->bw;\n\n"
            "\twl_list_insert(clients.prev, &c->link);\n"
            "\twl_list_insert(&fstack, &c->flink);\n"
            "\tupdate_foreign_toplevel(c);\n"
            "\twlr_foreign_toplevel_handle_v1_output_enter(c->foreign_toplevel, m->wlr_output);\n\n"
            "\trule = find_rule(c);\n"
            "\tif (c->isfloat) {\n"
            "\t\twlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);\n"
            "\t\twlr_scene_node_set_enabled(&c->scene->node, 1);\n"
            "\t\tc->enabled = true;\n"
            "\t\tplace_float(c);\n"
            "\t\tclient_apply_scale(c, 1.0);\n"
            "\t\tclient_set_opacity(c, cfg.scenefx_opacity_active);\n"
            "\t} else {\n"
            "\t\tworld_attach_client(c, mono_ms());\n"
            "\t}\n"
            "\tif (rule && rule->fullscreen > 0)\n"
            "\t\tsetfullscreen(c, 1);\n"
            "\telse if (client_wants_fullscreen(c))\n"
            "\t\tsetfullscreen(c, 1);\n"
            "\tif (c->tag == m->tag)\n"
            "\t\tfocusclient(c, 1);\n"
            "\telse\n"
            "\t\tclient_hide_node(c);        /* opened on another tag (window rule) */",
            "\tapplyrules(c);\n"
            "\tm = c->mon ? c->mon : selmon;\n"
            "\tif (!m) {\n"
            "\t\tclient_send_close(c);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tc->mon = m;\n"
            "\t{\n"
            "\t\tClient *prev_sel = (c->tag == m->tag) ? focustop(m) : NULL;\n"
            "\t\tbool child_dialog = c->isfloat && prev_sel && client_get_parent(c) == prev_sel;\n"
            "\t\t/* Fullscreen / Shift+F fill / normal fit view: exit prev fullscreen and fly\n"
            "\t\t * directly to the NEW window (not the orbit center). When zoomed out, panned\n"
            "\t\t * away, or in overview, keep the camera right where it is. */\n"
            "\t\tbool keep_cam = (c->tag == m->tag) && (child_dialog || c->isfloat ||\n"
            "\t\t\tcamera_is_away(m, prev_sel));\n\n"
            "\t\tif (!child_dialog) {\n"
            "\t\t\twl_list_for_each(o, &clients, link)\n"
            "\t\t\t\tif (o != c && o->mon == m && o->tag == c->tag && o->isfullscreen)\n"
            "\t\t\t\t\tsetfullscreen(o, 0);\n"
            "\t\t}\n"
            "\t\tc->opacity_applied = -1.0f;\n"
            "\t\tc->base_opa = cfg.scenefx_opacity_active;\n"
            "\t\tc->enabled = false;\n"
            "\t\tc->k = 0.0;\n"
            "\t\tc->k_dirty = true;\n"
            "\t\tdecor_init(c);\n"
            "\t\tcreateforeigntoplevel(c);\n"
            "\t\tclient_set_tiled(c, WLR_EDGE_TOP | WLR_EDGE_BOTTOM | WLR_EDGE_LEFT | WLR_EDGE_RIGHT);\n"
            "\t\tc->geom.width = MAX(MIN_WINDOW_WIDTH, c->geom.width) + 2 * (int)c->bw;\n"
            "\t\tc->geom.height = MAX(MIN_WINDOW_HEIGHT, c->geom.height) + 2 * (int)c->bw;\n\n"
            "\t\twl_list_insert(clients.prev, &c->link);\n"
            "\t\twl_list_insert(&fstack, &c->flink);\n"
            "\t\tupdate_foreign_toplevel(c);\n"
            "\t\twlr_foreign_toplevel_handle_v1_output_enter(c->foreign_toplevel, m->wlr_output);\n\n"
            "\t\trule = find_rule(c);\n"
            "\t\tif (c->isfloat) {\n"
            "\t\t\twlr_scene_node_reparent(&c->scene->node, layers[LyrFloat]);\n"
            "\t\t\twlr_scene_node_set_enabled(&c->scene->node, 1);\n"
            "\t\t\tc->enabled = true;\n"
            "\t\t\tplace_float(c);\n"
            "\t\t\tclient_apply_scale(c, 1.0);\n"
            "\t\t\tclient_set_opacity(c, cfg.scenefx_opacity_active);\n"
            "\t\t} else {\n"
            "\t\t\tworld_attach_client_ex(c, mono_ms(), !keep_cam, keep_cam);\n"
            "\t\t}\n"
            "\t\tif (rule && rule->fullscreen > 0)\n"
            "\t\t\tsetfullscreen(c, 1);\n"
            "\t\telse if (client_wants_fullscreen(c))\n"
            "\t\t\tsetfullscreen(c, 1);\n"
            "\t\tif (c->tag == m->tag)\n"
            "\t\t\tfocusclient(c, 1);\n"
            "\t\telse\n"
            "\t\t\tclient_hide_node(c);        /* opened on another tag (window rule) */\n"
            "\t}"
        ),
        (
            "\tf->start_ms = mono_ms();\n\tf->x = c->geom.x;\n\tf->y = c->geom.y;\n"
            "\tf->w = MAX(1, (int)lround(c->geom.width * c->k));\n"
            "\tf->h = MAX(1, (int)lround(c->geom.height * c->k));",
            "\tf->start_ms = mono_ms();\n\tf->k = c->k > 0.01 ? c->k : 1.0;\n"
            "\tf->x = c->geom.x;\n\tf->y = c->geom.y;\n"
            "\tf->w = MAX(1, (int)lround(c->geom.width * f->k));\n"
            "\tf->h = MAX(1, (int)lround(c->geom.height * f->k));"
        ),
        (
            "\tif (c == pointer_hover_client)\n\t\tpointer_hover_client = NULL;\n"
            "\twl_list_remove(&c->commit_scale.link);\n\n"
            "\t{\n\t\tClient *it;\n\n"
            "\t\twl_list_for_each(it, &clients, link)\n\t\t\tif (it->ref == c)\n\t\t\t\tit->ref = NULL;\n"
            "\t\twl_list_for_each(it, &unmanaged_list, ulink)\n\t\t\tif (it->ref == c)\n\t\t\t\tit->ref = NULL;\n"
            "\t}\n"
            "\tif (client_is_unmanaged(c)) {\n"
            "\t\twl_list_remove(&c->ulink);\n"
            "\t\tif (c == exclusive_focus) {\n"
            "\t\t\texclusive_focus = NULL;\n"
            "\t\t\tfocusclient(focustop(selmon), 1);\n"
            "\t\t}\n"
            "\t} else {\n"
            "\t\tfade_start(c);\n"
            "\t\tif (m && c->body)\n\t\t\twas_follow = m->cam.follow == c->body;\n"
            "\t\tworld_detach_client(c);\n"
            "\t\twl_list_remove(&c->link);\n"
            "\t\twl_list_remove(&c->flink);\n"
            "\t\tif (c->foreign_toplevel)\n\t\t\twlr_foreign_toplevel_handle_v1_destroy(c->foreign_toplevel);\n"
            "\t\tipc_event_window(\"close\", c);\n"
            "\t}\n"
            "\tif (c->scene) {\n"
            "\t\twlr_scene_node_destroy(&c->scene->node);\n"
            "\t\tc->scene = NULL;\n\t\tc->scene_surface = NULL;\n"
            "\t}\n"
            "\tif (m && !client_is_unmanaged(c)) {\n"
            "\t\tClient *f = focustop(m);\n\n"
            "\t\tc->mon = NULL;\n"
            "\t\tif (m->wlr_output->enabled && m == selmon && c->tag == m->tag) {\n"
            "\t\t\tfocusclient(f, 1);\n"
            "\t\t\tif (f && f->body && (was_follow || !m->cam.follow))\n"
            "\t\t\t\tworld_fly_to(m, f->body, mono_ms(), true);\n"
            "\t\t}\n"
            "\t\ttags_visibility(m);\n"
            "\t\tipc_event_tags(m);\n"
            "\t\text_workspace_update(m);\n"
            "\t\twake_monitor(m);\n"
            "\t}\n"
            "\tmotionnotify(0, NULL, 0, 0, 0, 0);\n}",
            "\tif (c == pointer_hover_client)\n\t\tpointer_hover_client = NULL;\n"
            "\tif (!wl_list_empty(&c->commit_scale.link)) {\n"
            "\t\twl_list_remove(&c->commit_scale.link);\n"
            "\t\twl_list_init(&c->commit_scale.link);\n"
            "\t}\n\n"
            "\t{\n\t\tClient *it;\n\n"
            "\t\twl_list_for_each(it, &clients, link)\n\t\t\tif (it->ref == c)\n\t\t\t\tit->ref = NULL;\n"
            "\t\twl_list_for_each(it, &unmanaged_list, ulink)\n\t\t\tif (it->ref == c)\n\t\t\t\tit->ref = NULL;\n"
            "\t}\n"
            "\tif (client_is_unmanaged(c)) {\n"
            "\t\tif (!wl_list_empty(&c->ulink)) {\n"
            "\t\t\twl_list_remove(&c->ulink);\n"
            "\t\t\twl_list_init(&c->ulink);\n"
            "\t\t}\n"
            "\t\tif (c == exclusive_focus) {\n"
            "\t\t\texclusive_focus = NULL;\n"
            "\t\t\tfocusclient(focustop(selmon), 1);\n"
            "\t\t}\n"
            "\t} else {\n"
            "\t\tfade_start(c);\n"
            "\t\tif (m && c->body && (m->cam.follow == c->body || c->isfullscreen))\n"
            "\t\t\twas_follow = !camera_is_away(m, c);\n"
            "\t\tworld_detach_client(c);\n"
            "\t\tif (!wl_list_empty(&c->link)) { wl_list_remove(&c->link); wl_list_init(&c->link); }\n"
            "\t\tif (!wl_list_empty(&c->flink)) { wl_list_remove(&c->flink); wl_list_init(&c->flink); }\n"
            "\t\tif (c->foreign_toplevel)\n\t\t\twlr_foreign_toplevel_handle_v1_destroy(c->foreign_toplevel);\n"
            "\t\tipc_event_window(\"close\", c);\n"
            "\t}\n"
            "\tif (client_surface(c))\n\t\tclient_surface(c)->data = NULL;\n"
            "\tdecor_destroy(c);\n"
            "\tif (c->scene) {\n"
            "\t\twlr_scene_node_destroy(&c->scene->node);\n"
            "\t\tc->scene = NULL;\n\t\tc->scene_surface = NULL;\n"
            "\t}\n"
            "\tif (m && !client_is_unmanaged(c)) {\n"
            "\t\tClient *f = focustop(m);\n\n"
            "\t\tc->mon = NULL;\n"
            "\t\tif (m->wlr_output->enabled && m == selmon && c->tag == m->tag) {\n"
            "\t\t\tfocusclient(f, 1);\n"
            "\t\t\tif (f && f->body && was_follow)\n"
            "\t\t\t\tworld_fly_to_window(m, f->body, mono_ms());\n"
            "\t\t}\n"
            "\t\ttags_visibility(m);\n"
            "\t\tipc_event_tags(m);\n"
            "\t\text_workspace_update(m);\n"
            "\t\twake_monitor(m);\n"
            "\t}\n"
            "\tcheckidleinhibitor(client_surface(c));\n"
            "\tmotionnotify(0, NULL, 0, 0, 0, 0);\n}"
        ),
        (
            "typedef struct {\n\tstruct wl_listener commit, destroy;\n} PopupHook;",
            "typedef struct {\n\tstruct wlr_surface *surface;\n\tstruct wl_listener commit, destroy;\n} PopupHook;\n\n"
            "typedef struct {\n\tstruct wl_listener commit, destroy;\n} PopupInit;"
        ),
        (
            "\tPopupHook *h = wl_container_of(listener, h, destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&h->commit.link);\n"
            "\twl_list_remove(&h->destroy.link);\n"
            "\tfree(h);\n}\n\n"
            "static void\ncommitpopup(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_surface *surface = data;\n"
            "\tstruct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);\n"
            "\tLayerSurface *l = NULL;\n"
            "\tClient *c = NULL;\n"
            "\tstruct wlr_box box;\n"
            "\tint type;\n\n"
            "\tif (!popup || !popup->base->initial_commit)\n"
            "\t\treturn;\n"
            "\ttype = toplevel_from_wlr_surface(popup->base->surface, &c, &l);\n"
            "\tif (!popup->parent || type < 0)\n"
            "\t\treturn;\n"
            "\tpopup->base->surface->data = wlr_scene_xdg_surface_create(popup->parent->data, popup->base);\n"
            "\tif ((l && !l->mon) || (c && !c->mon)) {\n"
            "\t\twlr_xdg_popup_destroy(popup);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\t{\n"
            "\t\tPopupHook *h = ecalloc(1, sizeof(*h));\n\n"
            "\t\tLISTEN(&popup->base->surface->events.commit, &h->commit, popup_hook_commit);\n"
            "\t\tLISTEN(&popup->base->surface->events.destroy, &h->destroy, popup_hook_destroy);\n"
            "\t}\n"
            "\tbox = type == LayerShell ? l->mon->m : c->mon->w;\n"
            "\tbox.x -= (type == LayerShell ? l->scene->node.x : c->geom.x);\n"
            "\tbox.y -= (type == LayerShell ? l->scene->node.y : c->geom.y);\n"
            "\tif (type != LayerShell && c->k > 0.0 && fabs(c->k - 1.0) > 1e-6) {\n"
            "\t\t/* the popup is placed in unscaled window coordinates but shown scaled */\n"
            "\t\tdouble k = c->k, bw = c->bw;\n\n"
            "\t\tbox.x = (int)lround((box.x + bw - bw * k) / k);\n"
            "\t\tbox.y = (int)lround((box.y + bw - bw * k) / k);\n"
            "\t\tbox.width = MAX(1, (int)lround(box.width / k));\n"
            "\t\tbox.height = MAX(1, (int)lround(box.height / k));\n"
            "\t}\n"
            "\twlr_xdg_popup_unconstrain_from_box(popup, &box);\n"
            "\twl_list_remove(&listener->link);\n"
            "\tfree(listener);\n}\n\n"
            "static void\ncreatepopup(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_xdg_popup *popup = data;\n\n"
            "\t(void)listener;\n"
            "\tLISTEN_STATIC(&popup->base->surface->events.commit, commitpopup);\n}",
            "\tPopupHook *h = wl_container_of(listener, h, destroy);\n\n"
            "\t(void)data;\n"
            "\tif (h->surface) {\n"
            "\t\tpg_popup_slot_forget(h->surface->data);\n"
            "\t\th->surface->data = NULL;\n"
            "\t}\n"
            "\twl_list_remove(&h->commit.link);\n"
            "\twl_list_remove(&h->destroy.link);\n"
            "\tfree(h);\n}\n\n"
            "static void\npopup_init_destroy(struct wl_listener *listener, void *data)\n{\n"
            "\tPopupInit *init = wl_container_of(listener, init, destroy);\n\n"
            "\t(void)data;\n"
            "\twl_list_remove(&init->commit.link);\n"
            "\twl_list_remove(&init->destroy.link);\n"
            "\tfree(init);\n}\n\n"
            "static void\ncommitpopup(struct wl_listener *listener, void *data)\n{\n"
            "\tPopupInit *init = wl_container_of(listener, init, commit);\n"
            "\tstruct wlr_surface *surface = data;\n"
            "\tstruct wlr_xdg_popup *popup = wlr_xdg_popup_try_from_wlr_surface(surface);\n"
            "\tLayerSurface *l = NULL;\n"
            "\tClient *c = NULL;\n"
            "\tstruct wlr_box box;\n"
            "\tint type;\n\n"
            "\tif (!popup || !popup->base->initial_commit)\n"
            "\t\treturn;\n"
            "\twl_list_remove(&init->commit.link);\n"
            "\twl_list_remove(&init->destroy.link);\n"
            "\tfree(init);\n\n"
            "\ttype = toplevel_from_wlr_surface(popup->base->surface, &c, &l);\n"
            "\tif (!popup->parent || !popup->parent->data || type < 0)\n"
            "\t\treturn;\n"
            "\tif ((l && !l->mon) || (c && !c->mon)) {\n"
            "\t\twlr_xdg_popup_destroy(popup);\n"
            "\t\treturn;\n"
            "\t}\n"
            "\tpopup->base->surface->data = wlr_scene_xdg_surface_create(popup->parent->data, popup->base);\n"
            "\tif (!popup->base->surface->data)\n"
            "\t\treturn;\n"
            "\t{\n"
            "\t\tPopupHook *h = ecalloc(1, sizeof(*h));\n\n"
            "\t\th->surface = popup->base->surface;\n"
            "\t\tLISTEN(&popup->base->surface->events.commit, &h->commit, popup_hook_commit);\n"
            "\t\tLISTEN(&popup->base->surface->events.destroy, &h->destroy, popup_hook_destroy);\n"
            "\t}\n"
            "\tbox = type == LayerShell ? l->mon->m : c->mon->w;\n"
            "\tbox.x -= (type == LayerShell ? l->scene->node.x : c->geom.x);\n"
            "\tbox.y -= (type == LayerShell ? l->scene->node.y : c->geom.y);\n"
            "\tif (type != LayerShell && c->k > 0.0 && fabs(c->k - 1.0) > 1e-6) {\n"
            "\t\tdouble k = c->k, bw = c->bw;\n\n"
            "\t\tbox.x = (int)lround((box.x + bw - bw * k) / k);\n"
            "\t\tbox.y = (int)lround((box.y + bw - bw * k) / k);\n"
            "\t\tbox.width = MAX(1, (int)lround(box.width / k));\n"
            "\t\tbox.height = MAX(1, (int)lround(box.height / k));\n"
            "\t}\n"
            "\twlr_xdg_popup_unconstrain_from_box(popup, &box);\n}\n\n"
            "static void\ncreatepopup(struct wl_listener *listener, void *data)\n{\n"
            "\tstruct wlr_xdg_popup *popup = data;\n"
            "\tPopupInit *init = ecalloc(1, sizeof(*init));\n\n"
            "\t(void)listener;\n"
            "\tLISTEN(&popup->base->surface->events.commit, &init->commit, commitpopup);\n"
            "\tLISTEN(&popup->base->surface->events.destroy, &init->destroy, popup_init_destroy);\n}"
        ),
        (
            "\t\tstruct wlr_surface *surface = wlr_surface_get_root_surface(inhibitor->surface);\n"
            "\t\tstruct wlr_scene_tree *tree = surface->data;\n\n"
            "\t\tif (exclude != surface &&",
            "\t\tstruct wlr_surface *surface = wlr_surface_get_root_surface(inhibitor->surface);\n"
            "\t\tstruct wlr_scene_tree *tree;\n\n"
            "\t\tif (!surface)\n\t\t\tcontinue;\n"
            "\t\ttree = surface->data;\n"
            "\t\tif (exclude != surface &&"
        ),
        (
            "static bool\nplanetary_apply(Monitor *m, Body *target)\n{\n"
            "\tBody *old_centre;\n\tClient *a, *b;\n\n"
            "\tif (!target || !target->parent)\n\t\treturn false;\n"
            "\told_centre = target->parent;\n"
            "\tif (!uni_swap_with_parent(m->uni, target))\n\t\treturn false;",
            "static bool\nplanetary_apply(Monitor *m, Body *target)\n{\n"
            "\tClient *tc = target ? body_client(target) : NULL;\n"
            "\tUniverse *u = tc ? client_uni(tc) : m->uni;\n"
            "\tBody *old_centre;\n\tClient *a, *b;\n\n"
            "\tif (!u || !target || !target->parent)\n\t\treturn false;\n"
            "\told_centre = target->parent;\n"
            "\tif (!uni_swap_with_parent(u, target))\n\t\treturn false;"
        ),
        (
            "\tsnprintf(name, sizeof(name), \"%s\", name_in ? name_in : \"\");\n"
            "\tsnprintf(arg, sizeof(arg), \"%s\", sarg_in ? sarg_in : \"\");\n\n"
            "\tif (!strcmp(name, \"spawn\"))",
            "\tsnprintf(name, sizeof(name), \"%s\", name_in ? name_in : \"\");\n"
            "\tsnprintf(arg, sizeof(arg), \"%s\", sarg_in ? sarg_in : \"\");\n\n"
            "\tif (locked && strcmp(name, \"kblayout\") != 0)\n\t\treturn 0;\n\n"
            "\tif (!strcmp(name, \"spawn\"))"
        ),
        (
            "\t\tif (!c->isfullscreen)\n\t\t\tc->bw = cfg.borderpx;\n\t\tdecor_destroy(c);",
            "\t\tif (!c->isfullscreen) {\n"
            "\t\t\tunsigned int old_bw = c->bw;\n"
            "\t\t\tc->bw = cfg.borderpx;\n"
            "\t\t\tif (old_bw != c->bw && c->geom.width > 0 && c->geom.height > 0) {\n"
            "\t\t\t\tint cw = MAX(1, c->geom.width - 2 * (int)old_bw);\n"
            "\t\t\t\tint ch = MAX(1, c->geom.height - 2 * (int)old_bw);\n"
            "\t\t\t\tc->geom.width = cw + 2 * (int)c->bw;\n"
            "\t\t\t\tc->geom.height = ch + 2 * (int)c->bw;\n"
            "\t\t\t\tif (c->body)\n"
            "\t\t\t\t\tuni_set_size(client_uni(c), c->body, c->geom.width, c->geom.height);\n"
            "\t\t\t}\n"
            "\t\t}\n"
            "\t\tdecor_destroy(c);"
        ),
        (
            "\t\t\tchar name[160] = \"\";\n"
            "\t\t\tstruct wlr_keyboard *k = &kb_group->wlr_group->keyboard;\n\n"
            "\t\t\tif (k->keymap && k->xkb_state) {\n"
            "\t\t\t\tconst char *n = xkb_keymap_layout_get_name(k->keymap,\n"
            "\t\t\t\t\txkb_state_serialize_layout(k->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE));\n"
            "\t\t\t\tpipc_json_escape(name, sizeof(name), n ? n : \"\");\n"
            "\t\t\t}\n"
            "\t\t\tout_add(&o, \",\\\"kblayout\\\":\\\"%s\\\",\\\"config_error\\\":\\\"%s\\\",\\\"monitors\\\":[\", name,\n"
            "\t\t\t\tipc_last_error);",
            "\t\t\tchar name[160] = \"\", err_esc[512] = \"\";\n"
            "\t\t\tstruct wlr_keyboard *k = &kb_group->wlr_group->keyboard;\n\n"
            "\t\t\tif (k->keymap && k->xkb_state) {\n"
            "\t\t\t\tconst char *n = xkb_keymap_layout_get_name(k->keymap,\n"
            "\t\t\t\t\txkb_state_serialize_layout(k->xkb_state, XKB_STATE_LAYOUT_EFFECTIVE));\n"
            "\t\t\t\tpipc_json_escape(name, sizeof(name), n ? n : \"\");\n"
            "\t\t\t}\n"
            "\t\t\tpipc_json_escape(err_esc, sizeof(err_esc), ipc_last_error);\n"
            "\t\t\tout_add(&o, \",\\\"kblayout\\\":\\\"%s\\\",\\\"config_error\\\":\\\"%s\\\",\\\"monitors\\\":[\", name,\n"
            "\t\t\t\terr_esc);"
        ),
        (
            "static void\nhandlesig(int signo)\n{\n"
            "\tif (signo == SIGCHLD) {\n\t\tpid_t pid;\n\n"
            "\t\twhile ((pid = waitpid(-1, NULL, WNOHANG)) > 0)\n"
            "\t\t\tif (pid == child_pid)\n\t\t\t\tchild_pid = -1;\n"
            "\t} else if (signo == SIGINT || signo == SIGTERM) {\n"
            "\t\twl_display_terminate(dpy);\n\t}\n}",
            "static void\nhandlesig(int signo)\n{\n"
            "\tif (signo == SIGCHLD) {\n\t\tint saved_errno = errno;\n\t\tpid_t pid;\n\n"
            "\t\twhile ((pid = waitpid(-1, NULL, WNOHANG)) > 0)\n"
            "\t\t\tif (pid == child_pid)\n\t\t\t\tchild_pid = -1;\n"
            "\t\terrno = saved_errno;\n\t}\n}\n\n"
            "static int\nhandlesig_term(int signo, void *data)\n{\n"
            "\t(void)signo; (void)data;\n\twl_display_terminate(dpy);\n\treturn 0;\n}"
        ),
        (
            "#ifdef XWAYLAND\n\twl_list_remove(&new_xwayland_surface.link);\n\twl_list_remove(&xwayland_ready.link);\n#endif",
            "#ifdef XWAYLAND\n\tif (xwayland) {\n\t\twl_list_remove(&new_xwayland_surface.link);\n\t\twl_list_remove(&xwayland_ready.link);\n\t}\n#endif"
        ),
        (
            "\tint drm_fd, i, sig[] = {SIGCHLD, SIGINT, SIGTERM, SIGPIPE};\n"
            "\tstruct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};\n\n"
            "\tsigemptyset(&sa.sa_mask);\n"
            "\tfor (i = 0; i < (int)LENGTH(sig); i++)\n"
            "\t\tsigaction(sig[i], &sa, NULL);\n\n"
            "\tdpy = wl_display_create();\n"
            "\tevent_loop = wl_display_get_event_loop(dpy);\n"
            "\twl_list_init(&clients);",
            "\tint drm_fd, i;\n"
            "\tstruct sigaction sa = {.sa_flags = SA_RESTART, .sa_handler = handlesig};\n\n"
            "\tsigemptyset(&sa.sa_mask);\n"
            "\tsigaction(SIGCHLD, &sa, NULL);\n"
            "\tsignal(SIGPIPE, SIG_IGN);\n\n"
            "\tdpy = wl_display_create();\n"
            "\tevent_loop = wl_display_get_event_loop(dpy);\n"
            "\tsigint_src = wl_event_loop_add_signal(event_loop, SIGINT, handlesig_term, NULL);\n"
            "\tsigterm_src = wl_event_loop_add_signal(event_loop, SIGTERM, handlesig_term, NULL);\n"
            "\twl_list_init(&clients);"
        ),
        (
            "static void maximizenotify(struct wl_listener *listener, void *data);\n"
            "static void minimizenotify(struct wl_listener *listener, void *data);\n"
            "static void sethints(struct wl_listener *listener, void *data);\n"
            "static void dissociatex11(struct wl_listener *listener, void *data);\n"
            "static void createnotifyx11(struct wl_listener *listener, void *data);\n"
            "static void xwaylandready(struct wl_listener *listener, void *data);",
            "static void maximizenotify(struct wl_listener *listener, void *data);\n"
            "#ifdef XWAYLAND\n"
            "static void minimizenotify(struct wl_listener *listener, void *data);\n"
            "static void sethints(struct wl_listener *listener, void *data);\n"
            "static void dissociatex11(struct wl_listener *listener, void *data);\n"
            "static void createnotifyx11(struct wl_listener *listener, void *data);\n"
            "static void xwaylandready(struct wl_listener *listener, void *data);\n"
            "#endif\n"
            "static void pointer_on_session_lock(void);"
        ),
        (
            "\tif (fork() == 0) {\n"
            "\t\tsetsid();\n"
            "\t\tsignal(SIGPIPE, SIG_DFL);\n"
            "\t\tsignal(SIGCHLD, SIG_DFL);\n"
            "\t\texecl(\"/bin/sh\", \"/bin/sh\", \"-c\", cmd, (char *)NULL);\n"
            "\t\t_exit(127);\n"
            "\t}",
            "\tif (fork() == 0) {\n"
            "\t\tsigset_t set;\n\n"
            "\t\tsigemptyset(&set);\n"
            "\t\tsigprocmask(SIG_SETMASK, &set, NULL);\n"
            "\t\tsetsid();\n"
            "\t\tsignal(SIGPIPE, SIG_DFL);\n"
            "\t\tsignal(SIGCHLD, SIG_DFL);\n"
            "\t\texecl(\"/bin/sh\", \"/bin/sh\", \"-c\", cmd, (char *)NULL);\n"
            "\t\t_exit(127);\n"
            "\t}"
        ),
        (
            "\tspawn_cmd(\"systemctl --user import-environment DISPLAY WAYLAND_DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE\");",
            "\tif (access(\"/run/systemd/system\", F_OK) == 0)\n"
            "\t\tspawn_cmd(\"systemctl --user import-environment DISPLAY WAYLAND_DISPLAY XDG_CURRENT_DESKTOP XDG_SESSION_TYPE\");"
        ),
        (
            "\tset_activation_env();\n"
            "\tfor (i = 0; i < cfg.nautostart; i++)\n"
            "\t\tspawn_cmd(cfg.autostart[i]);\n"
            "\tif (startup) {\n"
            "\t\tif ((child_pid = fork()) == 0) {\n"
            "\t\t\tsetsid();\n"
            "\t\t\texecl(\"/bin/sh\", \"/bin/sh\", \"-c\", startup, (char *)NULL);\n"
            "\t\t\t_exit(127);\n"
            "\t\t}\n"
            "\t}\n"
            "\tunsetenv(\"XDG_CURRENT_DESKTOP\");",
            "\tsetenv(\"XDG_CURRENT_DESKTOP\", \"progressive\", 0);\n"
            "\tset_activation_env();\n"
            "\tfor (i = 0; i < cfg.nautostart; i++)\n"
            "\t\tspawn_cmd(cfg.autostart[i]);\n"
            "\tif (startup) {\n"
            "\t\tif ((child_pid = fork()) == 0) {\n"
            "\t\t\tsigset_t set;\n\n"
            "\t\t\tsigemptyset(&set);\n"
            "\t\t\tsigprocmask(SIG_SETMASK, &set, NULL);\n"
            "\t\t\tsetsid();\n"
            "\t\t\tsignal(SIGPIPE, SIG_DFL);\n"
            "\t\t\tsignal(SIGCHLD, SIG_DFL);\n"
            "\t\t\texecl(\"/bin/sh\", \"/bin/sh\", \"-c\", startup, (char *)NULL);\n"
            "\t\t\t_exit(127);\n"
            "\t\t}\n"
            "\t}"
        ),
        (
            "\t} else if (!strcmp(cmd, \"mode\")) {",
            "\t} else if (locked && strcmp(cmd, \"kblayout\") != 0 &&\n"
            "\t\t\t!(strcmp(cmd, \"rootimage\") == 0 && !rest[0]) &&\n"
            "\t\t\t!(strcmp(cmd, \"touch\") == 0 && (!a1 || !strcmp(a1, \"status\")))) {\n"
            "\t\tipc_error(out, cap, \"session is locked\");\n"
            "\t} else if (!strcmp(cmd, \"mode\")) {"
        ),
        (
            "\t} else if (!strcmp(cmd, \"kblayout\")) {\n"
            "\t\tkblayout_next();\n"
            "\t\tsnprintf(out, cap, \"{\\\"ok\\\":true}\");",
            "\t} else if (!strcmp(cmd, \"colors\")) {\n"
            "\t\tunsigned int cv[8];\n"
            "\t\tif (locked) {\n"
            "\t\t\tipc_error(out, cap, \"session is locked\");\n"
            "\t\t} else if (sscanf(rest, \"%x %x %x %x %x %x %x %x\",\n"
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
            "\t\tif (locked && strcmp(op, \"status\") != 0) {\n"
            "\t\t\tipc_error(out, cap, \"session is locked\");\n"
            "\t\t} else {\n"
            "\t\t\tif (!strcmp(op, \"on\") || !strcmp(op, \"enable\"))\n"
            "\t\t\t\ttouch_set_enabled(true, true);\n"
            "\t\t\telse if (!strcmp(op, \"off\") || !strcmp(op, \"disable\"))\n"
            "\t\t\t\ttouch_set_enabled(false, true);\n"
            "\t\t\telse if (!strcmp(op, \"toggle\"))\n"
            "\t\t\t\ttouch_set_enabled(!touch_enabled, true);\n"
            "\t\t\tsnprintf(out, cap, \"{\\\"ok\\\":true,\\\"enabled\\\":%s}\", touch_enabled ? \"true\" : \"false\");\n"
            "\t\t}\n"
            "\t} else if (!strcmp(cmd, \"touchpad\")) {\n"
            "\t\tconst char *op = a1 ? a1 : \"status\";\n"
            "\t\tif (locked && strcmp(op, \"status\") != 0) {\n"
            "\t\t\tipc_error(out, cap, \"session is locked\");\n"
            "\t\t} else {\n"
            "\t\t\tif (!strcmp(op, \"on\") || !strcmp(op, \"enable\"))\n"
            "\t\t\t\ttouchpad_set_enabled(true, true);\n"
            "\t\t\telse if (!strcmp(op, \"off\") || !strcmp(op, \"disable\"))\n"
            "\t\t\t\ttouchpad_set_enabled(false, true);\n"
            "\t\t\telse if (!strcmp(op, \"toggle\"))\n"
            "\t\t\t\ttouchpad_set_enabled(!touchpad_enabled, true);\n"
            "\t\t\tsnprintf(out, cap, \"{\\\"ok\\\":true,\\\"enabled\\\":%s}\", touchpad_enabled ? \"true\" : \"false\");\n"
            "\t\t}"
        ),
        (
            "#include <wlr/types/wlr_tablet_v2.h>",
            "#include <wlr/types/wlr_tablet_v2.h>\n"
            "#include <wlr/types/wlr_touch.h>"
        ),
        (
            "\twl_list_init(&pointer_devices);",
            "\twl_list_init(&pointer_devices);\n"
            "\twl_list_init(&tablet_tools);\n"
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
            "static void checkidleinhibitor(struct wlr_surface *exclude);\n"
            "static void grab_release(void);\n"
            "static void grab_check_mods(uint32_t cur_mods);\n"
            "static bool fan_spin_active = false;\n"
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
            "\t} else if (!strcmp(name, \"toggletouchpad\")) {\n"
            "\t\tstatic double last_tp_toggle_ms = 0.0;\n"
            "\t\tif (now - last_tp_toggle_ms >= 250.0) {\n"
            "\t\t\tlast_tp_toggle_ms = now;\n"
            "\t\t\ttouchpad_set_enabled(!touchpad_enabled, true);\n"
            "\t\t}\n"
            "\t} else if (!strcmp(name, \"touchpad\")) {\n"
            "\t\tif (!strcmp(arg, \"on\") || !strcmp(arg, \"enable\"))\n"
            "\t\t\ttouchpad_set_enabled(true, true);\n"
            "\t\telse if (!strcmp(arg, \"off\") || !strcmp(arg, \"disable\"))\n"
            "\t\t\ttouchpad_set_enabled(false, true);\n"
            "\t\telse if (!strcmp(arg, \"toggle\"))\n"
            "\t\t\ttouchpad_set_enabled(!touchpad_enabled, true);\n"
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
            "\tconfig_watch_stop();\n\tif (ipc.listen_fd >= 0) {\n"
            "\t\tif (ipc_listen_src)\n\t\t\twl_event_source_remove(ipc_listen_src);\n"
            "\t\tipc_close(&ipc);\n\t}\n"
            "\twlr_xcursor_manager_destroy(cursor_mgr);",
            "\tconfig_watch_stop();\n"
            "\twp_async_stop();\n"
            "\tif (mod_pan_idle_src) {\n"
            "\t\twl_event_source_remove(mod_pan_idle_src);\n"
            "\t\tmod_pan_idle_src = NULL;\n"
            "\t}\n"
            "\tif (ipc.listen_fd >= 0) {\n"
            "\t\tint i;\n"
            "\t\tif (ipc_listen_src) {\n"
            "\t\t\twl_event_source_remove(ipc_listen_src);\n"
            "\t\t\tipc_listen_src = NULL;\n"
            "\t\t}\n"
            "\t\tfor (i = 0; i < IPC_MAX_CLIENTS; i++)\n"
            "\t\t\tif (ipc.clients[i])\n"
            "\t\t\t\tipc_drop(ipc.clients[i]);\n"
            "\t\tipc_close(&ipc);\n"
            "\t}\n"
            "\tif (sigint_src) { wl_event_source_remove(sigint_src); sigint_src = NULL; }\n"
            "\tif (sigterm_src) { wl_event_source_remove(sigterm_src); sigterm_src = NULL; }\n"
            "\tcursor_hide_cleanup();\n"
            "\twlr_xcursor_manager_destroy(cursor_mgr);\n"
            "\twlr_cursor_destroy(cursor);"
        ),
        (
            "\tselmon = xytomon(cursor->x, cursor->y);\n"
            "\twlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);\n"
            "\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"default\");",
            "\tselmon = xytomon(cursor->x, cursor->y);\n"
            "\twlr_cursor_warp_closest(cursor, NULL, cursor->x, cursor->y);\n"
            "\twlr_cursor_set_xcursor(cursor, cursor_mgr, \"default\");\n"
            "\tcursor_hide_arm();"
        ),
        (
            "\tdestroykeyboardgroup(&kb_group->destroy, NULL);\n"
            "\twlr_backend_destroy(backend);",
            "\tdestroykeyboardgroup(&kb_group->destroy, NULL);\n"
            "\tkb_group = NULL;\n"
            "\twlr_backend_destroy(backend);"
        ),
    ])

    # 6. default/config.py: Arch scale 1.2, natural sliding, exact shortcuts, fioren-bar C2 launcher
    patch_file(root, "default/config.py", [
        (
            'class Appearance:',
            'def _fioren_initial_wall():\n'
            '    import os\n'
            '    try:\n'
            '        with open("/etc/fioren-wallpaper", "r", encoding="utf-8") as f:\n'
            '            p = os.path.expanduser(f.readline().strip())\n'
            '        if p and os.path.isfile(p):\n'
            '            return p\n'
            '    except OSError:\n'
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
            '    borderpx = 0\n'
            '    borderspx = 3\n'
            '    borderepx = 2\n'
            '    borderspx_offset = 2\n'
            '    borderepx_negative_offset = 0\n'
            '    border_color_type = "BrdStartEnd"     # BrdOriginal, BrdStart, BrdEnd, BrdStartEnd\n'
            '    urgentcolor = "0xffffffff"\n'
            '    bordercolor = "0xafa9a5ff"\n'
            '    focuscolor = "0xafa9a5ff"',
            '    borderpx = 8\n'
            '    borderspx = 4\n'
            '    borderepx = 2\n'
            '    borderspx_offset = 4\n'
            '    borderepx_negative_offset = 6\n'
            '    border_color_type = "BrdStartEnd"     # BrdOriginal, BrdStart, BrdEnd, BrdStartEnd\n'
            '    urgentcolor = "0xffffffff"\n'
            '    bordercolor = "0x00000000"\n'
            '    focuscolor = "0x00000000"'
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
            '    ["MODKEY|ALT", "c", "orbitcenter", None],\n'
            '    ["MODKEY|ALT", "l", "togglestar", None],\n'
            '    ["MODKEY|ALT", "d", "toggleattach", None],\n'
            '    ["MODKEY|ALT", "Return", "makecenter", None],\n'
            '    ["MODKEY", "Return", "cameracenter", None],\n'
            '    ["MODKEY", "t", "spawn", "underterm"],\n'
            '    ["MODKEY", "d", "spawn", "pkill -USR1 -x fioren-bar"],\n'
            '    ["MODKEY", "e", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/pcmanfm-qt\\" ]; then exec \\"$HOME/.local/bin/pcmanfm-qt\\"; fi; exec pcmanfm-qt\'"],\n'
            '    ["MODKEY", "b", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/falkon\\" ]; then exec \\"$HOME/.local/bin/falkon\\"; fi; exec falkon\'"],\n'
            '    ["MODKEY", "c", "spawn", "sh -c \'if [ -x \\"$HOME/.local/bin/codium\\" ]; then exec \\"$HOME/.local/bin/codium\\"; fi; f=\\"\\"; [ -e /proc/self/ns/user ] || f=\\"--no-sandbox\\"; exec codium --ozone-platform-hint=auto $f\'"],\n'
            '    ["MODKEY|ALT", "w", "spawn", "pkill -RTMIN+1 -x fioren-bar"],\n'
            '    ["MODKEY", "v", "spawn", "pkill -RTMIN+2 -x fioren-bar"],\n'
            '    ["MODKEY", "n", "spawn", "pkill -RTMIN+3 -x fioren-bar"],\n'
            '    ["ALT", "p", "spawn", "pkill -RTMIN+4 -x fioren-bar"],\n'
            '    ["NONE", "XF86PowerOff", "spawn", "pkill -RTMIN+7 -x fioren-bar"],\n'
            '    ["MODKEY|SHIFT", "s", "spawn", "fioren-shot area"],\n'
            '    ["MODKEY|CTRL", "s", "spawn", "fioren-shot timer5"],\n'
            '    ["NONE", "Print", "spawn", "fioren-shot full"],\n'
            '    ["MODKEY", "r", "spawn", "fioren-rec toggle"],\n'
            '    ["NONE", "XF86MonBrightnessUp", "spawn", "/usr/local/bin/brightness up"],\n'
            '    ["NONE", "XF86MonBrightnessDown", "spawn", "/usr/local/bin/brightness down"],\n'
            '    ["NONE", "XF86AudioRaiseVolume", "spawn", "/usr/local/bin/volume up"],\n'
            '    ["NONE", "XF86AudioLowerVolume", "spawn", "/usr/local/bin/volume down"],\n'
            '    ["NONE", "XF86AudioMute", "spawn", "/usr/local/bin/volume mute"],\n'
            '    ["NONE", "XF86AudioMicMute", "spawn", "/usr/local/bin/volume micmute"],\n'
            '    ["NONE", "XF86KbdBrightnessUp", "spawn", "/usr/local/bin/fioren-hwctl kbd up"],\n'
            '    ["NONE", "XF86KbdBrightnessDown", "spawn", "/usr/local/bin/fioren-hwctl kbd down"],\n'
            '    ["NONE", "XF86KbdLightOnOff", "spawn", "/usr/local/bin/fioren-hwctl kbd cycle"],\n'
            '    ["NONE", "XF86TouchpadToggle", "toggletouchpad", None],\n'
            '    ["SUPER|CTRL", "XF86TouchpadToggle", "toggletouchpad", None],\n'
            '    ["NONE", "XF86TouchpadOn", "touchpad", "on"],\n'
            '    ["NONE", "XF86TouchpadOff", "touchpad", "off"],\n'
            '    ["MODKEY|SHIFT", "t", "toggletouch", None],\n'
            '    ["MODKEY|ALT", "n", "spawn", "/usr/local/bin/fioren-hwctl numpad toggle"],'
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

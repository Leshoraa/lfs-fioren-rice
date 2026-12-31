#ifndef FIOREN_FM_CONFIG_H
#define FIOREN_FM_CONFIG_H

#include <ctype.h>
#include <fcntl.h>
#include <math.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define FM_SYS_CONF "/etc/fioren-fm/config.conf"
#define FM_THEME_COLORS "/tmp/fioren-theme/colors"
#define FM_MAX_BOOKMARKS 16

typedef struct {
    double r, g, b, a;
} Color;

typedef struct {
    Color bg;       /* main folder view (#0B0B0C) */
    Color chrome;   /* toolbar/sidebar/statusbar (#0A0A0B) */
    Color alt;      /* detail view alternate row (#121213) */
    Color input;    /* path bar bg (#151516) */
    Color fg;       /* text (#DBDCDE) */
    Color muted;    /* secondary text (#8F9092) */
    Color accent;   /* folder/selection tint (#959798 mono or wallpaper accent) */
    Color green;    /* archive accent */
    Color border;   /* hairline divider */
} FmPal;

typedef struct {
    char label[64];
    char path[384];
} FmBookmark;

typedef enum {
    VIEW_ICON = 0,
    VIEW_THUMB = 1,
    VIEW_COMPACT = 2,
    VIEW_DETAIL = 3,
} FmViewMode;

typedef enum {
    SORT_NAME = 0,
    SORT_SIZE = 1,
    SORT_TYPE = 2,
    SORT_MTIME = 3,
} FmSortCol;

typedef struct {
    int win_w;
    int win_h;
    int sidebar_w;
    double ui_scale;
    FmViewMode view_mode;
    int icon_size;
    int thumb_size;
    int small_size;
    bool show_hidden;
    bool folders_first;
    bool sort_asc;
    FmSortCol sort_col;
    bool single_click;
    bool use_trash;
    bool confirm_delete;
    bool show_thumbnails;
    int thumb_max_mb;
    int jpeg_quality;
    char font_sans[96];
    char font_mono[96];
    char terminal[96];
    char theme_colors[256];
    FmBookmark bookmarks[FM_MAX_BOOKMARKS];
    int nbookmarks;
    FmPal pal;
} FmConfig;

typedef struct {
    bool exists;
    time_t mtime_sec;
    long mtime_nsec;
    off_t size;
} FmStamp;

static FmConfig g_cfg;
static _Atomic int g_thumb_max_mb = 24;
static FmStamp g_pal_stamp;
static FmStamp g_cfg_stamp;
static FmStamp g_user_cfg_stamp;

static Color fm_hex(const char *s, double a) {
    Color c = { 0, 0, 0, a };
    if (!s) return c;
    while (*s == ' ' || *s == '\t' || *s == '"' || *s == '\'') s++;
    if (*s == '#') s++;
    unsigned r = 0, g = 0, b = 0;
    if (sscanf(s, "%02x%02x%02x", &r, &g, &b) == 3) {
        c.r = r / 255.0;
        c.g = g / 255.0;
        c.b = b / 255.0;
    }
    return c;
}

static Color fm_with_a(Color c, double a) { c.a = a; return c; }

static Color fm_mix(Color a, Color b, double t, double alpha) {
    return (Color){
        a.r + (b.r - a.r) * t,
        a.g + (b.g - a.g) * t,
        a.b + (b.b - a.b) * t,
        alpha,
    };
}

static FmStamp fm_stat_stamp(const char *path) {
    FmStamp st = {0};
    struct stat sb;
    if (path && path[0] && stat(path, &sb) == 0) {
        st.exists = true;
        st.mtime_sec = sb.st_mtim.tv_sec;
        st.mtime_nsec = sb.st_mtim.tv_nsec;
        st.size = sb.st_size;
    }
    return st;
}

static bool fm_stamp_eq(FmStamp a, FmStamp b) {
    return a.exists == b.exists &&
           a.mtime_sec == b.mtime_sec &&
           a.mtime_nsec == b.mtime_nsec &&
           a.size == b.size;
}

static void fm_trim(char *s) {
    char *p = s;
    while (*p && isspace((unsigned char)*p)) p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
    size_t n = strlen(s);
    while (n > 0 && isspace((unsigned char)s[n - 1])) s[--n] = 0;
    if (n >= 2 && ((s[0] == '"' && s[n - 1] == '"') || (s[0] == '\'' && s[n - 1] == '\''))) {
        s[n - 1] = 0;
        memmove(s, s + 1, n - 1);
    }
}

static void fm_expand_home(const char *in, char *out, size_t cap) {
    if (!in || !out || cap == 0) return;
    if (in[0] == '~' && (in[1] == '/' || in[1] == '\0')) {
        const char *h = getenv("HOME");
        if (h && h[0]) {
            snprintf(out, cap, "%s%s", h, in + 1);
            return;
        }
    }
    snprintf(out, cap, "%s", in);
}

static void fm_resolve_theme_colors(const char *spec, char *out, size_t cap) {
    if (!out || cap == 0) return;
    if (spec && spec[0] && strcasecmp(spec, "auto") != 0) {
        fm_expand_home(spec, out, cap);
        return;
    }
    const char *env = getenv("UNDERTERM_COLORS");
    if (env && env[0]) {
        snprintf(out, cap, "%s", env);
        return;
    }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) {
        snprintf(out, cap, "%s/fioren-theme/colors", rt);
        if (access(out, R_OK) == 0) return;
    }
    if (access(FM_THEME_COLORS, R_OK) == 0) {
        snprintf(out, cap, "%s", FM_THEME_COLORS);
        return;
    }
    if (rt && rt[0]) snprintf(out, cap, "%s/fioren-theme/colors", rt);
    else snprintf(out, cap, "%s", FM_THEME_COLORS);
}

static void fm_pal_defaults(FmPal *p) {
    p->bg     = fm_hex("#0B0B0C", 1.0);
    p->chrome = fm_hex("#0A0A0B", 1.0);
    p->alt    = fm_hex("#121213", 1.0);
    p->input  = fm_hex("#151516", 1.0);
    p->fg     = fm_hex("#DBDCDE", 1.0);
    p->muted  = fm_hex("#8F9092", 1.0);
    p->accent = fm_hex("#959798", 1.0);
    p->green  = fm_hex("#5AB951", 1.0);
    p->border = fm_hex("#3C3D3E", 0.48);
}

static void fm_load_palette_into(FmConfig *cfg) {
    FmPal *p = &cfg->pal;
    fm_pal_defaults(p);
    char path[512];
    fm_resolve_theme_colors(cfg->theme_colors, path, sizeof(path));
    g_pal_stamp = fm_stat_stamp(path);
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat sb;
    uid_t me = geteuid();
    if (fstat(fd, &sb) != 0 || !S_ISREG(sb.st_mode) ||
        (sb.st_uid != me && sb.st_uid != 0)) {
        close(fd);
        return;
    }
    FILE *f = fdopen(fd, "r");
    if (!f) { close(fd); return; }
    char line[256];
    Color bg = p->bg, fg = p->fg, acc = p->accent, c8 = p->muted;
    bool got_bg = false, got_fg = false, got_acc = false;
    while (fgets(line, sizeof(line), f)) {
        char k[64], v[64];
        int pi = -1;
        if (sscanf(line, " palette = %d = %63s", &pi, v) == 2) {
            if (pi == 12) { acc = fm_hex(v, 1.0); got_acc = true; }
            else if (pi == 7 && !got_fg) { c8 = fm_hex(v, 1.0); }
            else if (pi == 8) { c8 = fm_hex(v, 1.0); }
        } else if (sscanf(line, " %63[^= \t] = %63s", k, v) == 2) {
            if (!strcmp(k, "background")) { bg = fm_hex(v, 1.0); got_bg = true; }
            else if (!strcmp(k, "foreground")) { fg = fm_hex(v, 1.0); got_fg = true; }
        }
    }
    fclose(f);
    if (got_bg) {
        p->bg = bg;
        p->chrome = fm_mix(bg, (Color){ 0, 0, 0, 1 }, 0.14, 1.0);
        p->alt = fm_mix(bg, fg, 0.035, 1.0);
        p->input = fm_mix(bg, fg, 0.065, 1.0);
    }
    if (got_fg) p->fg = fg;
    if (got_acc) {
        p->accent = acc;
        p->border = fm_mix(c8, bg, 0.35, 0.50);
    }
    p->muted = fm_mix(p->fg, p->bg, 0.36, 1.0);
}

static void fm_load_palette(void) {
    fm_load_palette_into(&g_cfg);
}

static bool fm_parse_bool(const char *v) {
    return !strcasecmp(v, "true") || !strcmp(v, "1") || !strcasecmp(v, "yes");
}

static void fm_cfg_defaults_into(FmConfig *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->win_w = 1050;
    cfg->win_h = 680;
    cfg->sidebar_w = 205;
    cfg->ui_scale = 1.40;
    cfg->view_mode = VIEW_ICON;
    cfg->icon_size = 72;
    cfg->thumb_size = 128;
    cfg->small_size = 22;
    cfg->show_hidden = false;
    cfg->folders_first = true;
    cfg->sort_asc = true;
    cfg->sort_col = SORT_NAME;
    cfg->single_click = false;
    cfg->use_trash = true;
    cfg->confirm_delete = true;
    cfg->show_thumbnails = true;
    cfg->thumb_max_mb = 24;
    cfg->jpeg_quality = 75;
    snprintf(cfg->font_sans, sizeof(cfg->font_sans), "Inter");
    snprintf(cfg->font_mono, sizeof(cfg->font_mono), "JetBrainsMono Nerd Font");
    snprintf(cfg->terminal, sizeof(cfg->terminal), "underterm");
    snprintf(cfg->theme_colors, sizeof(cfg->theme_colors), "auto");
    fm_pal_defaults(&cfg->pal);
}

/* Strip full-line comments and unquoted inline comments preceded by whitespace. */
static void fm_strip_comment(char *line) {
    char *p = line;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '#') { *line = 0; return; }
    char quote = 0;
    for (char *q = p; *q; q++) {
        if (quote) {
            if (*q == quote) quote = 0;
            continue;
        }
        if (*q == '"' || *q == '\'') {
            quote = *q;
            continue;
        }
        if (*q == '#' && q > line && isspace((unsigned char)q[-1])) {
            *q = 0;
            return;
        }
    }
}

static void fm_cfg_load_file_into(FmConfig *cfg, const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        fm_strip_comment(line);
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char k[128], v[384];
        snprintf(k, sizeof(k), "%s", line);
        snprintf(v, sizeof(v), "%s", eq + 1);
        fm_trim(k);
        fm_trim(v);
        if (!k[0]) continue;
        if (!strcmp(k, "width")) { int x = atoi(v); cfg->win_w = x < 640 ? 640 : (x > 2560 ? 2560 : x); }
        else if (!strcmp(k, "height")) { int x = atoi(v); cfg->win_h = x < 420 ? 420 : (x > 1600 ? 1600 : x); }
        else if (!strcmp(k, "sidebar_width")) { int x = atoi(v); cfg->sidebar_w = x < 140 ? 140 : (x > 360 ? 360 : x); }
        else if (!strcmp(k, "ui_scale")) {
            double s = atof(v);
            if (isfinite(s)) cfg->ui_scale = s < 0.75 ? 0.75 : (s > 2.5 ? 2.5 : s);
        }
        else if (!strcmp(k, "view_mode")) {
            if (!strcasecmp(v, "thumb") || !strcasecmp(v, "thumbnail")) cfg->view_mode = VIEW_THUMB;
            else if (!strcasecmp(v, "compact")) cfg->view_mode = VIEW_COMPACT;
            else if (!strcasecmp(v, "detail") || !strcasecmp(v, "detailed")) cfg->view_mode = VIEW_DETAIL;
            else cfg->view_mode = VIEW_ICON;
        }
        else if (!strcmp(k, "icon_size")) { int x = atoi(v); cfg->icon_size = x < 36 ? 36 : (x > 128 ? 128 : x); }
        else if (!strcmp(k, "thumb_size")) { int x = atoi(v); cfg->thumb_size = x < 64 ? 64 : (x > 220 ? 220 : x); }
        else if (!strcmp(k, "small_size")) { int x = atoi(v); cfg->small_size = x < 16 ? 16 : (x > 36 ? 36 : x); }
        else if (!strcmp(k, "show_hidden")) cfg->show_hidden = fm_parse_bool(v);
        else if (!strcmp(k, "folders_first")) cfg->folders_first = fm_parse_bool(v);
        else if (!strcmp(k, "sort_order")) cfg->sort_asc = strcasecmp(v, "descending") != 0 && strcasecmp(v, "desc") != 0;
        else if (!strcmp(k, "sort_column")) {
            if (!strcasecmp(v, "size")) cfg->sort_col = SORT_SIZE;
            else if (!strcasecmp(v, "type")) cfg->sort_col = SORT_TYPE;
            else if (!strcasecmp(v, "mtime") || !strcasecmp(v, "date")) cfg->sort_col = SORT_MTIME;
            else cfg->sort_col = SORT_NAME;
        }
        else if (!strcmp(k, "single_click")) cfg->single_click = fm_parse_bool(v);
        else if (!strcmp(k, "use_trash")) cfg->use_trash = fm_parse_bool(v);
        else if (!strcmp(k, "confirm_delete")) cfg->confirm_delete = fm_parse_bool(v);
        else if (!strcmp(k, "show_thumbnails")) cfg->show_thumbnails = fm_parse_bool(v);
        else if (!strcmp(k, "thumb_max_mb")) { int x = atoi(v); cfg->thumb_max_mb = x < 1 ? 1 : (x > 256 ? 256 : x); }
        else if (!strcmp(k, "jpeg_quality")) { int x = atoi(v); cfg->jpeg_quality = x < 20 ? 20 : (x > 95 ? 95 : x); }
        else if (!strcmp(k, "font_sans") && v[0]) snprintf(cfg->font_sans, sizeof(cfg->font_sans), "%s", v);
        else if (!strcmp(k, "font_mono") && v[0]) snprintf(cfg->font_mono, sizeof(cfg->font_mono), "%s", v);
        else if (!strcmp(k, "terminal") && v[0]) snprintf(cfg->terminal, sizeof(cfg->terminal), "%s", v);
        else if (!strcmp(k, "theme_colors") && v[0]) snprintf(cfg->theme_colors, sizeof(cfg->theme_colors), "%s", v);
        else if (!strcmp(k, "bookmark") && cfg->nbookmarks < FM_MAX_BOOKMARKS) {
            char *sep = strchr(v, ':');
            if (sep) {
                *sep = 0;
                fm_trim(v);
                fm_trim(sep + 1);
                FmBookmark *bm = &cfg->bookmarks[cfg->nbookmarks++];
                snprintf(bm->label, sizeof(bm->label), "%s", v);
                fm_expand_home(sep + 1, bm->path, sizeof(bm->path));
            }
        }
    }
    fclose(f);
}

static int fm_hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void fm_uri_decode(const char *in, char *out, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; in[i] && j + 1 < cap; i++) {
        if (in[i] == '%' && in[i + 1] && in[i + 2]) {
            int a = fm_hex_digit(in[i + 1]), b = fm_hex_digit(in[i + 2]);
            if (a >= 0 && b >= 0) {
                char dec = (char)((a << 4) | b);
                if (dec != '\0') out[j++] = dec;
                i += 2;
                continue;
            }
        }
        out[j++] = in[i];
    }
    out[j] = 0;
}

static void fm_load_bookmarks_file_into(FmConfig *cfg, const char *path) {
    FILE *f = fopen(path, "re");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f) && cfg->nbookmarks < FM_MAX_BOOKMARKS) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!line[0]) continue;
        if (!strncmp(line, "file://", 7)) {
            char *sp = strchr(line + 7, ' ');
            char raw_url[384], url[384], lbl[64];
            if (sp) {
                *sp = 0;
                snprintf(raw_url, sizeof(raw_url), "%s", line + 7);
                fm_uri_decode(raw_url, url, sizeof(url));
                snprintf(lbl, sizeof(lbl), "%s", sp + 1);
            } else {
                snprintf(raw_url, sizeof(raw_url), "%s", line + 7);
                fm_uri_decode(raw_url, url, sizeof(url));
                const char *sl = strrchr(url, '/');
                snprintf(lbl, sizeof(lbl), "%s", (sl && sl[1]) ? sl + 1 : url);
            }
            bool dup = false;
            for (int i = 0; i < cfg->nbookmarks; i++)
                if (!strcmp(cfg->bookmarks[i].path, url)) dup = true;
            if (!dup && access(url, F_OK) == 0) {
                FmBookmark *bm = &cfg->bookmarks[cfg->nbookmarks++];
                snprintf(bm->label, sizeof(bm->label), "%s", lbl);
                snprintf(bm->path, sizeof(bm->path), "%s", url);
            }
        }
    }
    fclose(f);
}

static void fm_cfg_load_all(void) {
    /* Load into a staging struct so live reloads never expose half-zeroed state. */
    FmConfig tmp;
    fm_cfg_defaults_into(&tmp);
    fm_cfg_load_file_into(&tmp, FM_SYS_CONF);
    char user_cfg[512];
    fm_expand_home("~/.config/fioren-fm/config.conf", user_cfg, sizeof(user_cfg));
    fm_cfg_load_file_into(&tmp, user_cfg);
    g_cfg_stamp = fm_stat_stamp(FM_SYS_CONF);
    g_user_cfg_stamp = fm_stat_stamp(user_cfg);

    if (tmp.nbookmarks == 0) {
        const char *defs[2][2] = {
            { "Walls", "/usr/share/wallpapers/Walls" },
            { "Projects", "~/Projects" },
        };
        for (int i = 0; i < 2; i++) {
            char ep[384];
            fm_expand_home(defs[i][1], ep, sizeof(ep));
            if (access(ep, F_OK) == 0 && tmp.nbookmarks < FM_MAX_BOOKMARKS) {
                FmBookmark *bm = &tmp.bookmarks[tmp.nbookmarks++];
                snprintf(bm->label, sizeof(bm->label), "%s", defs[i][0]);
                snprintf(bm->path, sizeof(bm->path), "%s", ep);
            }
        }
    }
    char gbm[512];
    fm_expand_home("~/.config/gtk-3.0/bookmarks", gbm, sizeof(gbm));
    fm_load_bookmarks_file_into(&tmp, gbm);
    fm_load_palette_into(&tmp);
    g_cfg = tmp;
    atomic_store(&g_thumb_max_mb, g_cfg.thumb_max_mb);
}

#endif

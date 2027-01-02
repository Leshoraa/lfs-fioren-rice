#ifndef FIOREN_PALETTE_H
#define FIOREN_PALETTE_H

#include <sys/stat.h>

typedef struct {
    char wp_path[384];
    CfgStamp cfg_stamp;
    CfgStamp wp_stamp;
    bool valid;
} PalWatchState;

static PalWatchState g_pal_watch = {0};

typedef struct {
    uint8_t r, g, b;
} PalRGB;

static double pal_clamp(double v, double lo, double hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

static double pal_lin_chan(double c) {
    return c <= 0.03928 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

static double pal_luminance(PalRGB c) {
    return 0.2126 * pal_lin_chan(c.r / 255.0)
         + 0.7152 * pal_lin_chan(c.g / 255.0)
         + 0.0722 * pal_lin_chan(c.b / 255.0);
}

static double pal_contrast(PalRGB a, PalRGB b) {
    double la = pal_luminance(a), lb = pal_luminance(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

static void pal_rgb_to_hsl(PalRGB c, double *h, double *s, double *l) {
    double r = c.r / 255.0, g = c.g / 255.0, b = c.b / 255.0;
    double mx = fmax(r, fmax(g, b)), mn = fmin(r, fmin(g, b));
    double d = mx - mn;
    *l = (mx + mn) * 0.5;
    if (d < 1e-6) {
        *h = 0.0;
        *s = 0.0;
        return;
    }
    *s = *l > 0.5 ? d / (2.0 - mx - mn) : d / (mx + mn);
    if (mx == r) *h = fmod((g - b) / d + 6.0, 6.0);
    else if (mx == g) *h = (b - r) / d + 2.0;
    else *h = (r - g) / d + 4.0;
    *h *= 60.0;
}

static double pal_hue_to_rgb(double p, double q, double t) {
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static PalRGB pal_hsl_to_rgb(double h, double s, double l) {
    h = fmod(h, 360.0);
    if (h < 0.0) h += 360.0;
    s = pal_clamp(s, 0.0, 1.0);
    l = pal_clamp(l, 0.0, 1.0);
    double r, g, b;
    if (s < 1e-6) {
        r = g = b = l;
    } else {
        double q = l < 0.5 ? l * (1.0 + s) : l + s - l * s;
        double p = 2.0 * l - q;
        double hn = h / 360.0;
        r = pal_hue_to_rgb(p, q, hn + 1.0 / 3.0);
        g = pal_hue_to_rgb(p, q, hn);
        b = pal_hue_to_rgb(p, q, hn - 1.0 / 3.0);
    }
    return (PalRGB){
        (uint8_t)lround(pal_clamp(r, 0.0, 1.0) * 255.0),
        (uint8_t)lround(pal_clamp(g, 0.0, 1.0) * 255.0),
        (uint8_t)lround(pal_clamp(b, 0.0, 1.0) * 255.0),
    };
}

static PalRGB pal_ensure_contrast(double h, double s, double l, PalRGB bg, double min_ratio) {
    PalRGB c = pal_hsl_to_rgb(h, s, l);
    for (int i = 0; i < 24 && pal_contrast(c, bg) < min_ratio && l < 0.96; i++) {
        l += 0.02;
        c = pal_hsl_to_rgb(h, s, l);
    }
    return c;
}

static double pal_pull_hue(double base_h, double target_h, double amount) {
    double diff = target_h - base_h;
    while (diff > 180.0) diff -= 360.0;
    while (diff < -180.0) diff += 360.0;
    double out = fmod(base_h + diff * amount, 360.0);
    return out < 0.0 ? out + 360.0 : out;
}

static double pal_hue_dist(double a, double b) {
    double d = fabs(a - b);
    return d > 180.0 ? 360.0 - d : d;
}

static Color pal_to_color(PalRGB c) {
    return (Color){ c.r / 255.0, c.g / 255.0, c.b / 255.0, 1.0 };
}

static void pal_ensure_parent_dir(const char *path) {
    char dir[512];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    if (!slash || slash == dir) return;
    *slash = 0;
    mkdir(dir, 0700);
}

static void pal_write_atomic(const char *path, const char *content) {
    if (!path || !path[0] || !content) return;
    pal_ensure_parent_dir(path);
    char tmp[560];
    snprintf(tmp, sizeof(tmp), "%.512s.tmp.%ld", path, (long)getpid());
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp);
        return;
    }
    bool ok = (fputs(content, f) != EOF && fflush(f) == 0 && !ferror(f));
    if (fclose(f) != 0) ok = false;
    if (ok) {
        if (rename(tmp, path) != 0) unlink(tmp);
    } else {
        unlink(tmp);
    }
}

/* Advance past whitespace and JSONC comments (// ... and / * ... * /). */
static const char *pal_jsonc_skip_ws(const char *p) {
    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
        } else if (p[0] == '/' && p[1] == '/') {
            p += 2;
            while (*p && *p != '\n') p++;
        } else if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) p++;
            if (*p) p += 2;
        } else {
            break;
        }
    }
    return p;
}

static char *pal_json_replace_object(const char *src, const char *key, const char *new_obj) {
    if (!src || !key || !new_obj) return NULL;
    size_t klen = strlen(key);
    const char *p = src;
    const char *open_b = NULL;

    /* Locate `"key" : {` while skipping JSON strings and JSONC comments so
     * commented-out settings or keys inside string values are never corrupted. */
    while (*p) {
        p = pal_jsonc_skip_ws(p);
        if (!*p) break;
        if (*p == '"') {
            const char *ks = p + 1;
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && p[1]) p += 2;
                else p++;
            }
            if (*p != '"') return NULL;
            const char *ke = p;
            p++;
            const char *after = pal_jsonc_skip_ws(p);
            if (*after == ':' && (size_t)(ke - ks) == klen && memcmp(ks, key, klen) == 0) {
                const char *val = pal_jsonc_skip_ws(after + 1);
                if (*val == '{') {
                    open_b = val;
                    break;
                }
            }
        } else {
            p++;
        }
    }
    if (!open_b) return NULL;

    int depth = 0;
    bool in_str = false;
    bool esc = false;
    const char *close_b = NULL;
    for (p = open_b; *p; p++) {
        if (in_str) {
            if (esc) { esc = false; }
            else if (*p == '\\') { esc = true; }
            else if (*p == '"') { in_str = false; }
        } else if (p[0] == '/' && p[1] == '/') {
            p++;
            while (p[1] && p[1] != '\n') p++;
        } else if (p[0] == '/' && p[1] == '*') {
            p += 2;
            while (*p && !(p[0] == '*' && p[1] == '/')) p++;
            if (!*p) return NULL;
            p++; /* loop increments past '/' */
        } else {
            if (*p == '"') { in_str = true; }
            else if (*p == '{') { depth++; }
            else if (*p == '}') {
                depth--;
                if (depth == 0) { close_b = p; break; }
            }
        }
    }
    if (!close_b) return NULL;

    size_t pre_len = (size_t)(open_b - src);
    size_t mid_len = strlen(new_obj);
    size_t post_len = strlen(close_b + 1);
    char *out = malloc(pre_len + mid_len + post_len + 1);
    if (!out) return NULL;
    memcpy(out, src, pre_len);
    memcpy(out + pre_len, new_obj, mid_len);
    memcpy(out + pre_len + mid_len, close_b + 1, post_len + 1);
    return out;
}

static void pal_sync_vscodium(PalRGB bg, PalRGB fg, PalRGB accent, const PalRGB ansi[16]) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/.config/VSCodium/User/settings.json", home);
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 || st.st_size > 262144)
        return;

    FILE *f = fopen(path, "rb");
    if (!f) return;
    size_t sz = (size_t)st.st_size;
    char *orig = malloc(sz + 1);
    if (!orig) { fclose(f); return; }
    size_t nr = fread(orig, 1, sz, f);
    fclose(f);
    orig[nr] = 0;

    PalRGB deep = { (uint8_t)(bg.r * 3 / 4), (uint8_t)(bg.g * 3 / 4), (uint8_t)(bg.b * 3 / 4) };
    PalRGB sec = ansi[13];
    char h_deep[10], h_bg[10], h_fg[10], h_acc[10], h_sec[10];
    char h_a1[10], h_a2[10], h_a3[10], h_a4[10], h_a5[10], h_a6[10];
    snprintf(h_deep, sizeof(h_deep), "#%02X%02X%02X", deep.r, deep.g, deep.b);
    snprintf(h_bg,   sizeof(h_bg),   "#%02X%02X%02X", bg.r, bg.g, bg.b);
    snprintf(h_fg,   sizeof(h_fg),   "#%02X%02X%02X", fg.r, fg.g, fg.b);
    snprintf(h_acc,  sizeof(h_acc),  "#%02X%02X%02X", accent.r, accent.g, accent.b);
    snprintf(h_sec,  sizeof(h_sec),  "#%02X%02X%02X", sec.r, sec.g, sec.b);
    snprintf(h_a1,   sizeof(h_a1),   "#%02X%02X%02X", ansi[1].r, ansi[1].g, ansi[1].b);
    snprintf(h_a2,   sizeof(h_a2),   "#%02X%02X%02X", ansi[2].r, ansi[2].g, ansi[2].b);
    snprintf(h_a3,   sizeof(h_a3),   "#%02X%02X%02X", ansi[3].r, ansi[3].g, ansi[3].b);
    snprintf(h_a4,   sizeof(h_a4),   "#%02X%02X%02X", ansi[4].r, ansi[4].g, ansi[4].b);
    snprintf(h_a5,   sizeof(h_a5),   "#%02X%02X%02X", ansi[5].r, ansi[5].g, ansi[5].b);
    snprintf(h_a6,   sizeof(h_a6),   "#%02X%02X%02X", ansi[6].r, ansi[6].g, ansi[6].b);

    char wb[4096];
    snprintf(wb, sizeof(wb),
        "{\n"
        "        \"focusBorder\": \"#00000000\",\n"
        "        \"sash.hoverBorder\": \"%s\",\n"
        "        \"progressBar.background\": \"%s\",\n"
        "        \"badge.background\": \"%s\",\n"
        "        \"badge.foreground\": \"%s\",\n"
        "        \"inputOption.activeBorder\": \"%s\",\n"
        "        \"inputOption.activeBackground\": \"%s33\",\n"
        "        \"inputOption.activeForeground\": \"%s\",\n"
        "        \"list.focusOutline\": \"#00000000\",\n"
        "        \"list.activeSelectionBackground\": \"%s30\",\n"
        "        \"list.inactiveSelectionBackground\": \"%s20\",\n"
        "        \"list.hoverBackground\": \"%s18\",\n"
        "        \"list.highlightForeground\": \"%s\",\n"
        "        \"pickerGroup.foreground\": \"%s\",\n"
        "        \"panelTitle.activeBorder\": \"%s\",\n"
        "        \"activityBar.activeBorder\": \"%s\",\n"
        "        \"button.border\": \"#00000000\",\n"
        "        \"editor.selectionBackground\": \"%s80\",\n"
        "        \"editor.selectionHighlightBackground\": \"%s40\",\n"
        "        \"titleBar.activeBackground\": \"%s\",\n"
        "        \"titleBar.activeForeground\": \"%s\",\n"
        "        \"titleBar.inactiveBackground\": \"%s\",\n"
        "        \"titleBar.inactiveForeground\": \"%s\",\n"
        "        \"tab.activeBorderTop\": \"%s\",\n"
        "        \"editorGutter.background\": \"%s\",\n"
        "        \"editor.background\": \"%s\",\n"
        "        \"editor.foreground\": \"%s\",\n"
        "        \"sideBar.background\": \"%s\",\n"
        "        \"sideBar.foreground\": \"%s\",\n"
        "        \"list.activeSelectionForeground\": \"%s\",\n"
        "        \"list.inactiveSelectionForeground\": \"%s\",\n"
        "        \"list.focusForeground\": \"%s\",\n"
        "        \"list.hoverForeground\": \"%s\",\n"
        "        \"activityBar.background\": \"%s\",\n"
        "        \"activityBar.foreground\": \"%s\",\n"
        "        \"statusBar.background\": \"%s\",\n"
        "        \"statusBar.foreground\": \"%s\",\n"
        "        \"terminal.ansiBlack\": \"%s\",\n"
        "        \"terminal.ansiRed\": \"%s\",\n"
        "        \"terminal.ansiGreen\": \"%s\",\n"
        "        \"terminal.ansiYellow\": \"%s\",\n"
        "        \"terminal.ansiBlue\": \"%s\",\n"
        "        \"terminal.ansiMagenta\": \"%s\",\n"
        "        \"terminal.ansiCyan\": \"%s\",\n"
        "        \"terminal.ansiWhite\": \"%s\",\n"
        "        \"editorStickyScroll.background\": \"%s\",\n"
        "        \"editorStickyScrollHover.background\": \"%s\",\n"
        "        \"tab.activeBackground\": \"%s\",\n"
        "        \"tab.inactiveBackground\": \"%s\",\n"
        "        \"tab.activeForeground\": \"%s\",\n"
        "        \"tab.activeUnfocusedForeground\": \"%s\",\n"
        "        \"breadcrumb.foreground\": \"%s\",\n"
        "        \"breadcrumb.focusForeground\": \"%s\",\n"
        "        \"textLink.foreground\": \"%s\",\n"
        "        \"textLink.activeForeground\": \"%s\",\n"
        "        \"button.background\": \"%s\",\n"
        "        \"button.foreground\": \"%s\",\n"
        "        \"button.hoverBackground\": \"%s\",\n"
        "        \"button.secondaryBackground\": \"%s\",\n"
        "        \"button.secondaryForeground\": \"%s\"\n"
        "    }",
        h_acc, h_acc, h_acc, h_deep,
        h_acc, h_acc, h_fg,
        h_acc, h_sec, h_sec, h_acc,
        h_acc, h_acc, h_acc,
        h_sec, h_sec,
        h_deep, h_deep, h_deep, h_deep,
        h_acc, h_deep, h_deep, h_fg,
        h_deep, h_acc, h_acc, h_acc, h_acc, h_acc,
        h_deep, h_acc, h_deep, h_fg,
        h_bg, h_a1, h_a2, h_a3, h_a4, h_a5, h_a6, h_fg,
        h_deep, h_deep, h_deep, h_deep,
        h_acc, h_acc, h_acc, h_fg,
        h_fg, h_acc,
        h_acc, h_deep, h_sec, h_deep, h_fg);

    char tok[3072];
    snprintf(tok, sizeof(tok),
        "{\n"
        "        \"comments\": \"%s\",\n"
        "        \"textMateRules\": [\n"
        "            {\n"
        "                \"scope\": [\n"
        "                    \"keyword.operator\",\n"
        "                    \"keyword.other.directive.using.cs\",\n"
        "                    \"storage\",\n"
        "                    \"constant.language\",\n"
        "                    \"punctuation\",\n"
        "                    \"punctuation.separator\",\n"
        "                    \"punctuation.terminator\",\n"
        "                    \"punctuation.terminator.statement.cs\",\n"
        "                    \"punctuation.parenthesis.open.cs\",\n"
        "                    \"punctuation.parenthesis.close.cs\",\n"
        "                    \"punctuation.curlybrace.open.cs\",\n"
        "                    \"punctuation.curlybrace.close.cs\"\n"
        "                ],\n"
        "                \"settings\": {\n"
        "                    \"foreground\": \"%s\"\n"
        "                }\n"
        "            },\n"
        "            {\n"
        "                \"scope\": [\n"
        "                    \"variable.language\",\n"
        "                    \"variable.language.base.cs\",\n"
        "                    \"variable.language.this.cs\"\n"
        "                ],\n"
        "                \"settings\": {\n"
        "                    \"foreground\": \"%s\"\n"
        "                }\n"
        "            },\n"
        "            {\n"
        "                \"scope\": [\n"
        "                    \"string\",\n"
        "                    \"string.quoted\",\n"
        "                    \"string.quoted.double\",\n"
        "                    \"string.quoted.single\",\n"
        "                    \"string.template\",\n"
        "                    \"constant.numeric\"\n"
        "                ],\n"
        "                \"settings\": {\n"
        "                    \"foreground\": \"%s\"\n"
        "                }\n"
        "            },\n"
        "            {\n"
        "                \"scope\": [\n"
        "                    \"entity.name.class\",\n"
        "                    \"entity.name.namespace\",\n"
        "                    \"support.class\",\n"
        "                    \"support.type\",\n"
        "                    \"entity.name.variable\",\n"
        "                    \"constant.character.escape\",\n"
        "                    \"keyword.operator.expression\",\n"
        "                    \"constant.numeric.decimal.cs\",\n"
        "                    \"entity.other.attribute-name.html\",\n"
        "                    \"keyword.operator.new.js\",\n"
        "                    \"punctuation.definition.template-expression.begin.js\",\n"
        "                    \"string.template.js\",\n"
        "                    \"punctuation.definition.template-expression.end.js\"\n"
        "                ],\n"
        "                \"settings\": {\n"
        "                    \"foreground\": \"%s\"\n"
        "                }\n"
        "            }\n"
        "        ]\n"
        "    }",
        h_sec, h_fg, h_acc, h_acc, h_acc);

    char *step1 = pal_json_replace_object(orig, "workbench.colorCustomizations", wb);
    char *cur = step1 ? step1 : orig;
    char *step2 = pal_json_replace_object(cur, "editor.tokenColorCustomizations", tok);
    char *final_s = step2 ? step2 : cur;

    if (final_s != orig && strcmp(final_s, orig) != 0)
        pal_write_atomic(path, final_s);

    free(step2);
    free(step1);
    free(orig);
}

static PalRGB pal_mix(PalRGB a, PalRGB b, double t) {
    t = pal_clamp(t, 0.0, 1.0);
    return (PalRGB){
        (uint8_t)lround(a.r + (b.r - a.r) * t),
        (uint8_t)lround(a.g + (b.g - a.g) * t),
        (uint8_t)lround(a.b + (b.b - a.b) * t),
    };
}

static void pal_fmt_argb(char out[10], uint8_t a, PalRGB c) {
    snprintf(out, 10, "#%02x%02x%02x%02x", a, c.r, c.g, c.b);
}

/* Keep ~/.config/qt6ct/colors/fioren.conf synced to the wallpaper palette when qt6ct is set up.
 * Never edits qt6ct.conf itself, so selecting another color scheme in qt6ct is preserved. */
static void pal_sync_qt6ct(PalRGB bg, PalRGB fg, PalRGB accent, const PalRGB ansi[16]) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[512], path[576];
    snprintf(dir, sizeof(dir), "%s/.config/qt6ct/colors", home);
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    snprintf(path, sizeof(path), "%s/fioren.conf", dir);

    /* Infuse wallpaper accent into cards, pills, and borders so colored wallpapers
     * visibly harmonize with fioren-bar/progressive while monochrome stays neutral. */
    PalRGB black = { 0x05, 0x05, 0x06 };
    PalRGB win = bg;
    PalRGB base = pal_mix(bg, pal_mix(fg, accent, 0.16), 0.032);
    PalRGB alt = pal_mix(bg, pal_mix(fg, accent, 0.28), 0.065);
    PalRGB btn = pal_mix(bg, accent, 0.14);
    PalRGB tip = pal_mix(bg, accent, 0.12);
    PalRGB mid = pal_mix(bg, accent, 0.24);
    PalRGB midlight = pal_mix(bg, accent, 0.36);
    PalRGB light = pal_mix(bg, accent, 0.50);
    PalRGB dark = pal_mix(bg, black, 0.55);
    PalRGB bright = pal_mix(fg, (PalRGB){ 255, 255, 255 }, 0.45);
    PalRGB fg_inact = pal_mix(fg, bg, 0.18);
    PalRGB fg_dis = pal_mix(fg, bg, 0.50);
    PalRGB acc_inact = pal_mix(accent, bg, 0.42);
    PalRGB acc_dis = pal_mix(accent, bg, 0.62);
    double acc_lum = (0.2126 * accent.r + 0.7152 * accent.g + 0.0722 * accent.b) / 255.0;
    PalRGB hi_txt = (acc_lum > 0.45) ? bg : fg;
    PalRGB link = ansi[12];
    PalRGB vlink = ansi[13];

    char c_fg[10], c_fg_i[10], c_fg_d[10], c_btn[10], c_btn_i[10], c_btn_d[10];
    char c_lt[10], c_ml[10], c_dk[10], c_md[10], c_br[10], c_base[10], c_win[10], c_sh[10];
    char c_acc[10], c_acc_i[10], c_acc_d[10], c_ht[10], c_lnk[10], c_vlk[10];
    char c_alt[10], c_tip[10], c_ph[10], c_ph_i[10], c_ph_d[10];
    pal_fmt_argb(c_fg, 0xff, fg);
    pal_fmt_argb(c_fg_i, 0xff, fg_inact);
    pal_fmt_argb(c_fg_d, 0xff, fg_dis);
    pal_fmt_argb(c_btn, 0xff, btn);
    pal_fmt_argb(c_btn_i, 0xff, pal_mix(bg, accent, 0.09));
    pal_fmt_argb(c_btn_d, 0xff, alt);
    pal_fmt_argb(c_lt, 0xff, light);
    pal_fmt_argb(c_ml, 0xff, midlight);
    pal_fmt_argb(c_dk, 0xff, dark);
    pal_fmt_argb(c_md, 0xff, mid);
    pal_fmt_argb(c_br, 0xff, bright);
    pal_fmt_argb(c_base, 0xff, base);
    pal_fmt_argb(c_win, 0xff, win);
    pal_fmt_argb(c_sh, 0xff, black);
    pal_fmt_argb(c_acc, 0xff, accent);
    pal_fmt_argb(c_acc_i, 0xff, acc_inact);
    pal_fmt_argb(c_acc_d, 0xff, acc_dis);
    pal_fmt_argb(c_ht, 0xff, hi_txt);
    pal_fmt_argb(c_lnk, 0xff, link);
    pal_fmt_argb(c_vlk, 0xff, vlink);
    pal_fmt_argb(c_alt, 0xff, alt);
    pal_fmt_argb(c_tip, 0xff, tip);
    pal_fmt_argb(c_ph, 0x80, fg);
    pal_fmt_argb(c_ph_i, 0x80, fg_inact);
    pal_fmt_argb(c_ph_d, 0x80, fg_dis);

    char buf[1024];
    int n = snprintf(buf, sizeof(buf),
        "[ColorScheme]\n"
        "active_colors=%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s\n"
        "disabled_colors=%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s\n"
        "inactive_colors=%s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s, %s\n",
        c_fg, c_btn, c_lt, c_ml, c_dk, c_md, c_fg, c_br, c_fg, c_base, c_win, c_sh, c_acc, c_ht, c_lnk, c_vlk, c_alt, c_win, c_tip, c_fg, c_ph,
        c_fg_d, c_btn_d, c_lt, c_ml, c_dk, c_md, c_fg_d, c_br, c_fg_d, c_base, c_win, c_sh, c_acc_d, c_fg_d, c_lnk, c_vlk, c_alt, c_win, c_tip, c_fg, c_ph_d,
        c_fg_i, c_btn_i, c_lt, c_ml, c_dk, c_md, c_fg_i, c_br, c_fg_i, c_base, c_win, c_sh, c_acc_i, c_fg, c_lnk, c_vlk, c_alt, c_win, c_tip, c_fg, c_ph_i);
    if (n <= 0 || n >= (int)sizeof(buf)) return;

    /* Avoid redundant disk writes and watcher churn when palette bytes are unchanged. */
    char old[1024];
    size_t old_n = 0;
    int rfd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (rfd >= 0) {
        ssize_t got = read(rfd, old, sizeof(old) - 1);
        close(rfd);
        if (got > 0) { old_n = (size_t)got; old[old_n] = 0; }
    }
    if (old_n == (size_t)n && memcmp(old, buf, (size_t)n) == 0) return;

    pal_write_atomic(path, buf);

    /* Nudge qt6ct's non-recursive QFileSystemWatcher on ~/.config/qt6ct without editing qt6ct.conf. */
    char trig[576];
    snprintf(trig, sizeof(trig), "%s/.config/qt6ct/.fioren-reload", home);
    int tfd = open(trig, O_WRONLY | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (tfd >= 0) {
        close(tfd);
        unlink(trig);
    }
}

typedef struct {
    char root[448];
    char tpl_root[480];
    char stamp_path[480];
    char h_acc[8], h_dark[8], h_glyph[8], h_paper[8];
    char stamp[64];
} PalPapirusJob;

static _Atomic int g_pal_papirus_busy = 0;

static void *pal_sync_papirus_thread(void *arg) {
    PalPapirusJob *j = (PalPapirusJob *)arg;
    static const char *const sizes[] = { "16x16", "22x22", "48x48" };
    char *buf = malloc(32768);
    if (buf) {
        for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
            char sdir[512], ddir[512];
            snprintf(sdir, sizeof(sdir), "%s/%s", j->tpl_root, sizes[si]);
            snprintf(ddir, sizeof(ddir), "%s/%s/places", j->root, sizes[si]);
            DIR *dir = opendir(sdir);
            if (!dir) continue;
            struct dirent *de;
            while ((de = readdir(dir)) != NULL) {
                const char *name = de->d_name;
                size_t nlen = strlen(name);
                if (nlen < 5 || strcmp(name + nlen - 4, ".svg") != 0) continue;
                char spath[768], dpath[768];
                if (snprintf(spath, sizeof(spath), "%s/%s", sdir, name) >= (int)sizeof(spath)) continue;
                if (snprintf(dpath, sizeof(dpath), "%s/%s", ddir, name) >= (int)sizeof(dpath)) continue;
                int fd = open(spath, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
                if (fd < 0) continue;
                ssize_t nr = read(fd, buf, 32767);
                close(fd);
                if (nr <= 0 || nr >= 32767) continue;
                buf[nr] = 0;
                for (ssize_t i = 0; i + 7 <= nr; i++) {
                    if (buf[i] != '#') continue;
                    if (!strncasecmp(buf + i, "#8e8e8e", 7))      { memcpy(buf + i, j->h_acc, 7);   i += 6; }
                    else if (!strncasecmp(buf + i, "#727272", 7)) { memcpy(buf + i, j->h_dark, 7);  i += 6; }
                    else if (!strncasecmp(buf + i, "#323232", 7)) { memcpy(buf + i, j->h_glyph, 7); i += 6; }
                    else if (!strncasecmp(buf + i, "#e4e4e4", 7)) { memcpy(buf + i, j->h_paper, 7); i += 6; }
                }
                pal_write_atomic(dpath, buf);
            }
            closedir(dir);
        }
        pal_write_atomic(j->stamp_path, j->stamp);
        free(buf);
    }
    free(j);
    atomic_store(&g_pal_papirus_busy, 0);
    return NULL;
}

/* Recolor the 155 lightweight SVG templates in ~/.local/share/icons/Papirus-Fioren/.tpl
 * asynchronously so wallpaper switching never blocks the Wayland UI thread. */
static void pal_sync_papirus_fioren(PalRGB bg, PalRGB fg, PalRGB accent) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char root[448], tpl_root[480], stamp_path[480];
    snprintf(root, sizeof(root), "%s/.local/share/icons/Papirus-Fioren", home);
    snprintf(tpl_root, sizeof(tpl_root), "%s/.tpl", root);
    struct stat st;
    if (stat(tpl_root, &st) != 0 || !S_ISDIR(st.st_mode)) return;

    PalRGB black = { 0x05, 0x05, 0x06 };
    PalRGB dark = pal_mix(accent, bg, 0.28);
    PalRGB glyph = pal_mix(bg, fg, 0.08);
    if (pal_contrast(glyph, accent) < 3.6)
        glyph = pal_mix(bg, black, 0.45);
    PalRGB paper = pal_mix(fg, (PalRGB){ 255, 255, 255 }, 0.15);

    char h_acc[8], h_dark[8], h_glyph[8], h_paper[8];
    snprintf(h_acc,   sizeof(h_acc),   "#%02x%02x%02x", accent.r, accent.g, accent.b);
    snprintf(h_dark,  sizeof(h_dark),  "#%02x%02x%02x", dark.r, dark.g, dark.b);
    snprintf(h_glyph, sizeof(h_glyph), "#%02x%02x%02x", glyph.r, glyph.g, glyph.b);
    snprintf(h_paper, sizeof(h_paper), "#%02x%02x%02x", paper.r, paper.g, paper.b);

    char stamp[64];
    int sn = snprintf(stamp, sizeof(stamp), "%s %s %s %s\n", h_acc, h_dark, h_glyph, h_paper);
    if (sn <= 0 || sn >= (int)sizeof(stamp)) return;

    snprintf(stamp_path, sizeof(stamp_path), "%s/.accent", root);
    char old_stamp[64];
    int sfd = open(stamp_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (sfd >= 0) {
        ssize_t got = read(sfd, old_stamp, sizeof(old_stamp) - 1);
        close(sfd);
        if (got == sn && memcmp(old_stamp, stamp, (size_t)sn) == 0) return;
    }

    int expected = 0;
    if (!atomic_compare_exchange_strong(&g_pal_papirus_busy, &expected, 1))
        return;
    PalPapirusJob *j = malloc(sizeof(*j));
    if (!j) { atomic_store(&g_pal_papirus_busy, 0); return; }
    snprintf(j->root, sizeof(j->root), "%s", root);
    snprintf(j->tpl_root, sizeof(j->tpl_root), "%s", tpl_root);
    snprintf(j->stamp_path, sizeof(j->stamp_path), "%s", stamp_path);
    memcpy(j->h_acc, h_acc, sizeof(j->h_acc));
    memcpy(j->h_dark, h_dark, sizeof(j->h_dark));
    memcpy(j->h_glyph, h_glyph, sizeof(j->h_glyph));
    memcpy(j->h_paper, h_paper, sizeof(j->h_paper));
    memcpy(j->stamp, stamp, sizeof(j->stamp));
    pthread_t th;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&th, &attr, pal_sync_papirus_thread, j) != 0) {
        free(j);
        atomic_store(&g_pal_papirus_busy, 0);
    }
    pthread_attr_destroy(&attr);
}

/* Keep ~/.config/falkon/start.html synced to the wallpaper palette when Falkon is set up.
 * Falkon's chrome (tabs, toolbar, address bar, icons) automatically tracks qt6ct + Papirus-Fioren. */
static void pal_sync_falkon(PalRGB bg, PalRGB fg, PalRGB accent) {
    const char *home = getenv("HOME");
    if (!home || !home[0]) return;
    char dir[512], path[576];
    snprintf(dir, sizeof(dir), "%s/.config/falkon", home);
    struct stat st;
    if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) return;
    snprintf(path, sizeof(path), "%s/start.html", dir);

    PalRGB base = pal_mix(bg, pal_mix(fg, accent, 0.16), 0.032);
    PalRGB alt = pal_mix(bg, pal_mix(fg, accent, 0.28), 0.065);
    PalRGB fg_dim = pal_mix(fg, bg, 0.55);

    char html[1536];
    int n = snprintf(html, sizeof(html),
        "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\">"
        "<link rel=\"icon\" href=\"data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 16 16'><circle cx='8' cy='8' r='3' fill='%%23%02x%02x%02x'/></svg>\">"
        "<title>New Tab</title><style>"
        "html,body{margin:0;height:100%%;background:#%02x%02x%02x;color:#%02x%02x%02x;"
        "font-family:\"Adwaita Sans\",sans-serif;display:flex;align-items:center;justify-content:center;}"
        ".wrap{width:min(480px,84vw);text-align:center;margin-top:-6vh;}"
        ".mark{font-family:\"JetBrainsMono Nerd Font\",monospace;font-size:13px;letter-spacing:.28em;"
        "color:#%02x%02x%02x;margin-bottom:22px;text-transform:lowercase;}"
        "input{width:100%%;box-sizing:border-box;padding:12px 16px;border:0;border-radius:4px;"
        "background:#%02x%02x%02x;color:#%02x%02x%02x;font-family:\"Adwaita Sans\",sans-serif;"
        "font-size:14px;outline:none;caret-color:#%02x%02x%02x;}"
        "input::placeholder{color:#%02x%02x%02x;}"
        "input:focus{background:#%02x%02x%02x;}"
        "</style></head><body><div class=\"wrap\">"
        "<div class=\"mark\">fioren</div>"
        "<form action=\"https://www.google.com/search\" method=\"get\">"
        "<input type=\"text\" name=\"q\" placeholder=\"Search Google…\" autocomplete=\"off\" autofocus>"
        "</form></div></body></html>\n",
        accent.r, accent.g, accent.b,
        bg.r, bg.g, bg.b,
        fg.r, fg.g, fg.b,
        accent.r, accent.g, accent.b,
        base.r, base.g, base.b,
        fg.r, fg.g, fg.b,
        accent.r, accent.g, accent.b,
        fg_dim.r, fg_dim.g, fg_dim.b,
        alt.r, alt.g, alt.b);
    if (n <= 0 || n >= (int)sizeof(html)) return;

    char old[1536];
    size_t old_n = 0;
    int rfd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (rfd >= 0) {
        ssize_t got = read(rfd, old, sizeof(old) - 1);
        close(rfd);
        if (got > 0) { old_n = (size_t)got; old[old_n] = 0; }
    }
    if (old_n == (size_t)n && memcmp(old, html, (size_t)n) == 0) return;

    pal_write_atomic(path, html);
}

static void pal_export_files(PalRGB bg, PalRGB fg, PalRGB accent, const PalRGB ansi[16]) {
    pal_sync_vscodium(bg, fg, accent, ansi);
    pal_sync_qt6ct(bg, fg, accent, ansi);
    pal_sync_papirus_fioren(bg, fg, accent);
    pal_sync_falkon(bg, fg, accent);
    char ut_path[384], css_path[384];
    cfg_resolve_theme_export(g_cfg.palette_export_underterm, "colors", ut_path, sizeof(ut_path));
    cfg_resolve_theme_export(g_cfg.palette_export_css, "colors-waybar.css", css_path, sizeof(css_path));
    if (ut_path[0]) {
        char buf[1024];
        int n = snprintf(buf, sizeof(buf),
            "background = #%02x%02x%02x\n"
            "foreground = #%02x%02x%02x\n"
            "cursor-color = #%02x%02x%02x\n"
            "cursor-text = #%02x%02x%02x\n",
            bg.r, bg.g, bg.b,
            fg.r, fg.g, fg.b,
            accent.r, accent.g, accent.b,
            bg.r, bg.g, bg.b);
        for (int i = 0; i < 16 && n > 0 && n < (int)sizeof(buf) - 32; i++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                          "palette = %d=#%02x%02x%02x\n",
                          i, ansi[i].r, ansi[i].g, ansi[i].b);
        }
        pal_write_atomic(ut_path, buf);
    }
    if (css_path[0]) {
        char buf[1024];
        int n = snprintf(buf, sizeof(buf),
            "@define-color foreground #%02x%02x%02x;\n"
            "@define-color background #%02x%02x%02x;\n"
            "@define-color cursor #%02x%02x%02x;\n"
            "@define-color primary #%02x%02x%02x;\n"
            "@define-color secondary #%02x%02x%02x;\n"
            "@define-color yellow #%02x%02x%02x;\n",
            fg.r, fg.g, fg.b,
            bg.r, bg.g, bg.b,
            accent.r, accent.g, accent.b,
            ansi[12].r, ansi[12].g, ansi[12].b,
            ansi[13].r, ansi[13].g, ansi[13].b,
            ansi[11].r, ansi[11].g, ansi[11].b);
        for (int i = 0; i < 16 && n > 0 && n < (int)sizeof(buf) - 40; i++) {
            n += snprintf(buf + n, sizeof(buf) - (size_t)n,
                          "@define-color color%d #%02x%02x%02x;\n",
                          i, ansi[i].r, ansi[i].g, ansi[i].b);
        }
        pal_write_atomic(css_path, buf);
    }
}

/* Salience-weighted dark palette extraction (mirrors wallust resized/salience/dark). */
static bool pal_finish_from_bins(double b_wt[24], double b_sin[24], double b_cos[24],
                                 double b_sat[24], double sat_hist[20], double total_px,
                                 PalRGB *out_bg, PalRGB *out_fg, PalRGB *out_c1,
                                 PalRGB *out_accent, PalRGB *out_sec, PalRGB ansi[16]) {
    const int bins = 24;
    /* Compute 90th-percentile saturation to keep monochrome wallpapers neutral. */
    double acc = 0.0, sat_p90 = 0.0;
    for (int i = 0; i < 20; i++) {
        acc += sat_hist[i];
        if (total_px > 0.0 && acc >= total_px * 0.90) {
            sat_p90 = (i + 0.5) / 20.0;
            break;
        }
    }

    int best1 = -1;
    double best1_w = 0.0;
    for (int i = 0; i < bins; i++) {
        double nb = b_wt[i] + 0.35 * (b_wt[(i + bins - 1) % bins] + b_wt[(i + 1) % bins]);
        if (nb > best1_w) { best1_w = nb; best1 = i; }
    }

    if (sat_p90 < 0.14 || best1 < 0 || best1_w < 0.5) {
        /* Neutral Fioren V2 monochrome dark palette. */
        *out_bg     = (PalRGB){ 0x0B, 0x0B, 0x0C };
        *out_fg     = (PalRGB){ 0xDB, 0xDC, 0xDE };
        *out_c1     = (PalRGB){ 0x8F, 0x90, 0x92 };
        *out_accent = (PalRGB){ 0x95, 0x97, 0x98 };
        *out_sec    = (PalRGB){ 0x8C, 0x8D, 0x8F };
        const PalRGB mono[16] = {
            {0x0B,0x0B,0x0C}, {0x9C,0x86,0x86}, {0x8E,0x9C,0x8F}, {0xA3,0x9C,0x8C},
            {0x7D,0x7F,0x82}, {0x94,0x8F,0x99}, {0x8C,0x8E,0x91}, {0xC5,0xC6,0xC8},
            {0x4E,0x4F,0x52}, {0xB5,0x9C,0x9C}, {0xA2,0xB2,0xA3}, {0xB8,0xB1,0xA0},
            {0x95,0x97,0x98}, {0x8C,0x8D,0x8F}, {0xAE,0xB0,0xB3}, {0xEA,0xEB,0xED},
        };
        memcpy(ansi, mono, sizeof(mono));
        return true;
    }

    double s1 = b_sin[best1] + 0.35 * (b_sin[(best1 + bins - 1) % bins] + b_sin[(best1 + 1) % bins]);
    double c1 = b_cos[best1] + 0.35 * (b_cos[(best1 + bins - 1) % bins] + b_cos[(best1 + 1) % bins]);
    double h1 = atan2(s1, c1) * 180.0 / M_PI;
    if (h1 < 0.0) h1 += 360.0;
    double sat1 = pal_clamp(b_sat[best1] / (b_wt[best1] + 1e-6), 0.18, 0.90) * g_cfg.palette_saturation;

    int best2 = -1;
    double best2_w = 0.0;
    for (int i = 0; i < bins; i++) {
        double hi = (i + 0.5) * (360.0 / bins);
        if (pal_hue_dist(h1, hi) < 42.0) continue;
        double nb = b_wt[i] + 0.30 * (b_wt[(i + bins - 1) % bins] + b_wt[(i + 1) % bins]);
        if (nb > best2_w) { best2_w = nb; best2 = i; }
    }
    double h2 = fmod(h1 + 36.0, 360.0);
    double sat2 = pal_clamp(sat1 * 0.85, 0.22, 0.72);
    if (best2 >= 0 && best2_w >= best1_w * 0.18) {
        h2 = atan2(b_sin[best2], b_cos[best2]) * 180.0 / M_PI;
        if (h2 < 0.0) h2 += 360.0;
        sat2 = pal_clamp(b_sat[best2] / (b_wt[best2] + 1e-6), 0.20, 0.80) * g_cfg.palette_saturation;
    }

    PalRGB bg = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.26, 0.06, 0.20), 0.055);
    PalRGB fg = pal_ensure_contrast(h1, 0.06, 0.87, bg, 10.0);
    PalRGB muted = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.14, 0.05, 0.16), 0.56);
    PalRGB accent = pal_ensure_contrast(h1, pal_clamp(sat1 * 0.88, 0.28, 0.78), 0.65, bg, 4.8);
    PalRGB sec = pal_ensure_contrast(h2, pal_clamp(sat2 * 0.80, 0.24, 0.70), 0.62, bg, 4.5);

    *out_bg = bg;
    *out_fg = fg;
    *out_c1 = muted;
    *out_accent = accent;
    *out_sec = sec;

    /* Harmonized dark ANSI 16-color palette (strong pull keeps terminal & fastfetch clearly synced). */
    const double base_hues[6] = { 6.0, 122.0, 40.0, 212.0, 292.0, 182.0 };
    double sat_a = pal_clamp(0.42 + sat1 * 0.25, 0.36, 0.72);
    ansi[0] = bg;
    for (int i = 0; i < 6; i++) {
        double hh = pal_pull_hue(base_hues[i], h1, 0.42);
        ansi[1 + i] = pal_ensure_contrast(hh, sat_a, 0.60, bg, 4.5);
        ansi[9 + i] = pal_ensure_contrast(hh, pal_clamp(sat_a + 0.08, 0.40, 0.80), 0.72, bg, 5.8);
    }
    ansi[4]  = pal_ensure_contrast(h1, pal_clamp(sat1 * 0.74, 0.26, 0.70), 0.56, bg, 4.3);
    ansi[6]  = pal_ensure_contrast(pal_pull_hue(h2, h1, 0.32), pal_clamp(sat2 * 0.72, 0.24, 0.68), 0.58, bg, 4.4);
    ansi[7]  = pal_ensure_contrast(h1, 0.06, 0.78, bg, 7.5);
    ansi[8]  = pal_hsl_to_rgb(h1, pal_clamp(sat1 * 0.16, 0.05, 0.18), 0.28);
    ansi[12] = accent;
    ansi[13] = sec;
    ansi[14] = pal_ensure_contrast(pal_pull_hue(h2, h1, 0.25), pal_clamp(sat2 * 0.84, 0.28, 0.76), 0.70, bg, 5.5);
    ansi[15] = pal_ensure_contrast(h1, 0.05, 0.92, bg, 12.0);
    return true;
}

static void pal_sample_pixel(PalRGB c, double b_wt[24], double b_sin[24], double b_cos[24],
                             double b_sat[24], double sat_hist[20], double *total_px) {
    const int bins = 24;
    double h, s, l;
    pal_rgb_to_hsl(c, &h, &s, &l);
    *total_px += 1.0;
    int sb = (int)(s * 19.99);
    if (sb >= 0 && sb < 20) sat_hist[sb] += 1.0;
    if (l < 0.07 || l > 0.94 || s < 0.06) return;
    double clarity = 1.0 - fabs(2.0 * l - 1.0);
    double w = pow(s, 1.35) * (0.25 + 0.75 * clarity);
    int bi = (int)(h / (360.0 / bins)) % bins;
    double rad = h * M_PI / 180.0;
    b_wt[bi] += w;
    b_sin[bi] += w * sin(rad);
    b_cos[bi] += w * cos(rad);
    b_sat[bi] += w * s;
}

static bool pal_generate_from_argb32(const uint32_t *px, int iw, int ih,
                                     PalRGB *out_bg, PalRGB *out_fg, PalRGB *out_c1,
                                     PalRGB *out_accent, PalRGB *out_sec, PalRGB ansi[16]) {
    if (!px || iw <= 0 || ih <= 0) return false;
    double b_wt[24] = {0}, b_sin[24] = {0}, b_cos[24] = {0}, b_sat[24] = {0};
    double sat_hist[20] = {0}, total_px = 0.0;
    int gw = iw < 64 ? iw : 64;
    int gh = ih < 64 ? ih : 64;
    for (int gy = 0; gy < gh; gy++) {
        int sy = (int)((long long)gy * ih / gh);
        for (int gx = 0; gx < gw; gx++) {
            int sx = (int)((long long)gx * iw / gw);
            uint32_t v = px[(size_t)sy * (size_t)iw + (size_t)sx];
            PalRGB c = { (uint8_t)((v >> 16) & 0xFFu), (uint8_t)((v >> 8) & 0xFFu), (uint8_t)(v & 0xFFu) };
            pal_sample_pixel(c, b_wt, b_sin, b_cos, b_sat, sat_hist, &total_px);
        }
    }
    return pal_finish_from_bins(b_wt, b_sin, b_cos, b_sat, sat_hist, total_px,
                                out_bg, out_fg, out_c1, out_accent, out_sec, ansi);
}

static bool pal_generate_from_image(const char *path, PalRGB *out_bg, PalRGB *out_fg,
                                    PalRGB *out_c1, PalRGB *out_accent, PalRGB *out_sec,
                                    PalRGB ansi[16]) {
    int iw = 0, ih = 0, comp = 0;
    unsigned char *px = stbi_load(path, &iw, &ih, &comp, 3);
    if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return false;
    }
    double b_wt[24] = {0}, b_sin[24] = {0}, b_cos[24] = {0}, b_sat[24] = {0};
    double sat_hist[20] = {0}, total_px = 0.0;
    int gw = iw < 64 ? iw : 64;
    int gh = ih < 64 ? ih : 64;
    for (int gy = 0; gy < gh; gy++) {
        int sy = (int)((long long)gy * ih / gh);
        for (int gx = 0; gx < gw; gx++) {
            int sx = (int)((long long)gx * iw / gw);
            const unsigned char *p = px + ((size_t)sy * (size_t)iw + (size_t)sx) * 3;
            PalRGB c = { p[0], p[1], p[2] };
            pal_sample_pixel(c, b_wt, b_sin, b_cos, b_sat, sat_hist, &total_px);
        }
    }
    stbi_image_free(px);
    bar_trim_heap();
    return pal_finish_from_bins(b_wt, b_sin, b_cos, b_sat, sat_hist, total_px,
                                out_bg, out_fg, out_c1, out_accent, out_sec, ansi);
}

static uint64_t pal_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

static uint32_t *pal_try_load_wp_thumb(const char *img_path, int *out_w, int *out_h) {
    struct stat st;
    if (stat(img_path, &st) != 0) return NULL;
    char dir[256], cp[320];
    bar_thumb_cache_dir(dir, sizeof(dir));
    snprintf(cp, sizeof(cp), "%s/%016llx.raw", dir,
             (unsigned long long)pal_fnv1a(img_path));
    int fd = open(cp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    struct { uint32_t magic, w, h; int64_t fsize, fmtime; } hdr;
    uint32_t *px = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        hdr.magic == 0x46575431u &&
        hdr.w > 0 && hdr.w <= 512 && hdr.h > 0 && hdr.h <= 512 &&
        hdr.fsize == (int64_t)st.st_size && hdr.fmtime == (int64_t)st.st_mtime) {
        size_t npx = (size_t)hdr.w * (size_t)hdr.h;
        px = malloc(npx * sizeof(uint32_t));
        if (px && fread(px, sizeof(uint32_t), npx, f) == npx) {
            *out_w = (int)hdr.w;
            *out_h = (int)hdr.h;
        } else {
            free(px);
            px = NULL;
        }
    }
    fclose(f);
    return px;
}

static void pal_commit(PalRGB bg, PalRGB fg, PalRGB c1, PalRGB accent, PalRGB sec, const PalRGB ansi[16]) {
    g_cfg.bg = pal_to_color(bg);
    g_cfg.fg = pal_to_color(fg);
    g_cfg.color0 = pal_to_color(bg);
    g_cfg.color1 = pal_to_color(c1);
    g_cfg.color12 = pal_to_color(accent);
    g_cfg.secondary = pal_to_color(sec);
    cfg_sync_palette();
    g_pal_gen++;
    pal_export_files(bg, fg, accent, ansi);
    snprintf(g_pal_ipc_cmd, sizeof(g_pal_ipc_cmd),
             "colors 0x%02x%02x%02xff 0x00000000 0x00000000 0x%02x%02x%02x80 "
             "0x%02x%02x%02xff 0x%02x%02x%02xff 0x%02x%02x%02xd8 0x%02x%02x%02xa0\n",
             accent.r, accent.g, accent.b,
             c1.r, c1.g, c1.b,
             accent.r, accent.g, accent.b,
             bg.r, bg.g, bg.b,
             fg.r, fg.g, fg.b,
             accent.r, accent.g, accent.b);
    ipc_send_cmd(g_pal_ipc_cmd);
}

static void pal_refresh_from_argb(const char *wp, const uint32_t *argb, int w, int h) {
    g_pal_watch.cfg_stamp = cfg_stat_path("/etc/progressive/config.py");
    g_pal_watch.wp_stamp = cfg_stat_path(wp);
    snprintf(g_pal_watch.wp_path, sizeof(g_pal_watch.wp_path), "%.383s", wp);
    g_pal_watch.valid = true;

    if (!g_cfg.auto_palette || !argb || w <= 0 || h <= 0) return;
    PalRGB bg, fg, c1, accent, sec, ansi[16];
    if (pal_generate_from_argb32(argb, w, h, &bg, &fg, &c1, &accent, &sec, ansi))
        pal_commit(bg, fg, c1, accent, sec, ansi);
}

static void pal_refresh(void) {
    char wp[384] = "";
    ln_find_wallpaper_path(wp, sizeof(wp));
    g_pal_watch.cfg_stamp = cfg_stat_path("/etc/progressive/config.py");
    g_pal_watch.wp_stamp = cfg_stat_path(wp);
    snprintf(g_pal_watch.wp_path, sizeof(g_pal_watch.wp_path), "%.383s", wp);
    g_pal_watch.valid = true;

    if (!g_cfg.auto_palette || !wp[0]) return;

    PalRGB bg, fg, c1, accent, sec, ansi[16];
    int tw = 0, th = 0;
    uint32_t *tpx = pal_try_load_wp_thumb(wp, &tw, &th);
    if (tpx) {
        bool ok = pal_generate_from_argb32(tpx, tw, th, &bg, &fg, &c1, &accent, &sec, ansi);
        free(tpx);
        if (ok) { pal_commit(bg, fg, c1, accent, sec, ansi); return; }
    }
    if (pal_generate_from_image(wp, &bg, &fg, &c1, &accent, &sec, ansi))
        pal_commit(bg, fg, c1, accent, sec, ansi);
}

static bool pal_sources_changed(void) {
    if (!g_cfg.auto_palette) return false;
    CfgStamp cs = cfg_stat_path("/etc/progressive/config.py");
    if (cs.exists != g_pal_watch.cfg_stamp.exists ||
        cs.mtime_sec != g_pal_watch.cfg_stamp.mtime_sec ||
        cs.mtime_nsec != g_pal_watch.cfg_stamp.mtime_nsec ||
        cs.size != g_pal_watch.cfg_stamp.size) {
        return true;
    }
    char wp[384] = "";
    ln_find_wallpaper_path(wp, sizeof(wp));
    if (strcmp(wp, g_pal_watch.wp_path) != 0)
        return true;
    CfgStamp ws = cfg_stat_path(wp);
    if (ws.exists != g_pal_watch.wp_stamp.exists ||
        ws.mtime_sec != g_pal_watch.wp_stamp.mtime_sec ||
        ws.mtime_nsec != g_pal_watch.wp_stamp.mtime_nsec ||
        ws.size != g_pal_watch.wp_stamp.size) {
        return true;
    }
    return false;
}

#endif

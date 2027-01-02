#ifndef FIOREN_LAUNCHER_H
#define FIOREN_LAUNCHER_H

#include <xkbcommon/xkbcommon.h>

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
#include "stb_image.h"
#pragma GCC diagnostic pop

/* Launcher dimensions and timings come dynamically from g_cfg (config.h) */

typedef struct {
    char name[96];
    char name_lc[96];
    char exec[320];
    char icon[8];
    char tag[12];
    bool terminal;
} LnEntry;

static bool g_ln_open = false;
static double g_ln_prog = 0.0;
static bool g_ln_open_from_dock = false;
static double g_ln_open_start_w = 0.0;
static double g_ln_open_start_h = 0.0;
static bool nt_dock_take_open_state(double *out_w, double *out_ext_h);
static void nt_dock_reset_all(void);
static double g_ln_anim_t0 = 0.0;
static double g_ln_anim_dur = 0.15;
static double g_ln_anim_from = 0.0;
static double g_ln_anim_to = 0.0;
static bool g_ln_animating = false;
static bool g_ln_anim_first_frame = false;
static AnimScalar g_ln_w_anim = {0};
static AnimScalar g_ln_h_anim = {0};
static AnimScalar g_ln_content_a = { .cur = 1.0, .from = 1.0, .to = 1.0, .anim = false };

static int g_ln_mode = 0; /* 0 = Apps (.desktop), 1 = Run ($PATH), 2 = Walls (filmstrip) */
static char g_ln_query[128] = "";
static int g_ln_sel = 0;
static int g_ln_scroll = 0;
static double g_ln_sel_slot = 0.0;
static double g_ln_sel_from = 0.0;
static double g_ln_sel_to = 0.0;
static double g_ln_sel_t0 = 0.0;
static bool g_ln_sel_anim = false;
static double g_ln_cursor_t0 = 0.0;
static bool g_ln_cursor_on = true;

static LnEntry *g_ln_all = NULL;
static int g_ln_nall = 0;
static int g_ln_cap = 0;
static int *g_ln_filt = NULL;
static int g_ln_nfilt = 0;

static cairo_surface_t *g_ln_wp_surf = NULL;
static double g_ln_wp_scale = 0.0;
static char g_ln_wp_loaded_path[384] = "";
static char g_ln_wp_last_valid[384] = "";
static const char *g_ln_wp_override = NULL;
static pthread_mutex_t g_ln_wp_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_ln_wp_req_gen = 1;
static uint64_t g_ln_wp_surf_gen = 1;
static uint32_t *g_ln_wp_pending_px = NULL;
static int g_ln_wp_pending_w = 0;
static int g_ln_wp_pending_h = 0;
static double g_ln_wp_pending_sc = 0.0;
static uint64_t g_ln_wp_pending_gen = 0;
static char g_ln_wp_pending_path[384] = "";
static bool g_ln_wp_loading = false;
static uint64_t g_ln_wp_loading_gen = 0;
static int g_ln_wp_loading_w = 0;
static int g_ln_wp_loading_h = 0;
static char g_ln_wp_loading_path[384] = "";

static struct wl_keyboard *g_kbd = NULL;
static struct xkb_context *g_xkb_ctx = NULL;
static struct xkb_keymap *g_xkb_keymap = NULL;
static struct xkb_state *g_xkb_state = NULL;
static int32_t g_kbd_rate = 30;
static int32_t g_kbd_delay = 400;
static uint32_t g_kbd_rep_key = 0;
static double g_kbd_rep_next = 0.0;

static double ln_now_sec(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec * 1e-9;
}

static void ln_str_lower(const char *src, char *dst, size_t cap) {
    size_t i = 0;
    while (src[i] && i + 1 < cap) {
        dst[i] = (char)tolower((unsigned char)src[i]);
        i++;
    }
    dst[i] = 0;
}

static int g_ln_cache_mode = -1;
static uint64_t g_ln_cache_sig = 0;

static void ln_free_entries(void) {
    free(g_ln_all); g_ln_all = NULL; g_ln_nall = 0; g_ln_cap = 0;
    free(g_ln_filt); g_ln_filt = NULL; g_ln_nfilt = 0;
    g_ln_cache_mode = -1;
    g_ln_cache_sig = 0;
}

static void ln_drop_wp_surf(void) {
    if (g_ln_wp_surf) {
        cairo_surface_destroy(g_ln_wp_surf);
        g_ln_wp_surf = NULL;
    }
    g_ln_wp_scale = 0.0;
    g_ln_wp_loaded_path[0] = 0;
    g_ln_wp_surf_gen++;
    panel_cache_free();
}

static void ln_free_wp(void) {
    pthread_mutex_lock(&g_ln_wp_lock);
    g_ln_wp_req_gen++;
    free(g_ln_wp_pending_px);
    g_ln_wp_pending_px = NULL;
    g_ln_wp_pending_path[0] = 0;
    g_ln_wp_pending_gen = 0;
    pthread_mutex_unlock(&g_ln_wp_lock);
    ln_drop_wp_surf();
}

static void ln_push_entry_raw(const char *name, const char *exec, const char *icon,
                              const char *tag, bool terminal) {
    if (!name[0] || !exec[0]) return;
    char lc[96];
    ln_str_lower(name, lc, sizeof(lc));
    if (g_ln_nall >= g_ln_cap) {
        int ncap = g_ln_cap ? g_ln_cap * 2 : 64;
        LnEntry *nb = realloc(g_ln_all, (size_t)ncap * sizeof(*nb));
        if (!nb) return;
        g_ln_all = nb;
        g_ln_cap = ncap;
    }
    LnEntry *e = &g_ln_all[g_ln_nall++];
    snprintf(e->name, sizeof(e->name), "%s", name);
    snprintf(e->name_lc, sizeof(e->name_lc), "%s", lc);
    snprintf(e->exec, sizeof(e->exec), "%s", exec);
    snprintf(e->icon, sizeof(e->icon), "%s", icon);
    snprintf(e->tag, sizeof(e->tag), "%s", tag);
    e->terminal = terminal;
}

static void ln_push_entry(const char *name, const char *exec, const char *icon,
                          const char *tag, bool terminal) {
    ln_push_entry_raw(name, exec, icon, tag, terminal);
}

static int ln_cmp_entry(const void *a, const void *b) {
    const LnEntry *ea = a, *eb = b;
    return strcmp(ea->name_lc, eb->name_lc);
}

static void ln_sort_and_dedup(void) {
    if (g_ln_nall <= 1) return;
    qsort(g_ln_all, (size_t)g_ln_nall, sizeof(*g_ln_all), ln_cmp_entry);
    int w = 1;
    for (int i = 1; i < g_ln_nall; i++) {
        if (strcmp(g_ln_all[i].name_lc, g_ln_all[w - 1].name_lc) != 0)
            g_ln_all[w++] = g_ln_all[i];
    }
    g_ln_nall = w;
}

static void ln_strip_field_codes(const char *src, char *dst, size_t cap) {
    size_t j = 0;
    for (size_t i = 0; src[i] && j + 1 < cap; i++) {
        if (src[i] == '%' && src[i + 1]) {
            char n = src[++i];
            if (n == '%') dst[j++] = '%';
            continue;
        }
        dst[j++] = src[i];
    }
    while (j > 0 && (dst[j - 1] == ' ' || dst[j - 1] == '\t')) j--;
    dst[j] = 0;
}

static bool ln_cats_has(const char *cats, const char *needle) {
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", cats);
    char *save = NULL;
    for (char *tok = strtok_r(buf, ";", &save); tok; tok = strtok_r(NULL, ";", &save)) {
        if (!strcasecmp(tok, needle))
            return true;
    }
    return false;
}

static void ln_classify_app(const char *cats, const char *path, bool terminal,
                            const char **out_ico, const char **out_tag) {
    bool is_nix = (strstr(path, ".nix-profile") || strstr(path, "/nix/store"));
    const char *ico = terminal ? "\U000f018d" : "\U000f01a7";
    const char *tag = is_nix ? "nix" : (terminal ? "term" : "app");

    if (ln_cats_has(cats, "TerminalEmulator")) {
        ico = "\U000f018d";
        if (!is_nix) tag = "term";
    } else if (ln_cats_has(cats, "WebBrowser")) {
        ico = "\U000f0239";
        if (!is_nix) tag = "web";
    } else if (ln_cats_has(cats, "IDE") || ln_cats_has(cats, "Development") ||
               ln_cats_has(cats, "TextEditor")) {
        ico = "\uf121";
        if (!is_nix) tag = "code";
    } else if (ln_cats_has(cats, "FileManager")) {
        ico = "\uf07b";
        if (!is_nix) tag = "files";
    } else if (ln_cats_has(cats, "AudioVideo") || ln_cats_has(cats, "Audio") ||
               ln_cats_has(cats, "Video") || ln_cats_has(cats, "Music") ||
               ln_cats_has(cats, "Player")) {
        ico = "\uf001";
        if (!is_nix) tag = "media";
    } else if (ln_cats_has(cats, "Network")) {
        ico = "\U000f05a9";
        if (!is_nix) tag = terminal ? "tui" : "net";
    } else if (ln_cats_has(cats, "Monitor") || ln_cats_has(cats, "System")) {
        ico = "\U000f01a7";
        if (!is_nix) tag = terminal ? "tui" : "sys";
    } else if (ln_cats_has(cats, "Graphics") || ln_cats_has(cats, "Photography")) {
        ico = "\uf03e";
        if (!is_nix) tag = "gfx";
    } else if (ln_cats_has(cats, "Game")) {
        ico = "\uf11b";
        if (!is_nix) tag = "game";
    } else if (ln_cats_has(cats, "Settings")) {
        ico = "\uf013";
        if (!is_nix) tag = "cfg";
    } else if (ln_cats_has(cats, "Office")) {
        ico = "\uf15c";
        if (!is_nix) tag = "docs";
    }
    *out_ico = ico;
    *out_tag = tag;
}

static void ln_parse_desktop_file(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return;
    bool in_main = false, nodisplay = false, hidden = false, term = false;
    char type[32] = "", name[96] = "", exec_raw[320] = "", cats[256] = "", line[512];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (!n || line[0] == '#') continue;
        if (line[0] == '[') {
            in_main = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_main) continue;
        if (!strncmp(line, "Type=", 5)) snprintf(type, sizeof(type), "%.31s", line + 5);
        else if (!strncmp(line, "Name=", 5) && !name[0]) snprintf(name, sizeof(name), "%.95s", line + 5);
        else if (!strncmp(line, "Exec=", 5) && !exec_raw[0]) snprintf(exec_raw, sizeof(exec_raw), "%.319s", line + 5);
        else if (!strncmp(line, "Categories=", 11) && !cats[0]) snprintf(cats, sizeof(cats), "%.255s", line + 11);
        else if (!strcmp(line, "NoDisplay=true")) nodisplay = true;
        else if (!strcmp(line, "Hidden=true")) hidden = true;
        else if (!strcmp(line, "Terminal=true")) term = true;
    }
    fclose(f);
    if (nodisplay || hidden || !name[0] || !exec_raw[0]) return;
    if (type[0] && strcmp(type, "Application") != 0) return;

    char exec_clean[320];
    ln_strip_field_codes(exec_raw, exec_clean, sizeof(exec_clean));
    const char *ico = NULL, *tag = NULL;
    ln_classify_app(cats, path, term, &ico, &tag);
    ln_push_entry(name, exec_clean, ico, tag, term);
}

static void ln_scan_desktop_dir(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        size_t nl = strlen(de->d_name);
        if (nl < 9 || strcmp(de->d_name + nl - 8, ".desktop") != 0) continue;
        char full[512];
        snprintf(full, sizeof(full), "%s/%.200s", dir, de->d_name);
        ln_parse_desktop_file(full);
    }
    closedir(d);
}

static uint64_t ln_hash_dir_mtime(uint64_t h, const char *dir) {
    struct stat st;
    if (stat(dir, &st) == 0) {
        h ^= (uint64_t)st.st_mtime;
        h *= 1099511628211ull;
        h ^= (uint64_t)st.st_ctime;
        h *= 1099511628211ull;
    }
    return h;
}

static uint64_t ln_apps_sig(void) {
    uint64_t h = 14695981039346656037ull;
    const char *home = getenv("HOME");
    const char *xdh = getenv("XDG_DATA_HOME");
    char buf[512];
    if (xdh && xdh[0]) {
        snprintf(buf, sizeof(buf), "%s/applications", xdh);
        h = ln_hash_dir_mtime(h, buf);
    } else if (home && home[0]) {
        snprintf(buf, sizeof(buf), "%s/.local/share/applications", home);
        h = ln_hash_dir_mtime(h, buf);
    }
    if (home && home[0]) {
        snprintf(buf, sizeof(buf), "%s/.nix-profile/share/applications", home);
        h = ln_hash_dir_mtime(h, buf);
    }
    const char *xdd = getenv("XDG_DATA_DIRS");
    char dirs[1024];
    snprintf(dirs, sizeof(dirs), "%s", (xdd && xdd[0]) ? xdd : "/usr/local/share:/usr/share");
    char *save = NULL;
    for (char *tok = strtok_r(dirs, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        if (!tok[0]) continue;
        snprintf(buf, sizeof(buf), "%s/applications", tok);
        h = ln_hash_dir_mtime(h, buf);
    }
    return h;
}

static uint64_t ln_run_sig(void) {
    uint64_t h = 14695981039346656037ull;
    const char *path = getenv("PATH");
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin";
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        if (!dir[0]) continue;
        h = ln_hash_dir_mtime(h, dir);
    }
    return h;
}

static void ln_scan_apps(void) {
    uint64_t sig = ln_apps_sig();
    if (g_ln_cache_mode == 0 && g_ln_cache_sig == sig && g_ln_nall > 0)
        return;
    ln_free_entries();
    const char *home = getenv("HOME");
    const char *xdh = getenv("XDG_DATA_HOME");
    char buf[512];
    if (xdh && xdh[0]) {
        snprintf(buf, sizeof(buf), "%s/applications", xdh);
        ln_scan_desktop_dir(buf);
    } else if (home && home[0]) {
        snprintf(buf, sizeof(buf), "%s/.local/share/applications", home);
        ln_scan_desktop_dir(buf);
    }
    if (home && home[0]) {
        snprintf(buf, sizeof(buf), "%s/.nix-profile/share/applications", home);
        ln_scan_desktop_dir(buf);
    }
    const char *xdd = getenv("XDG_DATA_DIRS");
    char dirs[1024];
    snprintf(dirs, sizeof(dirs), "%s", (xdd && xdd[0]) ? xdd : "/usr/local/share:/usr/share");
    char *save = NULL;
    for (char *tok = strtok_r(dirs, ":", &save); tok; tok = strtok_r(NULL, ":", &save)) {
        if (!tok[0]) continue;
        snprintf(buf, sizeof(buf), "%s/applications", tok);
        ln_scan_desktop_dir(buf);
    }
    ln_sort_and_dedup();
    g_ln_cache_mode = 0;
    g_ln_cache_sig = sig;
}

static void ln_scan_run(void) {
    uint64_t sig = ln_run_sig();
    if (g_ln_cache_mode == 1 && g_ln_cache_sig == sig && g_ln_nall > 0)
        return;
    ln_free_entries();
    const char *path = getenv("PATH");
    if (!path || !path[0]) path = "/usr/local/bin:/usr/bin";
    char copy[1024];
    snprintf(copy, sizeof(copy), "%s", path);
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        if (!dir[0]) continue;
        DIR *d = opendir(dir);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char full[512];
            snprintf(full, sizeof(full), "%s/%.200s", dir, de->d_name);
            if (access(full, X_OK) != 0) continue;
            char target[256];
            ssize_t rl = readlink(full, target, sizeof(target) - 1);
            bool is_nix = false;
            if (rl > 0) {
                target[rl] = 0;
                is_nix = (strstr(target, "/nix/") != NULL);
            } else {
                is_nix = (strstr(dir, ".nix-profile") || strstr(dir, "/nix/store"));
            }
            ln_push_entry(de->d_name, de->d_name, "\uf120", is_nix ? "nix" : "run", false);
        }
        closedir(d);
    }
    ln_sort_and_dedup();
    g_ln_cache_mode = 1;
    g_ln_cache_sig = sig;
}

typedef struct { int idx; int score; } LnMatch;
static int ln_cmp_match(const void *a, const void *b) {
    const LnMatch *ma = a, *mb = b;
    if (ma->score != mb->score) return ma->score - mb->score;
    return strcmp(g_ln_all[ma->idx].name_lc, g_ln_all[mb->idx].name_lc);
}

static void ln_refilter(void) {
    free(g_ln_filt);
    g_ln_filt = NULL;
    g_ln_nfilt = 0;
    if (g_ln_nall <= 0) { g_ln_sel = g_ln_scroll = 0; return; }

    char qlc[128];
    ln_str_lower(g_ln_query, qlc, sizeof(qlc));
    LnMatch *ms = malloc((size_t)g_ln_nall * sizeof(*ms));
    if (!ms) return;
    int nm = 0;
    for (int i = 0; i < g_ln_nall; i++) {
        if (!qlc[0]) {
            ms[nm++] = (LnMatch){ i, 0 };
            continue;
        }
        const char *hit = strstr(g_ln_all[i].name_lc, qlc);
        if (!hit) continue;
        int score = (hit == g_ln_all[i].name_lc) ? 0
                  : (hit[-1] == '-' || hit[-1] == '_' || hit[-1] == ' ') ? 1 : 2;
        ms[nm++] = (LnMatch){ i, score };
    }
    if (nm > 1) qsort(ms, (size_t)nm, sizeof(*ms), ln_cmp_match);
    g_ln_filt = malloc((size_t)(nm > 0 ? nm : 1) * sizeof(int));
    if (g_ln_filt) {
        for (int i = 0; i < nm; i++) g_ln_filt[i] = ms[i].idx;
        g_ln_nfilt = nm;
    }
    free(ms);
    if (g_ln_sel >= g_ln_nfilt) g_ln_sel = g_ln_nfilt > 0 ? g_ln_nfilt - 1 : 0;
    if (g_ln_sel < 0) g_ln_sel = 0;
    if (g_ln_sel < g_ln_scroll) g_ln_scroll = g_ln_sel;
    if (g_ln_sel >= g_ln_scroll + g_cfg.ln_rows) g_ln_scroll = g_ln_sel - g_cfg.ln_rows + 1;
    if (g_ln_scroll < 0) g_ln_scroll = 0;
}

static void wp_scan_and_start(void);
static void wp_request_cancel(void);
static void wp_free_all(void);
static void wp_move_sel(int delta);
static void wp_set_sel(int idx);
static void wp_sel_last(void);
static void wp_apply_selected(void);

static void clip_on_open(void);
static void clip_free_surfaces(void);
static void clip_free_preview(void);
static void clip_refilter(void);
static void clip_copy_selected(void);
static void clip_toggle_pin_selected(void);
static void clip_remove_selected(void);
static void clip_clear(bool include_pinned);
static void clip_open_preview(void);
static void clip_move_sel(int delta);
static void clip_scroll_rows(int dro);
static bool g_clip_preview = false;

static void cc_on_open(void);
static void cc_toggle_bt(void);
static void cc_toggle_boost(void);
static void cc_refresh_boost(void);
static void cc_split_trigger(int which);
static bool cc_split_needs_frame(void);
static void cc_transform_coords(double px, double sc);
static void cc_toggle_charge(void);
static void cc_toggle_mode_3d(void);
static void nt_toggle_dnd(void);
static void toggle_sound_mute(void);
static char g_cc_expanded_app[48];
static int g_cc_drag_slider;
static int g_cc_ngroups;

static void pwr_on_open(void);
static void pwr_handle_keysym(xkb_keysym_t sym);
static int g_pwr_confirm;

static void ln_load_entries(void) {
    if (g_ln_mode == 0) ln_scan_apps();
    else if (g_ln_mode == 1) ln_scan_run();
    else if (g_ln_mode == 2) { wp_scan_and_start(); return; }
    else if (g_ln_mode == 3) { clip_on_open(); return; }
    else if (g_ln_mode == 4) { cc_on_open(); return; }
    else if (g_ln_mode == 6) { wf_on_open(); return; }
    else { pwr_on_open(); return; }
    ln_refilter();
}

static void ln_find_wallpaper_path(char *out, size_t cap) {
    if (g_ln_wp_override && g_ln_wp_override[0]) {
        snprintf(out, cap, "%s", g_ln_wp_override);
        return;
    }
    if (g_cfg.ln_wallpaper[0]) {
        snprintf(out, cap, "%s", g_cfg.ln_wallpaper);
        return;
    }
    if (g_ipc_wp_path[0] && access(g_ipc_wp_path, R_OK) == 0) {
        snprintf(g_ln_wp_last_valid, sizeof(g_ln_wp_last_valid), "%s", g_ipc_wp_path);
        snprintf(out, cap, "%s", g_ipc_wp_path);
        return;
    }
    char saved[384];
    if (read_small_file("/etc/fioren-wallpaper", saved, sizeof(saved)) && saved[0] && access(saved, R_OK) == 0) {
        snprintf(g_ln_wp_last_valid, sizeof(g_ln_wp_last_valid), "%s", saved);
        snprintf(out, cap, "%s", saved);
        return;
    }
    FILE *f = fopen("/etc/progressive/config.py", "r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "rootimage", 9) != 0) continue;
            p += 9;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '=') continue;
            p++;
            while (*p == ' ' || *p == '\t') p++;
            if (*p != '"' && *p != '\'') continue;
            char quote = *p++;
            char *e = strchr(p, quote);
            if (!e || e == p) continue;
            size_t len = (size_t)(e - p);
            char raw[384];
            if (len >= sizeof(raw)) len = sizeof(raw) - 1;
            memcpy(raw, p, len);
            raw[len] = 0;
            char resolved[384];
            if (raw[0] == '~' && raw[1] == '/') {
                const char *home = getenv("HOME");
                if (home) snprintf(resolved, sizeof(resolved), "%s/%s", home, raw + 2);
                else snprintf(resolved, sizeof(resolved), "%s", raw);
            } else {
                snprintf(resolved, sizeof(resolved), "%s", raw);
            }
            if (access(resolved, R_OK) == 0) {
                snprintf(g_ln_wp_last_valid, sizeof(g_ln_wp_last_valid), "%s", resolved);
                snprintf(out, cap, "%s", resolved);
                fclose(f);
                return;
            }
        }
        fclose(f);
    }
    if (g_ln_wp_last_valid[0] && access(g_ln_wp_last_valid, R_OK) == 0) {
        snprintf(out, cap, "%s", g_ln_wp_last_valid);
        return;
    }
    snprintf(out, cap, "/usr/share/wallpapers/Walls/wallhaven-jedpzw.jpg");
}

typedef struct {
    char path[384];
    int dw, dh;
    double sc;
    uint64_t gen;
} LnWpJob;

static uint64_t ln_wp_fnv1a(const char *s) {
    uint64_t h = 14695981039346656037ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

static _Atomic int g_ln_wp_active_threads = 0;
static _Atomic uint64_t g_ln_wp_tmp_seq = 0;

static uint32_t *ln_wp_load_cache(const char *path, int dw, int dh) {
    struct stat st;
    if (stat(path, &st) != 0) return NULL;
    char dir[256], cp[320];
    bar_thumb_cache_dir(dir, sizeof(dir));
    snprintf(cp, sizeof(cp), "%s/ln_%016llx_%dx%d.raw", dir,
             (unsigned long long)ln_wp_fnv1a(path), dw, dh);
    int fd = open(cp, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return NULL;
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return NULL; }
    struct { uint32_t magic, w, h; int64_t fsize, fmtime; } hdr;
    size_t npx = (size_t)dw * (size_t)dh;
    uint32_t *px = NULL;
    if (fread(&hdr, sizeof(hdr), 1, f) == 1 &&
        hdr.magic == 0x46575431u &&
        (int)hdr.w == dw && (int)hdr.h == dh &&
        hdr.fsize == (int64_t)st.st_size && hdr.fmtime == (int64_t)st.st_mtime) {
        px = malloc(npx * sizeof(uint32_t));
        if (px && fread(px, sizeof(uint32_t), npx, f) != npx) {
            free(px);
            px = NULL;
        }
    }
    fclose(f);
    return px;
}

typedef struct { char name[128]; time_t mtime; } LnCacheEnt;
static int ln_cache_cmp(const void *a, const void *b) {
    const LnCacheEnt *ea = a, *eb = b;
    return (ea->mtime < eb->mtime) ? -1 : (ea->mtime > eb->mtime ? 1 : 0);
}

static void ln_wp_prune_cache(const char *dir) {
    DIR *d = opendir(dir);
    if (!d) return;
    LnCacheEnt ents[256];
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d)) && n < 256) {
        if (strncmp(de->d_name, "ln_", 3) != 0) continue;
        size_t nl = strlen(de->d_name);
        if (nl < 7 || strcmp(de->d_name + nl - 4, ".raw") != 0) continue;
        char fp[384];
        snprintf(fp, sizeof(fp), "%s/%.120s", dir, de->d_name);
        struct stat st;
        if (lstat(fp, &st) == 0 && S_ISREG(st.st_mode)) {
            snprintf(ents[n].name, sizeof(ents[n].name), "%.127s", de->d_name);
            ents[n].mtime = st.st_mtime;
            n++;
        }
    }
    closedir(d);
    if (n <= 48) return;
    qsort(ents, (size_t)n, sizeof(ents[0]), ln_cache_cmp);
    for (int i = 0; i < n - 48; i++) {
        char fp[384];
        snprintf(fp, sizeof(fp), "%.250s/%.127s", dir, ents[i].name);
        unlink(fp);
    }
}

static void ln_wp_save_cache(const char *path, int dw, int dh, const uint32_t *px) {
    struct stat st;
    if (stat(path, &st) != 0) return;
    char dir[256], cp[320], tmp[368];
    bar_thumb_cache_dir(dir, sizeof(dir));
    mkdir(dir, 0700);
    snprintf(cp, sizeof(cp), "%s/ln_%016llx_%dx%d.raw", dir,
             (unsigned long long)ln_wp_fnv1a(path), dw, dh);
    snprintf(tmp, sizeof(tmp), "%s.tmp.%ld.%llu", cp, (long)getpid(),
             (unsigned long long)atomic_fetch_add(&g_ln_wp_tmp_seq, 1));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "wb");
    if (!f) { close(fd); unlink(tmp); return; }
    struct { uint32_t magic, w, h; int64_t fsize, fmtime; } hdr = {
        0x46575431u, (uint32_t)dw, (uint32_t)dh, (int64_t)st.st_size, (int64_t)st.st_mtime
    };
    size_t npx = (size_t)dw * (size_t)dh;
    bool ok = (fwrite(&hdr, sizeof(hdr), 1, f) == 1 &&
               fwrite(px, sizeof(uint32_t), npx, f) == npx &&
               fflush(f) == 0 && !ferror(f));
    if (fclose(f) != 0) ok = false;
    if (ok) {
        if (rename(tmp, cp) != 0) unlink(tmp);
        else ln_wp_prune_cache(dir);
    } else {
        unlink(tmp);
    }
}

static uint32_t *ln_wp_decode_resize(const char *path, int dw, int dh) {
    int iw = 0, ih = 0, comp = 0;
    if (!stbi_info(path, &iw, &ih, &comp) ||
        iw <= 0 || ih <= 0 || iw > 16384 || ih > 16384 ||
        (uint64_t)iw * (uint64_t)ih > 67108864ULL) {
        return NULL;
    }
    unsigned char *px = stbi_load(path, &iw, &ih, &comp, 4);
    if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return NULL;
    }
    uint32_t *out = malloc((size_t)dw * (size_t)dh * sizeof(uint32_t));
    if (!out) {
        stbi_image_free(px);
        return NULL;
    }
    double scale = fmax((double)dw / (double)iw, (double)dh / (double)ih) * 1.15;
    double ox = (iw - dw / scale) * 0.5;
    double oy = (ih - dh / scale) * 0.35;
    for (int y = 0; y < dh; y++) {
        double sy = oy + y / scale;
        int y0 = (int)floor(sy);
        double fy = sy - y0;
        if (y0 < 0) { y0 = 0; fy = 0; }
        if (y0 >= ih - 1) { y0 = ih - 1; fy = 0; }
        int y1 = (y0 + 1 < ih) ? y0 + 1 : y0;
        uint32_t *row = out + (size_t)y * (size_t)dw;
        for (int x = 0; x < dw; x++) {
            double sx = ox + x / scale;
            int x0 = (int)floor(sx);
            double fx = sx - x0;
            if (x0 < 0) { x0 = 0; fx = 0; }
            if (x0 >= iw - 1) { x0 = iw - 1; fx = 0; }
            int x1 = (x0 + 1 < iw) ? x0 + 1 : x0;
            const unsigned char *p00 = px + ((size_t)y0 * iw + x0) * 4;
            const unsigned char *p10 = px + ((size_t)y0 * iw + x1) * 4;
            const unsigned char *p01 = px + ((size_t)y1 * iw + x0) * 4;
            const unsigned char *p11 = px + ((size_t)y1 * iw + x1) * 4;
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
    stbi_image_free(px);
    ln_wp_save_cache(path, dw, dh, out);
    return out;
}

static void *ln_wp_loader_main(void *arg) {
    LnWpJob *job = arg;
    uint32_t *out = ln_wp_decode_resize(job->path, job->dw, job->dh);
    pthread_mutex_lock(&g_ln_wp_lock);
    if (out) {
        if (job->gen == g_ln_wp_req_gen) {
            free(g_ln_wp_pending_px);
            g_ln_wp_pending_px = out;
            g_ln_wp_pending_w = job->dw;
            g_ln_wp_pending_h = job->dh;
            g_ln_wp_pending_sc = job->sc;
            g_ln_wp_pending_gen = job->gen;
            snprintf(g_ln_wp_pending_path, sizeof(g_ln_wp_pending_path), "%s", job->path);
        } else {
            free(out);
        }
    }
    if (g_ln_wp_loading_gen == job->gen) {
        g_ln_wp_loading = false;
        g_ln_wp_loading_path[0] = 0;
        g_ln_wp_loading_w = 0;
        g_ln_wp_loading_h = 0;
    }
    pthread_mutex_unlock(&g_ln_wp_lock);
    free(job);
    if (out) {
        g_dirty = true;
        nt_wake_main();
    }
    atomic_fetch_sub(&g_ln_wp_active_threads, 1);
    return NULL;
}

static void ln_wp_upload_px(const uint32_t *src, int dw, int dh, double sc, const char *path) {
    ln_drop_wp_surf();
    cairo_surface_t *surf = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, dw, dh);
    if (cairo_surface_status(surf) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(surf);
        return;
    }
    unsigned char *dst = cairo_image_surface_get_data(surf);
    int stride = cairo_image_surface_get_stride(surf);
    if (!dst || stride <= 0) {
        cairo_surface_destroy(surf);
        return;
    }
    for (int y = 0; y < dh; y++)
        memcpy(dst + (size_t)y * (size_t)stride, src + (size_t)y * (size_t)dw, (size_t)dw * sizeof(uint32_t));
    cairo_surface_mark_dirty(surf);
    g_ln_wp_surf = surf;
    g_ln_wp_scale = sc;
    g_ln_wp_surf_gen++;
    snprintf(g_ln_wp_loaded_path, sizeof(g_ln_wp_loaded_path), "%s", path);
}

static void ln_wp_poll_ready(void) {
    uint32_t *px = NULL;
    int dw = 0, dh = 0;
    double sc = 0.0;
    uint64_t gen = 0, cur_gen = 0;
    char path[384] = "";
    pthread_mutex_lock(&g_ln_wp_lock);
    cur_gen = g_ln_wp_req_gen;
    if (g_ln_wp_pending_px) {
        px = g_ln_wp_pending_px;
        dw = g_ln_wp_pending_w;
        dh = g_ln_wp_pending_h;
        sc = g_ln_wp_pending_sc;
        gen = g_ln_wp_pending_gen;
        snprintf(path, sizeof(path), "%s", g_ln_wp_pending_path);
        g_ln_wp_pending_px = NULL;
        g_ln_wp_pending_path[0] = 0;
        g_ln_wp_pending_gen = 0;
    }
    pthread_mutex_unlock(&g_ln_wp_lock);
    if (px) {
        char cur[384];
        ln_find_wallpaper_path(cur, sizeof(cur));
        if (gen == cur_gen && strcmp(path, cur) == 0) {
            ln_wp_upload_px(px, dw, dh, sc, path);
            g_dirty = true;
        }
        free(px);
    }
}

static void ln_ensure_wp(double sc) {
    if (sc < 1.0) sc = 1.0;
    char path[384];
    ln_find_wallpaper_path(path, sizeof(path));
    if (g_ln_wp_surf && fabs(g_ln_wp_scale - sc) < 0.01 && strcmp(g_ln_wp_loaded_path, path) == 0)
        return;

    int dw = (int)ceil(g_cfg.ln_left_w * sc);
    int dh = (int)ceil((g_cfg.ln_body_h - 16.0) * sc);
    if (dw <= 0 || dh <= 0) return;

    /* Fast path: disk thumbnail cache (< 0.2 ms) or sync render for offline asset generator. */
    uint32_t *cached = ln_wp_load_cache(path, dw, dh);
    if (cached) {
        pthread_mutex_lock(&g_ln_wp_lock);
        g_ln_wp_req_gen++;
        free(g_ln_wp_pending_px);
        g_ln_wp_pending_px = NULL;
        g_ln_wp_pending_path[0] = 0;
        g_ln_wp_pending_gen = 0;
        pthread_mutex_unlock(&g_ln_wp_lock);
        ln_wp_upload_px(cached, dw, dh, sc, path);
        free(cached);
        return;
    }
    if (g_ln_wp_override && g_ln_wp_override[0]) {
        uint32_t *px = ln_wp_decode_resize(path, dw, dh);
        if (px) {
            pthread_mutex_lock(&g_ln_wp_lock);
            g_ln_wp_req_gen++;
            free(g_ln_wp_pending_px);
            g_ln_wp_pending_px = NULL;
            g_ln_wp_pending_path[0] = 0;
            g_ln_wp_pending_gen = 0;
            pthread_mutex_unlock(&g_ln_wp_lock);
            ln_wp_upload_px(px, dw, dh, sc, path);
            free(px);
        }
        return;
    }

    /* Cold cache miss: decode on background thread so Super+D opens instantly. */
    ln_drop_wp_surf();
    pthread_mutex_lock(&g_ln_wp_lock);
    bool skip = g_ln_wp_loading &&
                g_ln_wp_loading_gen == g_ln_wp_req_gen &&
                g_ln_wp_loading_w == dw && g_ln_wp_loading_h == dh &&
                strcmp(g_ln_wp_loading_path, path) == 0;
    if (!skip) {
        g_ln_wp_req_gen++;
        free(g_ln_wp_pending_px);
        g_ln_wp_pending_px = NULL;
        g_ln_wp_pending_path[0] = 0;
        g_ln_wp_pending_gen = 0;
        LnWpJob *job = malloc(sizeof(*job));
        if (job) {
            snprintf(job->path, sizeof(job->path), "%s", path);
            job->dw = dw; job->dh = dh; job->sc = sc;
            job->gen = g_ln_wp_req_gen;
            g_ln_wp_loading = true;
            g_ln_wp_loading_gen = job->gen;
            g_ln_wp_loading_w = dw;
            g_ln_wp_loading_h = dh;
            snprintf(g_ln_wp_loading_path, sizeof(g_ln_wp_loading_path), "%s", path);
            pthread_t th;
            pthread_attr_t attr;
            pthread_attr_init(&attr);
            pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
            atomic_fetch_add(&g_ln_wp_active_threads, 1);
            if (pthread_create(&th, &attr, ln_wp_loader_main, job) != 0) {
                atomic_fetch_sub(&g_ln_wp_active_threads, 1);
                g_ln_wp_loading = false;
                g_ln_wp_loading_path[0] = 0;
                free(job);
            }
            pthread_attr_destroy(&attr);
        }
    }
    pthread_mutex_unlock(&g_ln_wp_lock);
}

static void ln_set_kbd_interactivity(bool exclusive) {
    if (!g_layer) return;
    zwlr_layer_surface_v1_set_keyboard_interactivity(
        g_layer,
        exclusive ? ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE
                  : ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
    if (g_surface) wl_surface_commit(g_surface);
    if (g_dpy) wl_display_flush(g_dpy);
}

static void ln_reset_cursor(void) {
    g_ln_cursor_t0 = ln_now_sec();
    g_ln_cursor_on = true;
}

static bool ln_cursor_tick(void) {
    if (!g_ln_open) return false;
    double elapsed = ln_now_sec() - g_ln_cursor_t0;
    bool on = (((int)(elapsed / g_cfg.ln_cursor_blink)) % 2) == 0;
    if (on != g_ln_cursor_on) {
        g_ln_cursor_on = on;
        return true;
    }
    return false;
}

static void ln_set_sel(int idx) {
    if (g_ln_nfilt <= 0) {
        g_ln_sel = 0;
        g_ln_scroll = 0;
        g_ln_sel_slot = g_ln_sel_from = g_ln_sel_to = 0.0;
        g_ln_sel_anim = false;
        return;
    }
    if (idx < 0) idx = g_ln_nfilt - 1;
    if (idx >= g_ln_nfilt) idx = 0;
    g_ln_sel = idx;
    if (g_ln_sel < g_ln_scroll) g_ln_scroll = g_ln_sel;
    if (g_ln_sel >= g_ln_scroll + g_cfg.ln_rows) g_ln_scroll = g_ln_sel - g_cfg.ln_rows + 1;
    if (g_ln_scroll < 0) g_ln_scroll = 0;
    double target = (double)(g_ln_sel - g_ln_scroll);
    if (fabs(target - g_ln_sel_to) > 1e-4 || (!g_ln_sel_anim && fabs(target - g_ln_sel_slot) > 1e-4)) {
        g_ln_sel_from = g_ln_sel_slot;
        g_ln_sel_to = target;
        g_ln_sel_t0 = ln_now_sec();
        g_ln_sel_anim = true;
    }
}

static void ln_open(void) {
    g_ln_open = true;
    g_ln_query[0] = 0;
    g_ln_sel = 0;
    g_ln_scroll = 0;
    g_ln_sel_slot = g_ln_sel_from = g_ln_sel_to = 0.0;
    g_ln_sel_anim = false;
    ln_reset_cursor();
    g_kbd_rep_key = 0;
    ln_load_entries();
    if (g_ln_mode < 2) {
        double sc = g_cfg.force_scale > 0.25 ? g_cfg.force_scale
                  : (g_frac_scale > 0.0 ? g_frac_scale : (double)(g_output_scale > 0 ? g_output_scale : 1));
        ln_ensure_wp(sc);
    }
    if (g_ln_prog <= 0.001) {
        g_ln_open_from_dock = nt_dock_take_open_state(&g_ln_open_start_w, &g_ln_open_start_h);
        g_ln_prog = 0.002;
    }
    g_ln_anim_from = g_ln_prog;
    g_ln_anim_to = 1.0;
    g_ln_anim_dur = g_cfg.ln_anim_open;
    g_ln_anim_t0 = ln_now_sec();
    g_ln_animating = true;
    g_ln_anim_first_frame = true;
    double tw = ln_mode_w(g_ln_mode), th = ln_mode_h(g_ln_mode);
    g_ln_w_anim.cur = g_ln_w_anim.from = g_ln_w_anim.to = tw;
    g_ln_w_anim.anim = false;
    g_ln_h_anim.cur = g_ln_h_anim.from = g_ln_h_anim.to = th;
    g_ln_h_anim.anim = false;
    g_ln_content_a.cur = g_ln_content_a.from = g_ln_content_a.to = 1.0;
    g_ln_content_a.anim = false;
    ln_set_kbd_interactivity(true);
    g_dirty = true;
}

static void ln_close(void) {
    if (!g_ln_open && g_ln_prog <= 0.0) return;
    g_ln_open = false;
    g_ln_open_from_dock = false;
    g_kbd_rep_key = 0;
    g_ln_sel_anim = false;
    wp_request_cancel();
    g_ln_anim_from = g_ln_prog;
    g_ln_anim_to = 0.0;
    g_ln_anim_dur = g_cfg.ln_anim_close > 0.22 ? g_cfg.ln_anim_close : 0.22;
    g_ln_anim_t0 = ln_now_sec();
    g_ln_animating = true;
    g_ln_anim_first_frame = true;
    ln_set_kbd_interactivity(false);
    g_dirty = true;
}

static void ln_open_mode(int mode) {
    g_ln_mode = mode;
    ln_open();
}

static void ln_toggle(void) {
    if (g_ln_open && g_ln_mode < 2) ln_close();
    else if (g_ln_open) ln_switch_mode(0);
    else ln_open_mode(0);
}

static void ln_toggle_walls(void) {
    if (g_ln_open && g_ln_mode == 2) ln_close();
    else if (g_ln_open) ln_switch_mode(2);
    else ln_open_mode(2);
}

static void ln_toggle_clip(void) {
    if (g_ln_open && g_ln_mode == 3) ln_close();
    else if (g_ln_open) ln_switch_mode(3);
    else ln_open_mode(3);
}

static void ln_toggle_control(void) {
    if (g_ln_open && g_ln_mode == 4) ln_close();
    else if (g_ln_open) ln_switch_mode(4);
    else ln_open_mode(4);
}

static void ln_toggle_power(void) {
    if (g_ln_open && g_ln_mode == 5) ln_close();
    else if (g_ln_open) ln_switch_mode(5);
    else ln_open_mode(5);
}

static void ln_toggle_wifi(void) {
    if (g_ln_open && g_ln_mode == 6) ln_close();
    else if (g_ln_open) ln_switch_mode(6);
    else ln_open_mode(6);
}

static void ln_open_power(void) {
    if (g_ln_open && g_ln_mode == 5) return;
    if (g_ln_open) ln_switch_mode(5);
    else ln_open_mode(5);
}

static void ln_tick_anim(void) {
    if (g_ln_animating) {
        if (g_ln_anim_first_frame) {
            if (!g_ln_open && g_ln_anim_from <= 0.001) {
                g_ln_anim_first_frame = false;
                g_ln_animating = false;
                g_ln_prog = 0.0;
                g_ln_open_from_dock = false;
                nt_dock_reset_all();
                wp_free_all();
                clip_free_surfaces();
                panel_cache_free();
                bar_trim_heap();
            } else {
                g_ln_prog = g_ln_anim_from;
                g_dirty = true;
            }
        } else {
            double elapsed = ln_now_sec() - g_ln_anim_t0;
            double p = elapsed / (g_ln_anim_dur > 0.001 ? g_ln_anim_dur : 0.12);
            if (p >= 1.0) {
                g_ln_prog = g_ln_anim_to;
                g_ln_animating = false;
                if (g_ln_open && g_ln_prog >= 0.999) {
                    g_ln_open_from_dock = false;
                    nt_dock_reset_all();
                } else if (!g_ln_open && g_ln_prog <= 0.001) {
                    g_ln_prog = 0.0;
                    g_ln_open_from_dock = false;
                    nt_dock_reset_all();
                    /* Keep cached launcher app/run entries alive across opens so
                     * re-opening does not re-scan all of $PATH every time. */
                    wp_free_all();
                    clip_free_surfaces();
                    panel_cache_free();
                    bar_trim_heap();
                }
            } else if (p <= 0.0) {
                g_ln_prog = g_ln_anim_from;
            } else {
                double e = g_ln_open ? ease_out_cubic(p) : ease_in_out_quad(p);
                g_ln_prog = g_ln_anim_from + (g_ln_anim_to - g_ln_anim_from) * e;
            }
            g_dirty = true;
        }
    }
    if (g_ln_sel_anim) {
        double p = (ln_now_sec() - g_ln_sel_t0) / g_cfg.ln_sel_anim;
        if (p >= 1.0) {
            g_ln_sel_slot = g_ln_sel_to;
            g_ln_sel_anim = false;
        } else if (p <= 0.0) {
            g_ln_sel_slot = g_ln_sel_from;
        } else {
            double inv = 1.0 - p;
            double e = 1.0 - inv * inv * inv;
            g_ln_sel_slot = g_ln_sel_from + (g_ln_sel_to - g_ln_sel_from) * e;
        }
        g_dirty = true;
    }
    if (anim_tick(&g_ln_w_anim)) g_dirty = true;
    if (anim_tick(&g_ln_h_anim)) g_dirty = true;
    if (anim_tick(&g_ln_content_a)) g_dirty = true;
    ln_wp_poll_ready();
}

static bool ln_is_chromium_app(const char *cmd) {
    if (!cmd || !cmd[0]) return false;
    while (*cmd == ' ' || *cmd == '\t') cmd++;
    char tok[256] = "";
    size_t ti = 0;
    if (*cmd == '"' || *cmd == '\'') {
        char q = *cmd++;
        while (*cmd && *cmd != q && ti + 1 < sizeof(tok)) tok[ti++] = *cmd++;
    } else {
        while (*cmd && *cmd != ' ' && *cmd != '\t' && ti + 1 < sizeof(tok)) tok[ti++] = *cmd++;
    }
    tok[ti] = 0;
    if (!tok[0]) return false;

    char bin[512] = "";
    if (strchr(tok, '/')) {
        if (access(tok, X_OK) != 0) return false;
        snprintf(bin, sizeof(bin), "%s", tok);
    } else if (!cmd_in_path(tok, bin, sizeof(bin))) {
        return false;
    }

    char realp[PATH_MAX];
    const char *target = realpath(bin, realp) ? realp : bin;

    /* Check wrapper script for Electron/Chromium markers (Nix wrappers include NIXOS_OZONE_WL). */
    struct stat st;
    if (stat(target, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && st.st_size <= 65536) {
        FILE *f = fopen(target, "rb");
        if (f) {
            size_t cap = (size_t)st.st_size;
            if (cap > 16384) cap = 16384;
            char *buf = malloc(cap + 1);
            if (buf) {
                size_t nr = fread(buf, 1, cap, f);
                buf[nr] = 0;
                bool hit = (memmem(buf, nr, "NIXOS_OZONE_WL", 14) != NULL) ||
                           (memmem(buf, nr, "--ozone-platform", 16) != NULL) ||
                           (memmem(buf, nr, "chrome-sandbox", 14) != NULL);
                free(buf);
                fclose(f);
                if (hit) return true;
            } else {
                fclose(f);
            }
        }
    }

    /* Check sibling chrome-sandbox next to the binary or under ../lib/<app>/chrome-sandbox. */
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", target);
    char *sl = strrchr(dir, '/');
    if (sl) {
        *sl = 0;
        char probe[PATH_MAX + 32];
        snprintf(probe, sizeof(probe), "%s/chrome-sandbox", dir);
        if (access(probe, F_OK) == 0) return true;
    }
    return false;
}

/* Parse a Desktop Entry Exec= line into argv[] without invoking /bin/sh -c. */
static int ln_parse_exec_argv(const char *cmd, char *storage, size_t stor_cap,
                              char *argv[], int max_args) {
    int argc = 0;
    size_t out = 0;
    const char *p = cmd;
    while (*p && argc + 1 < max_args) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (out + 1 >= stor_cap) break;
        argv[argc++] = storage + out;
        char q = 0;
        while (*p) {
            if (!q && (*p == ' ' || *p == '\t')) break;
            if (!q && (*p == '"' || *p == '\'')) { q = *p++; continue; }
            if (q && *p == q) { q = 0; p++; continue; }
            if (*p == '\\' && q != '\'' && p[1]) {
                p++;
                if (out + 1 < stor_cap) storage[out++] = *p++;
                continue;
            }
            if (out + 1 < stor_cap) storage[out++] = *p++;
            else p++;
        }
        if (out < stor_cap) storage[out++] = 0;
    }
    argv[argc] = NULL;
    return argc;
}

static bool ln_argv_has_prefix(char *const argv[], int argc, const char *pref) {
    size_t plen = strlen(pref);
    for (int i = 1; i < argc; i++) {
        if (strncmp(argv[i], pref, plen) == 0) return true;
    }
    return false;
}

static void ln_launch_selected(void) {
    char stor[1024];
    char *argv[64];
    int argc = 0;
    bool is_term = false;
    bool from_entry = false;
    const LnEntry *ent = NULL;

    if (g_ln_nfilt > 0 && g_ln_sel >= 0 && g_ln_sel < g_ln_nfilt) {
        ent = &g_ln_all[g_ln_filt[g_ln_sel]];
        is_term = ent->terminal;
        from_entry = true;
        if (is_term) {
            argv[argc++] = "underterm";
            argv[argc++] = "-e";
        }
        if (g_ln_mode == 1) {
            /* Run-mode entry from $PATH: exec raw filename directly (zero shell parsing). */
            snprintf(stor, sizeof(stor), "%s", ent->exec);
            argv[argc++] = stor;
            argv[argc] = NULL;
        } else {
            int n = ln_parse_exec_argv(ent->exec, stor, sizeof(stor), argv + argc, 60 - argc);
            argc += n;
            argv[argc] = NULL;
        }
    } else if (g_ln_mode == 1 && g_ln_query[0]) {
        /* Explicit user command in Run mode: use shell only when shell metacharacters are present. */
        if (strpbrk(g_ln_query, "|&;<>()$`") != NULL) {
            char qcopy[256];
            snprintf(qcopy, sizeof(qcopy), "%s", g_ln_query);
            ln_close();
            spawn_cmd(qcopy);
            return;
        }
        argc = ln_parse_exec_argv(g_ln_query, stor, sizeof(stor), argv, 60);
    }

    if (argc > 0 && argv[0] && argv[0][0]) {
        if (!is_term && ln_is_chromium_app(argv[0])) {
            if (!ln_argv_has_prefix(argv, argc, "--ozone-platform") && argc < 61)
                argv[argc++] = "--ozone-platform-hint=auto";
            if (access("/proc/self/ns/user", F_OK) != 0 &&
                !ln_argv_has_prefix(argv, argc, "--no-sandbox") && argc < 62)
                argv[argc++] = "--no-sandbox";
            argv[argc] = NULL;
        }
        (void)from_entry;
        ln_close();
        spawn_argv_detached(argv);
    }
}

static void ln_switch_mode(int mode) {
    if (g_ln_mode == mode) return;
    double cur_w = (g_ln_w_anim.cur > 0.5) ? g_ln_w_anim.cur : ln_mode_w(g_ln_mode);
    double cur_h = (g_ln_h_anim.cur > 0.5) ? g_ln_h_anim.cur : ln_mode_h(g_ln_mode);
    g_ln_mode = mode;
    ln_reset_cursor();
    g_ln_sel = 0;
    g_ln_scroll = 0;
    g_ln_sel_slot = g_ln_sel_from = g_ln_sel_to = 0.0;
    g_ln_sel_anim = false;
    if (mode != 2) wp_free_all();
    if (mode != 3) clip_free_surfaces();
    g_ln_query[0] = 0;
    ln_load_entries();
    if (mode < 2) {
        double sc = g_cfg.force_scale > 0.25 ? g_cfg.force_scale
                  : (g_frac_scale > 0.0 ? g_frac_scale : (double)(g_output_scale > 0 ? g_output_scale : 1));
        ln_ensure_wp(sc);
    }

    g_ln_w_anim.cur = cur_w;
    g_ln_h_anim.cur = cur_h;
    anim_set_target_dur(&g_ln_w_anim, ln_mode_w(mode), g_cfg.ln_anim_open);
    anim_set_target_dur(&g_ln_h_anim, ln_mode_h(mode), g_cfg.ln_anim_open);
    g_ln_content_a.cur = 0.0;
    g_ln_content_a.to = -1.0;
    anim_set_target_dur(&g_ln_content_a, 1.0, 0.18);
    g_dirty = true;
}

static void ln_move_sel(int delta) {
    if (g_ln_nfilt <= 0) return;
    ln_set_sel(g_ln_sel + delta);
    g_dirty = true;
}

static void ln_pop_utf8(void) {
    size_t len = strlen(g_ln_query);
    if (len == 0) return;
    len--;
    while (len > 0 && ((unsigned char)g_ln_query[len] & 0xC0) == 0x80) len--;
    g_ln_query[len] = 0;
    ln_reset_cursor();
    g_ln_sel = 0; g_ln_scroll = 0;
    ln_refilter();
    ln_set_sel(0);
    g_dirty = true;
}

static void ln_handle_keysym(xkb_keysym_t sym, const char *utf8) {
    if (g_ln_mode == 6) {
        wf_handle_keysym(sym, utf8);
        return;
    }
    bool ctrl = g_xkb_state &&
        xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_CTRL, XKB_STATE_MODS_EFFECTIVE) > 0;
    bool shift = g_xkb_state &&
        xkb_state_mod_name_is_active(g_xkb_state, XKB_MOD_NAME_SHIFT, XKB_STATE_MODS_EFFECTIVE) > 0;
    if (sym == XKB_KEY_Escape || (ctrl && (sym == XKB_KEY_c || sym == XKB_KEY_C))) {
        if (g_ln_mode == 5 && g_pwr_confirm >= 0) {
            g_pwr_confirm = -1;
            g_dirty = true;
            return;
        }
        if (g_ln_mode == 4 && g_cc_expanded_app[0]) {
            cc_collapse_group();
            return;
        }
        if (g_ln_mode == 3 && g_clip_preview) {
            clip_free_preview();
            g_dirty = true;
            return;
        }
        ln_close();
        return;
    }
    if (g_ln_mode == 5) {
        pwr_handle_keysym(sym);
        return;
    }
    if (g_ln_mode == 4) {
        if (sym == XKB_KEY_d || sym == XKB_KEY_D) { nt_toggle_dnd(); cc_split_trigger(1); }
        else if (sym == XKB_KEY_m || sym == XKB_KEY_M) toggle_sound_mute();
        else if (sym == XKB_KEY_b || sym == XKB_KEY_B) cc_toggle_charge();
        else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
            cc_scroll_by(-48.0);
        } else if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
            cc_scroll_by(48.0);
        }
        return;
    }
    if (sym == XKB_KEY_Tab || sym == XKB_KEY_ISO_Left_Tab) {
        if (g_ln_mode == 3 && g_clip_preview) clip_free_preview();
        ln_switch_mode((g_ln_mode + 1) % 4);
        return;
    }
    if (g_ln_mode == 3) {
        if (g_clip_preview) {
            if (sym == XKB_KEY_space || sym == XKB_KEY_BackSpace) {
                clip_free_preview();
                g_dirty = true;
            } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
                clip_copy_selected();
            } else if (sym == XKB_KEY_p || sym == XKB_KEY_P) {
                clip_toggle_pin_selected();
            } else if (sym == XKB_KEY_Delete) {
                clip_remove_selected();
            } else if (sym == XKB_KEY_Up || sym == XKB_KEY_k) {
                clip_scroll_rows(-1);
            } else if (sym == XKB_KEY_Down || sym == XKB_KEY_j) {
                clip_scroll_rows(1);
            } else if (sym == XKB_KEY_Left || sym == XKB_KEY_h) {
                clip_move_sel(-1);
                clip_open_preview();
            } else if (sym == XKB_KEY_Right || sym == XKB_KEY_l) {
                clip_move_sel(1);
                clip_open_preview();
            }
            return;
        }
        if (ctrl && shift && (sym == XKB_KEY_x || sym == XKB_KEY_X)) {
            clip_clear(true);
            return;
        }
        if (ctrl && (sym == XKB_KEY_p || sym == XKB_KEY_P)) {
            clip_toggle_pin_selected();
            return;
        }
        if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
            g_ln_query[0] = 0;
            ln_reset_cursor();
            clip_refilter();
            g_dirty = true;
            return;
        }
        if (sym == XKB_KEY_Left) { clip_move_sel(-1); return; }
        if (sym == XKB_KEY_Right) { clip_move_sel(1); return; }
        if (sym == XKB_KEY_Up) { clip_move_sel(-3); return; }
        if (sym == XKB_KEY_Down) { clip_move_sel(3); return; }
        if (sym == XKB_KEY_Page_Up) { clip_move_sel(-6); return; }
        if (sym == XKB_KEY_Page_Down) { clip_move_sel(6); return; }
        if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) { clip_copy_selected(); return; }
        if (sym == XKB_KEY_Delete) { clip_remove_selected(); return; }
        if (sym == XKB_KEY_space && !g_ln_query[0]) { clip_open_preview(); return; }
        if (sym == XKB_KEY_BackSpace) {
            size_t len = strlen(g_ln_query);
            if (len > 0) {
                len--;
                while (len > 0 && ((unsigned char)g_ln_query[len] & 0xC0) == 0x80) len--;
                g_ln_query[len] = 0;
                ln_reset_cursor();
                clip_refilter();
                g_dirty = true;
            }
            return;
        }
        if (!ctrl && utf8 && utf8[0]) {
            unsigned char c = (unsigned char)utf8[0];
            if (c >= 0x20 && c != 0x7f) {
                size_t cur = strlen(g_ln_query), add = strlen(utf8);
                if (cur + add < sizeof(g_ln_query)) {
                    memcpy(g_ln_query + cur, utf8, add + 1);
                    ln_reset_cursor();
                    clip_refilter();
                    g_dirty = true;
                }
            }
        }
        return;
    }
    if (g_ln_mode == 2) {
        if (sym == XKB_KEY_Left || sym == XKB_KEY_Up || sym == XKB_KEY_h || sym == XKB_KEY_k) {
            wp_move_sel(-1);
        } else if (sym == XKB_KEY_Right || sym == XKB_KEY_Down || sym == XKB_KEY_l || sym == XKB_KEY_j) {
            wp_move_sel(1);
        } else if (sym == XKB_KEY_Home) {
            wp_set_sel(0);
        } else if (sym == XKB_KEY_End) {
            wp_sel_last();
        } else if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
            wp_apply_selected();
        }
        return;
    }
    if (sym == XKB_KEY_Up || (ctrl && (sym == XKB_KEY_p || sym == XKB_KEY_P))) {
        ln_move_sel(-1);
        return;
    }
    if (sym == XKB_KEY_Down || (ctrl && (sym == XKB_KEY_n || sym == XKB_KEY_N))) {
        ln_move_sel(1);
        return;
    }
    if (sym == XKB_KEY_Page_Up) { ln_move_sel(-g_cfg.ln_rows); return; }
    if (sym == XKB_KEY_Page_Down) { ln_move_sel(g_cfg.ln_rows); return; }
    if (sym == XKB_KEY_Return || sym == XKB_KEY_KP_Enter) {
        ln_launch_selected();
        return;
    }
    if (sym == XKB_KEY_BackSpace) {
        ln_pop_utf8();
        return;
    }
    if (ctrl && (sym == XKB_KEY_u || sym == XKB_KEY_U)) {
        g_ln_query[0] = 0;
        ln_reset_cursor();
        g_ln_sel = 0; g_ln_scroll = 0;
        ln_refilter();
        ln_set_sel(0);
        g_dirty = true;
        return;
    }
    if (!ctrl && utf8 && utf8[0]) {
        unsigned char c = (unsigned char)utf8[0];
        if (c >= 0x20 && c != 0x7f) {
            size_t cur = strlen(g_ln_query);
            size_t add = strlen(utf8);
            if (cur + add < sizeof(g_ln_query)) {
                memcpy(g_ln_query + cur, utf8, add + 1);
                ln_reset_cursor();
                g_ln_sel = 0; g_ln_scroll = 0;
                ln_refilter();
                ln_set_sel(0);
                g_dirty = true;
            }
        }
    }
}

static void ln_kbd_repeat_tick(void) {
    if (!g_ln_open || !g_kbd_rep_key || g_kbd_rate <= 0 || !g_xkb_state) return;
    double now = ln_now_sec();
    if (now < g_kbd_rep_next) return;
    g_kbd_rep_next = now + 1.0 / (double)g_kbd_rate;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, g_kbd_rep_key);
    char u8[16] = "";
    xkb_state_key_get_utf8(g_xkb_state, g_kbd_rep_key, u8, sizeof(u8));
    ln_handle_keysym(sym, u8);
}

static void draw_ln_text_l(cairo_t *cr, const char *s, const char *fam, PangoWeight w,
                           PangoStyle st, double px, double x, double cy, Color c) {
    PangoLayout *l = make_layout_styled(cr, s, fam, w, st, px, NULL, NULL);
    draw_layout_left_vcenter(cr, l, x, cy, c);
    g_object_unref(l);
}

static void draw_ln_text_c(cairo_t *cr, const char *s, const char *fam, PangoWeight w,
                           PangoStyle st, double px, double cx, double cy, Color c) {
    PangoLayout *l = make_layout_styled(cr, s, fam, w, st, px, NULL, NULL);
    draw_layout_center(cr, l, cx, cy, c);
    g_object_unref(l);
}

static void draw_ln_text_r(cairo_t *cr, const char *s, const char *fam, PangoWeight w,
                           PangoStyle st, double px, double rx, double cy, Color c) {
    PangoLayout *l = make_layout_styled(cr, s, fam, w, st, px, NULL, NULL);
    PangoRectangle ink;
    pango_layout_get_extents(l, &ink, NULL);
    double ix = (double)ink.x / PANGO_SCALE;
    double iy = (double)ink.y / PANGO_SCALE;
    double iw = (double)ink.width / PANGO_SCALE;
    double ih = (double)ink.height / PANGO_SCALE;
    set_color(cr, c);
    cairo_move_to(cr, rx - (ix + iw), cy - (iy + ih * 0.5));
    pango_cairo_show_layout(cr, l);
    g_object_unref(l);
}

static void draw_launcher_body(cairo_t *cr, double x, double y, double w, double h, double a) {
    if (a <= 0.01) return;

    /* Subtle divider between bar header and Split Editorial body */
    set_color(cr, with_alpha(g_pal.fg, 0.10 * a));
    cairo_rectangle(cr, x + 14.0, y, w - 28.0, 1.0);
    cairo_fill(cr);

    double by = y + 2.0;
    double bh = h - 2.0;
    double lx = x + 10.0, ly = by + 6.0, lw = g_cfg.ln_left_w, lh = bh - 16.0;

    /* Left wallpaper crop pane */
    cairo_save(cr);
    rounded_rect(cr, lx, ly, lw, lh, 4.0);
    cairo_clip(cr);
    if (g_ln_wp_surf) {
        int sw = cairo_image_surface_get_width(g_ln_wp_surf);
        int sh = cairo_image_surface_get_height(g_ln_wp_surf);
        cairo_save(cr);
        cairo_translate(cr, lx, ly);
        cairo_scale(cr, lw / (double)sw, lh / (double)sh);
        cairo_set_source_surface(cr, g_ln_wp_surf, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_BILINEAR);
        cairo_paint_with_alpha(cr, a);
        cairo_restore(cr);
    } else {
        cairo_set_source_rgba(cr, 0.05, 0.05, 0.06, a);
        cairo_paint(cr);
    }
    cairo_pattern_t *pat = cairo_pattern_create_linear(lx, ly, lx, ly + lh);
    cairo_pattern_add_color_stop_rgba(pat, 0.0, 0, 0, 0, 0.42 * a);
    cairo_pattern_add_color_stop_rgba(pat, 0.55, 0, 0, 0, 0.16 * a);
    cairo_pattern_add_color_stop_rgba(pat, 1.0, 0, 0, 0, 0.78 * a);
    cairo_set_source(cr, pat);
    cairo_paint(cr);
    cairo_pattern_destroy(pat);
    cairo_restore(cr);

    rounded_rect(cr, lx + 0.5, ly + 0.5, lw - 1.0, lh - 1.0, 4.0);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.10 * a);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    /* Mode chips: Apps / Run / Walls / Clip */
    bool m0 = (g_ln_mode == 0);
    double lx_c[4] = { lx + 8.0, lx + 47.0, lx + 80.0, lx + 123.0 };
    double lw_c[4] = { 36.0, 30.0, 40.0, 34.0 };
    HitKind lk_c[4] = { HIT_LN_APPS, HIT_LN_RUN, HIT_LN_WALLS, HIT_LN_CLIP };
    const char *ln_lbls[4] = { "Apps", "Run", "Walls", "Clip" };
    for (int ci = 0; ci < 4; ci++) {
        if (g_nhits < MAX_HITS)
            g_hits[g_nhits++] = (HitBox){ lx_c[ci], ly + 9.0, lw_c[ci], 18.5, lk_c[ci], 0 };
        bool act = (ci == 0 && m0) || (ci == 1 && !m0);
        if (act) {
            rounded_rect(cr, lx_c[ci], ly + 9.0, lw_c[ci], 18.5, 2.0);
            set_color(cr, with_alpha(g_pal.color0, 0.90 * a));
            cairo_fill_preserve(cr);
            set_color(cr, with_alpha(g_pal.fg, 0.28 * a));
            cairo_set_line_width(cr, 0.8);
            cairo_stroke(cr);
        }
        draw_ln_text_c(cr, ln_lbls[ci], g_cfg.font_main, act ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM,
                       PANGO_STYLE_NORMAL, 8.4, lx_c[ci] + lw_c[ci] * 0.5, ly + 18.25,
                       with_alpha(g_pal.fg, (act ? 1.0 : 0.78) * a));
    }

    /* Editorial serif italic label */
    time_t now = time(NULL);
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    char meta[32] = "";
    if (tm)
        strftime(meta, sizeof(meta), g_clock_alt ? "%H:%M  \u00b7  LFS" : "%I:%M  \u00b7  LFS", tm);
    draw_ln_text_l(cr, g_ln_mode == 0 ? "Launcher" : "Command", g_cfg.font_serif,
                   PANGO_WEIGHT_SEMIBOLD, PANGO_STYLE_ITALIC, 17.5, lx + 12.0, ly + lh - 34.0, with_alpha(g_pal.fg, a));
    draw_ln_text_l(cr, meta, g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                   8.3, lx + 12.0, ly + lh - 15.0, with_alpha(g_pal.fg, 0.68 * a));

    /* Right pane: search field (opaque) + rows + hint footer */
    double rx = lx + lw + 12.0;
    double rw = w - (rx - x) - 12.0;
    rounded_rect(cr, rx, ly, rw, 29.0, 2.0);
    cairo_set_source_rgba(cr, 0.028, 0.028, 0.032, a);
    cairo_fill_preserve(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.14 * a);
    cairo_set_line_width(cr, 1.0);
    cairo_stroke(cr);

    draw_ln_text_l(cr, "\uf002", g_cfg.font_main, PANGO_WEIGHT_BOLD, PANGO_STYLE_NORMAL,
                   10.2, rx + 11.0, ly + 14.5, with_alpha(g_pal.fg, 0.60 * a));
    if (g_ln_query[0]) {
        int qw = 0;
        PangoLayout *lq = make_layout_styled(cr, g_ln_query, g_cfg.font_main,
                                             PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 9.8, &qw, NULL);
        draw_layout_left_vcenter(cr, lq, rx + 29.0, ly + 14.5, with_alpha(g_pal.fg, a));
        g_object_unref(lq);
        if (g_ln_cursor_on) {
            set_color(cr, with_alpha(g_pal.fg, 0.90 * a));
            cairo_rectangle(cr, rx + 31.0 + qw, ly + 8.5, 1.3, 12.0);
            cairo_fill(cr);
        }
    } else {
        if (g_ln_cursor_on) {
            set_color(cr, with_alpha(g_pal.fg, 0.85 * a));
            cairo_rectangle(cr, rx + 29.0, ly + 8.5, 1.3, 12.0);
            cairo_fill(cr);
        }
        draw_ln_text_l(cr, g_ln_mode == 0 ? "Type to filter..." : "Run command...",
                       g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       9.6, rx + 33.0, ly + 14.5, with_alpha(g_pal.fg, 0.44 * a));
    }

    double ry0 = ly + 40.0;
    if (g_ln_nfilt == 0) {
        draw_ln_text_c(cr, g_ln_mode == 1 && g_ln_query[0] ? "Press Enter to run command" : "No matches",
                       g_cfg.font_main, PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL,
                       9.2, rx + rw * 0.5, ry0 + 56.0, with_alpha(g_pal.fg, 0.44 * a));
    } else {
        /* Sliding selection pill animated via g_ln_sel_slot */
        double pill_y = ry0 + g_ln_sel_slot * 31.0;
        rounded_rect(cr, rx, pill_y, rw, 29.0, 2.0);
        set_color(cr, with_alpha(g_pal.color12, a));
        cairo_fill(cr);

        for (int r = 0; r < g_cfg.ln_rows && (g_ln_scroll + r) < g_ln_nfilt; r++) {
            int fi = g_ln_scroll + r;
            const LnEntry *e = &g_ln_all[g_ln_filt[fi]];
            double ry = ry0 + r * 31.0;
            double dist = fabs((double)r - g_ln_sel_slot);
            double ov = dist < 1.0 ? (1.0 - dist) : 0.0;
            if (g_nhits < MAX_HITS)
                g_hits[g_nhits++] = (HitBox){ rx, ry, rw, 29.0, HIT_LN_ROW, fi };
            Color tc = lerp_color(with_alpha(g_pal.fg, 0.88 * a), with_alpha(g_pal.color0, a), ov);
            Color sc = lerp_color(with_alpha(g_pal.fg, 0.42 * a), with_alpha(g_pal.color0, 0.70 * a), ov);
            draw_ln_text_l(cr, e->icon, g_cfg.font_main, PANGO_WEIGHT_BOLD,
                           PANGO_STYLE_NORMAL, 11.0, rx + 11.0, ry + 14.5, tc);

            char dname[32];
            truncate_utf8_cp(e->name, dname, sizeof(dname), 22, 19);
            draw_ln_text_l(cr, dname, g_cfg.font_main,
                           ov > 0.5 ? PANGO_WEIGHT_BOLD : PANGO_WEIGHT_MEDIUM,
                           PANGO_STYLE_NORMAL, 10.0, rx + 33.0, ry + 14.5, tc);
            draw_ln_text_r(cr, e->tag, g_cfg.font_main, PANGO_WEIGHT_MEDIUM,
                           PANGO_STYLE_NORMAL, 8.0, rx + rw - 11.0, ry + 14.5, sc);
        }
    }

    draw_ln_text_l(cr, "\u2191\u2193  enter launch  tab run", g_cfg.font_main,
                   PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 7.6, rx + 4.0, by + bh - 12.0,
                   with_alpha(g_pal.fg, 0.36 * a));
    draw_ln_text_r(cr, "esc close", g_cfg.font_main,
                   PANGO_WEIGHT_MEDIUM, PANGO_STYLE_NORMAL, 7.6, rx + rw - 4.0, by + bh - 12.0,
                   with_alpha(g_pal.fg, 0.36 * a));
}

/* ---- Wayland keyboard listeners ---- */

static void kbd_keymap(void *data, struct wl_keyboard *kbd, uint32_t fmt, int32_t fd, uint32_t size) {
    (void)data; (void)kbd;
    if (fmt != WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1) { close(fd); return; }
    char *map = mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
    if (map == MAP_FAILED) { close(fd); return; }
    if (!g_xkb_ctx) g_xkb_ctx = xkb_context_new(XKB_CONTEXT_NO_FLAGS);
    struct xkb_keymap *km = xkb_keymap_new_from_string(g_xkb_ctx, map, XKB_KEYMAP_FORMAT_TEXT_V1, XKB_KEYMAP_COMPILE_NO_FLAGS);
    munmap(map, size);
    close(fd);
    if (!km) return;
    if (g_xkb_state) xkb_state_unref(g_xkb_state);
    if (g_xkb_keymap) xkb_keymap_unref(g_xkb_keymap);
    g_xkb_keymap = km;
    g_xkb_state = xkb_state_new(km);
}

static void kbd_enter(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf, struct wl_array *keys) {
    (void)d; (void)k; (void)s; (void)sf; (void)keys;
}
static void kbd_leave(void *d, struct wl_keyboard *k, uint32_t s, struct wl_surface *sf) {
    (void)d; (void)k; (void)s; (void)sf;
    g_kbd_rep_key = 0;
}
static void kbd_key(void *data, struct wl_keyboard *kbd, uint32_t serial, uint32_t time,
                    uint32_t key, uint32_t state) {
    (void)data; (void)kbd; (void)serial; (void)time;
    uint32_t kc = key + 8;
    if (state == WL_KEYBOARD_KEY_STATE_RELEASED) {
        if (g_kbd_rep_key == kc) g_kbd_rep_key = 0;
        return;
    }
    if (!g_ln_open || !g_xkb_state) return;
    xkb_keysym_t sym = xkb_state_key_get_one_sym(g_xkb_state, kc);
    char u8[16] = "";
    xkb_state_key_get_utf8(g_xkb_state, kc, u8, sizeof(u8));
    ln_handle_keysym(sym, u8);
    if (g_xkb_keymap && xkb_keymap_key_repeats(g_xkb_keymap, kc) && g_kbd_rate > 0) {
        g_kbd_rep_key = kc;
        g_kbd_rep_next = ln_now_sec() + (double)g_kbd_delay / 1000.0;
    }
}
static void kbd_mods(void *data, struct wl_keyboard *kbd, uint32_t serial,
                     uint32_t dep, uint32_t lat, uint32_t lock, uint32_t grp) {
    (void)data; (void)kbd; (void)serial;
    if (g_xkb_state) xkb_state_update_mask(g_xkb_state, dep, lat, lock, 0, 0, grp);
}
static void kbd_repeat_info(void *data, struct wl_keyboard *kbd, int32_t rate, int32_t delay) {
    (void)data; (void)kbd;
    g_kbd_rate = rate;
    g_kbd_delay = delay;
}

static const struct wl_keyboard_listener g_kbd_listener = {
    .keymap = kbd_keymap,
    .enter = kbd_enter,
    .leave = kbd_leave,
    .key = kbd_key,
    .modifiers = kbd_mods,
    .repeat_info = kbd_repeat_info,
};

#endif

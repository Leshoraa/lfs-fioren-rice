/*
 * battop — ultra-lightweight pure-C battery & power monitor TUI for Fioren LFS.
 *
 * Uses ANSI palette colors so it tracks underterm's live wallpaper theme,
 * renders flicker-free via a single frame buffer, and reads directly from
 * /sys/class/power_supply, /sys/class/hwmon, /sys/devices/system/cpu, and
 * /sys/power/suspend_stats with ZERO forks and ZERO root privileges.
 *
 * Keys: q / Esc quit · Space pause · r refresh · +/- interval (0.5s..5s)
 * CLI : battop [--once] [--interval <ms>]
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#define HIST_CAP 240
#define FRAME_BUF_CAP 65536

/* ANSI helpers (palette-aware, respects underterm live colors) */
#define A_RESET  "\033[0m"
#define A_BOLD   "\033[1m"
#define A_DIM    "\033[2m"
#define A_RED    "\033[31m"
#define A_GREEN  "\033[32m"
#define A_YELLOW "\033[33m"
#define A_BLUE   "\033[34m"
#define A_MAG    "\033[35m"
#define A_CYAN   "\033[36m"
#define A_WHITE  "\033[37m"
#define A_BRED   "\033[91m"
#define A_BGREEN "\033[92m"
#define A_BYEL   "\033[93m"
#define A_BCYAN  "\033[96m"

typedef struct {
    bool present;
    char dir[256];
    char name[32];
    char manufacturer[64];
    char model[64];
    char tech[32];
    char status[32];
    int  capacity;
    int  cycles;
    bool has_cycles;
    int  charge_limit;
    bool has_charge_limit;

    double voltage_v;
    double voltage_design_v;
    double current_a;
    double power_w;
    bool   has_energy_wh;
    double energy_now_wh;
    double energy_full_wh;
    double energy_design_wh;
    bool   has_charge_mah;
    double charge_now_mah;
    double charge_full_mah;
    double charge_design_mah;
    bool   has_health;
    double health_pct;
    double wear_pct;
    double bat_temp_c;
    bool   has_bat_temp;

    bool   ac_present;
    bool   ac_online;
    char   ac_name[32];

    /* System thermal & power context */
    int  cpu_c;
    bool has_cpu;
    int  gpu_c;
    bool has_gpu;
    int  nvme_c;
    bool has_nvme;
    char profile[32];
    char gov[32];
    char epp[32];
    int  boost;
    double cpu_mhz;

    /* Sleep / uptime */
    char   sleep_mode[16];
    long   susp_success;
    long   last_hw_sleep_s;
    double boot_s;
    double active_s;
} BatSnapshot;

typedef struct {
    double watts[HIST_CAP];
    int    cap_pct[HIST_CAP];
    int    count;
    int    head;
    double min_w;
    double max_w;
    double sum_w;
    double ema_w;
    int    samples;
} History;

static volatile sig_atomic_t g_stop = 0;
static volatile sig_atomic_t g_resized = 0;
static struct termios g_orig_termios;
static bool g_raw_mode = false;

static void on_sig(int sig) {
    if (sig == SIGWINCH) g_resized = 1;
    else g_stop = 1;
}

static void trim_inplace(char *s) {
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
}

static bool read_str(const char *path, char *out, size_t cap) {
    if (!cap) return false;
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t r = read(fd, out, cap - 1);
    close(fd);
    if (r <= 0) return false;
    out[r] = '\0';
    trim_inplace(out);
    return out[0] != '\0';
}

static bool read_ll(const char *path, long long *out) {
    char buf[64];
    if (!read_str(path, buf, sizeof(buf))) return false;
    char *end = NULL;
    errno = 0;
    long long v = strtoll(buf, &end, 10);
    if (errno != 0 || end == buf) return false;
    *out = v;
    return true;
}

static double clk_sec(clockid_t id) {
    struct timespec ts;
    if (clock_gettime(id, &ts) != 0) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static bool is_system_battery_dir(const char *dir) {
    char p[320], val[32];
    snprintf(p, sizeof(p), "%s/type", dir);
    if (!read_str(p, val, sizeof(val)) || strcmp(val, "Battery") != 0)
        return false;
    /* Ignore Bluetooth/HID peripheral batteries (mouse, keyboard, headset). */
    snprintf(p, sizeof(p), "%s/scope", dir);
    if (read_str(p, val, sizeof(val)) && !strcmp(val, "Device"))
        return false;
    snprintf(p, sizeof(p), "%s/capacity", dir);
    return access(p, R_OK) == 0;
}

static bool find_battery_dir(char *out, size_t cap, char *name_out, size_t ncap) {
    static const char *const cands[] = { "BATT", "BAT0", "BAT1", "CMB0", "macsmc-battery", NULL };
    for (int i = 0; cands[i]; i++) {
        char dpath[256];
        snprintf(dpath, sizeof(dpath), "/sys/class/power_supply/%s", cands[i]);
        if (is_system_battery_dir(dpath)) {
            snprintf(out, cap, "%s", dpath);
            snprintf(name_out, ncap, "%s", cands[i]);
            return true;
        }
    }
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char dpath[256];
        snprintf(dpath, sizeof(dpath), "/sys/class/power_supply/%.63s", de->d_name);
        if (is_system_battery_dir(dpath)) {
            snprintf(out, cap, "%s", dpath);
            snprintf(name_out, ncap, "%.31s", de->d_name);
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static void read_temps_and_cpu(BatSnapshot *s) {
    DIR *d = opendir("/sys/class/hwmon");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char np[256], nm[64];
            snprintf(np, sizeof(np), "/sys/class/hwmon/%.63s/name", de->d_name);
            if (!read_str(np, nm, sizeof(nm))) continue;
            int kind = 0;
            if (!strcmp(nm, "k10temp") || !strcmp(nm, "coretemp") || !strcmp(nm, "zenpower") ||
                !strcmp(nm, "thinkpad") || !strcmp(nm, "dell_smm")) kind = 1;
            else if (!strcmp(nm, "amdgpu") || !strcmp(nm, "i915") || !strcmp(nm, "xe") ||
                     !strcmp(nm, "nouveau") || !strcmp(nm, "radeon")) kind = 2;
            else if (!strcmp(nm, "nvme")) kind = 3;
            else if (!strncmp(nm, "BAT", 3) || !strcmp(nm, "acpitz")) kind = 4;
            else continue;

            char hdir[256];
            snprintf(hdir, sizeof(hdir), "/sys/class/hwmon/%.63s", de->d_name);
            DIR *hd = opendir(hdir);
            if (!hd) continue;
            struct dirent *hde;
            while ((hde = readdir(hd))) {
                if (strncmp(hde->d_name, "temp", 4) != 0) continue;
                size_t nl = strlen(hde->d_name);
                if (nl < 10 || strcmp(hde->d_name + nl - 6, "_input") != 0) continue;
                char tp[320];
                snprintf(tp, sizeof(tp), "%s/%.63s", hdir, hde->d_name);
                long long mv = 0;
                if (!read_ll(tp, &mv) || mv <= 0 || mv > 200000) continue;
                int c = (int)(mv / 1000);
                if (kind == 1) { s->has_cpu = true; if (c > s->cpu_c) s->cpu_c = c; }
                else if (kind == 2) { s->has_gpu = true; if (c > s->gpu_c) s->gpu_c = c; }
                else if (kind == 3) { s->has_nvme = true; if (c > s->nvme_c) s->nvme_c = c; }
                else if (kind == 4 && !s->has_bat_temp) {
                    s->has_bat_temp = true;
                    s->bat_temp_c = (double)mv / 1000.0;
                }
            }
            closedir(hd);
        }
        closedir(d);
    }
    if (!s->has_cpu) {
        long long mv = 0;
        if (read_ll("/sys/class/thermal/thermal_zone0/temp", &mv) && mv > 0 && mv < 200000) {
            s->has_cpu = true;
            s->cpu_c = (int)(mv / 1000);
        }
    }

    (void)read_str("/sys/firmware/acpi/platform_profile", s->profile, sizeof(s->profile));
    (void)read_str("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", s->gov, sizeof(s->gov));
    (void)read_str("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference", s->epp, sizeof(s->epp));
    long long bv = -1;
    if (read_ll("/sys/devices/system/cpu/cpufreq/boost", &bv)) {
        s->boost = (int)bv;
    } else if (read_ll("/sys/devices/system/cpu/intel_pstate/no_turbo", &bv)) {
        /* Intel P-state exposes inverted no_turbo (0 = turbo on, 1 = turbo off). */
        s->boost = (bv == 0) ? 1 : 0;
    } else {
        s->boost = -1;
    }

    /* Average live CPU frequency across online cores */
    double fsum = 0.0;
    int fcnt = 0;
    for (int i = 0; i < 128; i++) {
        char fp[128];
        snprintf(fp, sizeof(fp), "/sys/devices/system/cpu/cpu%d/cpufreq/scaling_cur_freq", i);
        long long khz = 0;
        if (!read_ll(fp, &khz)) {
            if (i == 0) break;
            continue;
        }
        if (khz > 0) { fsum += (double)khz / 1000.0; fcnt++; }
    }
    if (fcnt > 0) s->cpu_mhz = fsum / fcnt;
}

static void sample_battery(BatSnapshot *s) {
    memset(s, 0, sizeof(*s));
    snprintf(s->status, sizeof(s->status), "Unknown");
    snprintf(s->profile, sizeof(s->profile), "?");
    snprintf(s->gov, sizeof(s->gov), "?");
    snprintf(s->epp, sizeof(s->epp), "?");
    snprintf(s->ac_name, sizeof(s->ac_name), "AC");
    snprintf(s->sleep_mode, sizeof(s->sleep_mode), "sleep");

    /* Detect active kernel sleep mode from /sys/power/mem_sleep (e.g. [s2idle] or [deep]) */
    {
        char msbuf[128];
        if (read_str("/sys/power/mem_sleep", msbuf, sizeof(msbuf))) {
            char *lb = strchr(msbuf, '[');
            char *rb = lb ? strchr(lb + 1, ']') : NULL;
            if (lb && rb && rb > lb + 1) {
                size_t n = (size_t)(rb - lb - 1);
                if (n >= sizeof(s->sleep_mode)) n = sizeof(s->sleep_mode) - 1;
                memcpy(s->sleep_mode, lb + 1, n);
                s->sleep_mode[n] = '\0';
            }
        }
    }

    /* Check all AC / USB-C PD power adapters (do not stop on first offline Mains). */
    DIR *psd = opendir("/sys/class/power_supply");
    if (psd) {
        struct dirent *de;
        while ((de = readdir(psd))) {
            if (de->d_name[0] == '.') continue;
            char tp[256], tv[32];
            snprintf(tp, sizeof(tp), "/sys/class/power_supply/%.63s/type", de->d_name);
            if (!read_str(tp, tv, sizeof(tv))) continue;
            if (strcmp(tv, "Mains") != 0 && strncmp(tv, "USB", 3) != 0) continue;
            char op[256];
            long long on = 0;
            snprintf(op, sizeof(op), "/sys/class/power_supply/%.63s/online", de->d_name);
            bool is_on = (read_ll(op, &on) && on == 1);
            if (!s->ac_present || (is_on && !s->ac_online)) {
                snprintf(s->ac_name, sizeof(s->ac_name), "%.31s", de->d_name);
                s->ac_present = true;
            }
            if (is_on) s->ac_online = true;
        }
        closedir(psd);
    }

    s->present = find_battery_dir(s->dir, sizeof(s->dir), s->name, sizeof(s->name));
    if (s->present) {
        char p[320];
        long long v = 0;

        snprintf(p, sizeof(p), "%s/manufacturer", s->dir);
        (void)read_str(p, s->manufacturer, sizeof(s->manufacturer));
        snprintf(p, sizeof(p), "%s/model_name", s->dir);
        (void)read_str(p, s->model, sizeof(s->model));
        snprintf(p, sizeof(p), "%s/technology", s->dir);
        (void)read_str(p, s->tech, sizeof(s->tech));
        snprintf(p, sizeof(p), "%s/status", s->dir);
        (void)read_str(p, s->status, sizeof(s->status));

        snprintf(p, sizeof(p), "%s/capacity", s->dir);
        if (read_ll(p, &v)) s->capacity = (int)v;
        snprintf(p, sizeof(p), "%s/cycle_count", s->dir);
        if (read_ll(p, &v) && v >= 0) { s->cycles = (int)v; s->has_cycles = true; }
        snprintf(p, sizeof(p), "%s/charge_control_end_threshold", s->dir);
        if (read_ll(p, &v) && v > 0 && v <= 100) {
            s->has_charge_limit = true;
            s->charge_limit = (int)v;
        }
        snprintf(p, sizeof(p), "%s/temp", s->dir);
        if (read_ll(p, &v) && v > 0 && v < 1500) {
            s->has_bat_temp = true;
            s->bat_temp_c = (double)v / 10.0;
        }

        snprintf(p, sizeof(p), "%s/voltage_now", s->dir);
        if (read_ll(p, &v)) s->voltage_v = (double)v * 1e-6;
        snprintf(p, sizeof(p), "%s/voltage_min_design", s->dir);
        if (read_ll(p, &v)) s->voltage_design_v = (double)v * 1e-6;
        if (s->voltage_design_v <= 0.1) s->voltage_design_v = s->voltage_v;

        long long pw_uw = 0, cur_ua = 0;
        bool has_pw = false, has_cur = false;
        snprintf(p, sizeof(p), "%s/power_now", s->dir);
        if (read_ll(p, &pw_uw)) { has_pw = true; s->power_w = fabs((double)pw_uw) * 1e-6; }
        snprintf(p, sizeof(p), "%s/current_now", s->dir);
        if (read_ll(p, &cur_ua)) { has_cur = true; s->current_a = fabs((double)cur_ua) * 1e-6; }

        if (!has_pw && has_cur && s->voltage_v > 0.1)
            s->power_w = s->current_a * s->voltage_v;
        else if (has_pw && !has_cur && s->voltage_v > 0.1)
            s->current_a = s->power_w / s->voltage_v;

        /* Prefer energy_* (µWh), fall back to charge_* (µAh) * voltage_min_design */
        long long en = 0, ef = 0, ed = 0;
        snprintf(p, sizeof(p), "%s/energy_now", s->dir);
        bool has_e = read_ll(p, &en);
        snprintf(p, sizeof(p), "%s/energy_full", s->dir);
        has_e = has_e && read_ll(p, &ef);
        snprintf(p, sizeof(p), "%s/energy_full_design", s->dir);
        bool has_ed = read_ll(p, &ed);

        if (has_e && ef > 0) {
            s->has_energy_wh = true;
            s->energy_now_wh = (double)en * 1e-6;
            s->energy_full_wh = (double)ef * 1e-6;
            s->energy_design_wh = has_ed && ed > 0 ? (double)ed * 1e-6 : s->energy_full_wh;
            if (s->voltage_design_v > 0.1) {
                s->has_charge_mah = true;
                s->charge_now_mah = (s->energy_now_wh / s->voltage_design_v) * 1000.0;
                s->charge_full_mah = (s->energy_full_wh / s->voltage_design_v) * 1000.0;
                s->charge_design_mah = (s->energy_design_wh / s->voltage_design_v) * 1000.0;
            }
        } else {
            long long cn = 0, cf = 0, cd = 0;
            snprintf(p, sizeof(p), "%s/charge_now", s->dir);
            bool has_c = read_ll(p, &cn);
            snprintf(p, sizeof(p), "%s/charge_full", s->dir);
            has_c = has_c && read_ll(p, &cf) && cf > 0;
            snprintf(p, sizeof(p), "%s/charge_full_design", s->dir);
            bool has_cd = read_ll(p, &cd);
            if (has_c) {
                s->has_charge_mah = true;
                s->charge_now_mah = (double)cn * 1e-3;
                s->charge_full_mah = (double)cf * 1e-3;
                s->charge_design_mah = has_cd && cd > 0 ? (double)cd * 1e-3 : s->charge_full_mah;
                if (s->voltage_design_v > 0.1) {
                    s->has_energy_wh = true;
                    s->energy_now_wh = (s->charge_now_mah * 1e-3) * s->voltage_design_v;
                    s->energy_full_wh = (s->charge_full_mah * 1e-3) * s->voltage_design_v;
                    s->energy_design_wh = (s->charge_design_mah * 1e-3) * s->voltage_design_v;
                }
            }
        }

        if (s->has_energy_wh && s->energy_design_wh > 0.1 && s->energy_full_wh > 0.0) {
            s->has_health = true;
            s->health_pct = (s->energy_full_wh / s->energy_design_wh) * 100.0;
            if (s->health_pct > 100.0) s->health_pct = 100.0;
            s->wear_pct = 100.0 - s->health_pct;
            if (s->wear_pct < 0.0) s->wear_pct = 0.0;
        } else if (s->has_charge_mah && s->charge_design_mah > 1.0 && s->charge_full_mah > 0.0) {
            s->has_health = true;
            s->health_pct = (s->charge_full_mah / s->charge_design_mah) * 100.0;
            if (s->health_pct > 100.0) s->health_pct = 100.0;
            s->wear_pct = 100.0 - s->health_pct;
            if (s->wear_pct < 0.0) s->wear_pct = 0.0;
        }
    }

    read_temps_and_cpu(s);

    long long ss = 0, hw_us = 0;
    if (read_ll("/sys/power/suspend_stats/success", &ss)) s->susp_success = (long)ss;
    if (read_ll("/sys/power/suspend_stats/last_hw_sleep", &hw_us)) s->last_hw_sleep_s = (long)(hw_us / 1000000LL);
    s->boot_s = clk_sec(CLOCK_BOOTTIME);
    s->active_s = clk_sec(CLOCK_MONOTONIC);
}

static void hist_push(History *h, double watts, int cap_pct) {
    h->watts[h->head] = watts;
    h->cap_pct[h->head] = cap_pct;
    h->head = (h->head + 1) % HIST_CAP;
    if (h->count < HIST_CAP) h->count++;

    if (h->samples == 0) {
        h->min_w = watts;
        h->max_w = watts;
        h->ema_w = watts;
    } else {
        if (watts < h->min_w) h->min_w = watts;
        if (watts > h->max_w) h->max_w = watts;
        h->ema_w = h->ema_w * 0.72 + watts * 0.28;
    }
    h->sum_w += watts;
    h->samples++;
}

static double hist_at(const History *h, int idx_from_oldest) {
    if (h->count <= 0 || idx_from_oldest < 0 || idx_from_oldest >= h->count) return 0.0;
    int start = (h->head - h->count + HIST_CAP) % HIST_CAP;
    return h->watts[(start + idx_from_oldest) % HIST_CAP];
}

/* Frame buffer builder */
typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} FBuf;

static void fb_printf(FBuf *fb, const char *fmt, ...) {
    if (fb->len + 1 >= fb->cap) return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(fb->data + fb->len, fb->cap - fb->len, fmt, ap);
    va_end(ap);
    if (n > 0) {
        size_t add = (size_t)n;
        if (fb->len + add >= fb->cap) fb->len = fb->cap - 1;
        else fb->len += add;
    }
}

static void fb_repeat(FBuf *fb, const char *utf8, int n) {
    for (int i = 0; i < n; i++) fb_printf(fb, "%s", utf8);
}

static void fmt_dur(long sec, char *out, size_t cap) {
    if (sec < 0) sec = 0;
    long d = sec / 86400; sec %= 86400;
    long h = sec / 3600;  sec %= 3600;
    long m = sec / 60;
    if (d > 0) snprintf(out, cap, "%ldd %ldh %02ldm", d, h, m);
    else if (h > 0) snprintf(out, cap, "%ldh %02ldm", h, m);
    else snprintf(out, cap, "%ldm %02lds", m, sec % 60);
}

static const char *status_color(const BatSnapshot *s) {
    if (!strcmp(s->status, "Charging")) return A_BGREEN;
    if (!strcmp(s->status, "Full") || !strcmp(s->status, "Not charging")) return A_BCYAN;
    if (s->capacity <= 15) return A_BRED;
    if (s->capacity <= 30) return A_BYEL;
    return A_GREEN;
}

static const char *health_color(double pct) {
    if (pct >= 80.0) return A_BGREEN;
    if (pct >= 60.0) return A_BYEL;
    return A_BRED;
}

/* Encode one Braille cell (2 cols x 4 rows) into UTF-8 */
static void fb_braille(FBuf *fb, uint8_t mask) {
    uint32_t cp = 0x2800U | mask;
    char u[4];
    u[0] = (char)(0xE0 | ((cp >> 12) & 0x0F));
    u[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    u[2] = (char)(0x80 | (cp & 0x3F));
    u[3] = '\0';
    fb_printf(fb, "%s", u);
}

static void render_watt_graph(FBuf *fb, const History *h, int inner_w, int rows, const char *col_ansi) {
    int y_lbl_w = 7; /* e.g. "24.0W │" */
    int chart_cols = inner_w - y_lbl_w - 2;
    if (chart_cols < 12) chart_cols = 12;
    int sub_x_max = chart_cols * 2;
    int sub_y_max = rows * 4;

    double ymax = 12.0;
    for (int i = 0; i < h->count; i++) {
        double v = hist_at(h, i);
        if (v > ymax) ymax = v;
    }
    ymax = ceil((ymax * 1.15) / 2.0) * 2.0;
    if (ymax < 5.0) ymax = 5.0;

    static const uint8_t bit_l[4] = { 0x01, 0x02, 0x04, 0x40 };
    static const uint8_t bit_r[4] = { 0x08, 0x10, 0x20, 0x80 };

    for (int r = 0; r < rows; r++) {
        if (r == 0) fb_printf(fb, "  " A_DIM "%4.1fW " A_RESET "│", ymax);
        else if (r == rows / 2) fb_printf(fb, "  " A_DIM "%4.1fW " A_RESET "│", ymax * 0.5);
        else if (r == rows - 1) fb_printf(fb, "  " A_DIM " 0.0W " A_RESET "│");
        else fb_printf(fb, "        │");

        fb_printf(fb, "%s", col_ansi);
        for (int c = 0; c < chart_cols; c++) {
            uint8_t mask = 0;
            for (int side = 0; side < 2; side++) {
                int sx = c * 2 + side;
                /* Right-align history so newest sample sits on the right edge */
                int off_from_right = (sub_x_max - 1) - sx;
                int hidx = h->count - 1 - off_from_right;
                if (hidx < 0 || hidx >= h->count) continue;
                double wv = hist_at(h, hidx);
                int level = (int)lround((wv / ymax) * (double)(sub_y_max - 1));
                if (level < 0) level = 0;
                if (level >= sub_y_max) level = sub_y_max - 1;
                for (int dy = 0; dy < 4; dy++) {
                    int sy_from_bottom = (rows - 1 - r) * 4 + (3 - dy);
                    if (sy_from_bottom <= level)
                        mask |= (side == 0 ? bit_l[dy] : bit_r[dy]);
                }
            }
            if (mask == 0 && r == rows - 1) fb_printf(fb, A_DIM "·" A_RESET "%s", col_ansi);
            else fb_braille(fb, mask);
        }
        fb_printf(fb, A_RESET "\r\n");
    }
    fb_printf(fb, "        └");
    fb_repeat(fb, "─", chart_cols);
    fb_printf(fb, "\r\n");
}

static void render_frame(const BatSnapshot *s, const History *h, int cols, int rows,
                         int interval_ms, bool paused, bool tty_mode) {
    static char buf[FRAME_BUF_CAP];
    FBuf fb = { .data = buf, .len = 0, .cap = sizeof(buf) };

    int w = cols > 0 ? cols : 84;
    if (w < 54) w = 54;
    if (w > 110) w = 110;
    int inner = w - 4;

    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    char tstr[16];
    strftime(tstr, sizeof(tstr), "%H:%M:%S", &tm);

    if (tty_mode) fb_printf(&fb, "\033[H\033[2J");

    /* Header */
    fb_printf(&fb, "\r\n  " A_BOLD A_BCYAN "battop" A_RESET);
    if (s->present) {
        fb_printf(&fb, "  " A_DIM "·" A_RESET "  " A_BOLD "%s %s" A_RESET " " A_DIM "(%s · %s)" A_RESET,
                  s->manufacturer[0] ? s->manufacturer : "Battery",
                  s->model[0] ? s->model : s->name,
                  s->tech[0] ? s->tech : "Li-ion", s->name);
    } else {
        fb_printf(&fb, "  " A_DIM "·" A_RESET "  " A_BYEL "No battery detected" A_RESET);
    }
    fb_printf(&fb, "   " A_DIM "%s%s" A_RESET "\r\n", tstr, paused ? "  [PAUSED]" : "");
    fb_printf(&fb, "  " A_DIM);
    fb_repeat(&fb, "─", inner);
    fb_printf(&fb, A_RESET "\r\n\r\n");

    if (s->present) {
        const char *scol = status_color(s);
        int bar_w = inner - 26;
        if (bar_w < 16) bar_w = 16;
        if (bar_w > 54) bar_w = 54;
        int filled = (s->capacity * bar_w + 50) / 100;
        if (filled < 0) filled = 0;
        if (filled > bar_w) filled = bar_w;

        /* Big battery gauge */
        fb_printf(&fb, "  " A_BOLD "%s%3d%%" A_RESET "  [", scol, s->capacity);
        fb_printf(&fb, "%s", scol);
        fb_repeat(&fb, "█", filled);
        fb_printf(&fb, A_DIM);
        fb_repeat(&fb, "░", bar_w - filled);
        fb_printf(&fb, A_RESET "]  " A_BOLD "%s%s" A_RESET "\r\n\r\n", scol, s->status);

        /* Power, Voltage, Current, ETA */
        double ref_w = (h->samples > 0 && h->ema_w > 0.25) ? h->ema_w : s->power_w;
        char eta[64] = "—";
        if (!strcmp(s->status, "Discharging") && ref_w > 0.25 && s->energy_now_wh > 0.0) {
            long sec = (long)((s->energy_now_wh / ref_w) * 3600.0);
            char d[32]; fmt_dur(sec, d, sizeof(d));
            snprintf(eta, sizeof(eta), "%s left", d);
        } else if (!strcmp(s->status, "Charging") && ref_w > 0.25 && s->energy_full_wh > s->energy_now_wh) {
            double target_wh = s->has_charge_limit
                ? s->energy_full_wh * ((double)s->charge_limit / 100.0)
                : s->energy_full_wh;
            double need_wh = target_wh > s->energy_now_wh ? (target_wh - s->energy_now_wh) : 0.0;
            if (need_wh > 0.05) {
                long sec = (long)((need_wh / ref_w) * 3600.0);
                char d[32]; fmt_dur(sec, d, sizeof(d));
                if (s->has_charge_limit && s->charge_limit < 100)
                    snprintf(eta, sizeof(eta), "%s to %d%% cap", d, s->charge_limit);
                else
                    snprintf(eta, sizeof(eta), "%s to full", d);
            } else {
                snprintf(eta, sizeof(eta), "at target");
            }
        } else if (!strcmp(s->status, "Not charging")) {
            snprintf(eta, sizeof(eta), s->has_charge_limit ? "held at %d%% cap" : "AC bypass", s->charge_limit);
        } else if (!strcmp(s->status, "Full")) {
            snprintf(eta, sizeof(eta), "charged");
        }

        double avg_w = h->samples > 0 ? (h->sum_w / h->samples) : s->power_w;
        fb_printf(&fb, "  " A_DIM "Power     :" A_RESET " " A_BOLD "%s%.2f W" A_RESET
                       "  " A_DIM "(avg %.2f W · min %.2f · peak %.2f)" A_RESET "\r\n",
                  scol, s->power_w, avg_w, h->min_w, h->max_w);
        fb_printf(&fb, "  " A_DIM "Electric  :" A_RESET " %.2f V " A_DIM "(design %.2f V)" A_RESET
                       "   ·   %.2f A   ·   " A_DIM "ETA:" A_RESET " " A_BOLD "%s" A_RESET "\r\n",
                  s->voltage_v, s->voltage_design_v, s->current_a, eta);

        /* Energy & Health */
        if (s->has_energy_wh && s->has_charge_mah) {
            fb_printf(&fb, "  " A_DIM "Energy    :" A_RESET " %.2f / %.2f Wh  " A_DIM "(%.0f / %.0f mAh · design %.2f Wh / %.0f mAh)" A_RESET "\r\n",
                      s->energy_now_wh, s->energy_full_wh,
                      s->charge_now_mah, s->charge_full_mah,
                      s->energy_design_wh, s->charge_design_mah);
        } else if (s->has_energy_wh) {
            fb_printf(&fb, "  " A_DIM "Energy    :" A_RESET " %.2f / %.2f Wh  " A_DIM "(design %.2f Wh)" A_RESET "\r\n",
                      s->energy_now_wh, s->energy_full_wh, s->energy_design_wh);
        } else if (s->has_charge_mah) {
            fb_printf(&fb, "  " A_DIM "Energy    :" A_RESET " %.0f / %.0f mAh  " A_DIM "(design %.0f mAh)" A_RESET "\r\n",
                      s->charge_now_mah, s->charge_full_mah, s->charge_design_mah);
        }
        fb_printf(&fb, "  " A_DIM "Health    :" A_RESET " ");
        if (s->has_health) {
            const char *hcol = health_color(s->health_pct);
            fb_printf(&fb, A_BOLD "%s%.1f%%" A_RESET " " A_DIM "(wear %.1f%%)" A_RESET,
                      hcol, s->health_pct, s->wear_pct);
        } else {
            fb_printf(&fb, A_DIM "N/A" A_RESET);
        }
        if (s->has_cycles)
            fb_printf(&fb, "   ·   " A_DIM "Cycles:" A_RESET " " A_BOLD "%d" A_RESET, s->cycles);
        if (s->has_charge_limit)
            fb_printf(&fb, "   ·   " A_DIM "Charge Cap:" A_RESET " " A_BCYAN "%d%%" A_RESET, s->charge_limit);
        fb_printf(&fb, "\r\n");

        /* Live Braille Wattage Graph (if terminal tall enough) */
        int graph_rows = (rows >= 26) ? 6 : ((rows >= 21) ? 4 : 0);
        if (graph_rows > 0 && tty_mode) {
            fb_printf(&fb, "\r\n  " A_DIM "Live Power Draw (Watts, %d samples · %.1fs/tick)" A_RESET "\r\n",
                      h->count, (double)interval_ms / 1000.0);
            render_watt_graph(&fb, h, inner, graph_rows, scol);
        }
    }

    /* System Thermal, Profile & s2idle Telemetry */
    fb_printf(&fb, "\r\n  " A_DIM);
    fb_repeat(&fb, "─", inner);
    fb_printf(&fb, A_RESET "\r\n");

    fb_printf(&fb, "  " A_DIM "Thermal   :" A_RESET);
    bool any_t = false;
    if (s->has_cpu) { fb_printf(&fb, " CPU " A_BOLD "%d°C" A_RESET, s->cpu_c); any_t = true; }
    if (s->has_gpu) { fb_printf(&fb, "%sGPU " A_BOLD "%d°C" A_RESET, any_t ? "  ·  " : " ", s->gpu_c); any_t = true; }
    if (s->has_bat_temp) { fb_printf(&fb, "%sBAT " A_BOLD "%.1f°C" A_RESET, any_t ? "  ·  " : " ", s->bat_temp_c); any_t = true; }
    if (s->has_nvme) { fb_printf(&fb, "%sNVMe " A_BOLD "%d°C" A_RESET, any_t ? "  ·  " : " ", s->nvme_c); any_t = true; }
    if (!any_t) fb_printf(&fb, " " A_DIM "N/A" A_RESET);
    fb_printf(&fb, "\r\n");

    fb_printf(&fb, "  " A_DIM "Power     :" A_RESET " profile=" A_BOLD "%s" A_RESET
                   "  gov=%s  epp=%s  boost=%s  cpu=%.0f MHz  %s=%s\r\n",
              s->profile, s->gov, s->epp,
              s->boost == 1 ? "on" : (s->boost == 0 ? "off" : "?"),
              s->cpu_mhz, s->ac_name, s->ac_online ? A_BGREEN "online" A_RESET : A_DIM "offline" A_RESET);

    char up_act[32], up_slp[32], hw_s[32];
    double slept_s = s->boot_s > s->active_s ? (s->boot_s - s->active_s) : 0.0;
    fmt_dur((long)s->active_s, up_act, sizeof(up_act));
    fmt_dur((long)slept_s, up_slp, sizeof(up_slp));
    fb_printf(&fb, "  " A_DIM "%-9s :" A_RESET " resumes=%ld", s->sleep_mode, s->susp_success);
    if (s->last_hw_sleep_s > 0) {
        fmt_dur(s->last_hw_sleep_s, hw_s, sizeof(hw_s));
        fb_printf(&fb, "  last_hw=%s", hw_s);
    }
    fb_printf(&fb, "  active=%s  slept=%s\r\n", up_act, up_slp);

    if (tty_mode) {
        fb_printf(&fb, "\r\n  " A_DIM "[q/Esc] quit   [Space] %s   [r] refresh   [+/-] %.1fs" A_RESET "\r\n",
                  paused ? "resume" : "pause", (double)interval_ms / 1000.0);
    }

    size_t off = 0;
    while (off < fb.len) {
        ssize_t wr = write(STDOUT_FILENO, fb.data + off, fb.len - off);
        if (wr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        off += (size_t)wr;
    }
}

static void enter_raw_tty(void) {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return;
    if (tcgetattr(STDIN_FILENO, &g_orig_termios) != 0) return;
    struct termios raw = g_orig_termios;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0) {
        g_raw_mode = true;
        const char *seq = "\033[?1049h\033[?25l";
        ssize_t w = write(STDOUT_FILENO, seq, strlen(seq));
        (void)w;
    }
}

static void leave_raw_tty(void) {
    if (!g_raw_mode) return;
    const char *seq = "\033[?25h\033[?1049l";
    ssize_t w = write(STDOUT_FILENO, seq, strlen(seq));
    (void)w;
    tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_termios);
    g_raw_mode = false;
}

static void get_term_size(int *cols, int *rows) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col > 0 && ws.ws_row > 0) {
        *cols = ws.ws_col;
        *rows = ws.ws_row;
    } else {
        *cols = 84;
        *rows = 24;
    }
}

int main(int argc, char **argv) {
    bool once = false;
    int interval_ms = 1000;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--once") || !strcmp(argv[i], "-1")) once = true;
        else if ((!strcmp(argv[i], "--interval") || !strcmp(argv[i], "-i")) && i + 1 < argc) {
            interval_ms = atoi(argv[++i]);
            if (interval_ms < 250) interval_ms = 250;
            if (interval_ms > 10000) interval_ms = 10000;
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("Usage: battop [--once] [--interval <ms>]\n");
            return 0;
        }
    }

    BatSnapshot snap;
    History hist;
    memset(&hist, 0, sizeof(hist));

    if (once || !isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        sample_battery(&snap);
        hist_push(&hist, snap.power_w, snap.capacity);
        render_frame(&snap, &hist, 84, 24, interval_ms, false, false);
        return 0;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGWINCH, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    enter_raw_tty();
    atexit(leave_raw_tty);

    bool paused = false;
    bool need_sample = true;
    bool need_draw = true;
    double next_sample_t = 0.0;

    while (!g_stop) {
        double now = clk_sec(CLOCK_MONOTONIC);
        if (g_resized) {
            g_resized = 0;
            need_draw = true;
        }
        if (need_sample || (!paused && now >= next_sample_t)) {
            sample_battery(&snap);
            hist_push(&hist, snap.power_w, snap.capacity);
            next_sample_t = now + (double)interval_ms / 1000.0;
            need_sample = false;
            need_draw = true;
        }
        if (need_draw) {
            int cols = 84, rows = 24;
            get_term_size(&cols, &rows);
            render_frame(&snap, &hist, cols, rows, interval_ms, paused, true);
            need_draw = false;
        }

        int wait_ms = paused ? 500 : (int)ceil((next_sample_t - clk_sec(CLOCK_MONOTONIC)) * 1000.0);
        if (wait_ms < 20) wait_ms = 20;
        if (wait_ms > 500) wait_ms = 500;

        struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr > 0 && (pfd.revents & POLLIN)) {
            char ch = 0;
            while (read(STDIN_FILENO, &ch, 1) == 1) {
                if (ch == 'q' || ch == 'Q' || ch == 27 || ch == 3) {
                    g_stop = 1;
                    break;
                } else if (ch == ' ') {
                    paused = !paused;
                    if (!paused) next_sample_t = clk_sec(CLOCK_MONOTONIC);
                    need_draw = true;
                } else if (ch == 'r' || ch == 'R') {
                    need_sample = true;
                } else if (ch == '+' || ch == '=') {
                    if (interval_ms > 500) interval_ms = (interval_ms == 1000) ? 500 : interval_ms / 2;
                    next_sample_t = clk_sec(CLOCK_MONOTONIC);
                    need_draw = true;
                } else if (ch == '-' || ch == '_') {
                    if (interval_ms < 5000) interval_ms = (interval_ms < 1000) ? 1000 : (interval_ms == 1000 ? 2000 : 5000);
                    need_draw = true;
                }
            }
        }
    }

    leave_raw_tty();
    return 0;
}

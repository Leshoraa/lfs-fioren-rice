/*
 * fioren-suspend — pure-C11 root suspend/resume helper for Fioren LFS.
 *
 * Portable across x86_64 Linux laptops & desktops (with automatic AMD s2idle hardening):
 *   - Dynamically detects laptop chassis & AMD s2idle wakeup bugs (USB/HDA + PCIe bridge
 *     + matching /proc/acpi/wakeup entry + battery wakeups) without hardcoded PCI slots
 *   - Serializes concurrent suspend requests cleanly (stale-PID safe)
 *   - Cancels any still-running post-resume settle helper before a rapid second suspend
 *   - Re-suspends automatically if woken spuriously while lid is closed (no external display)
 *   - Coordinates power profile restore via shared flock with fioren-keeper
 *   - Restores charge threshold, CPU min_freq, keyboard backlight, and signals fioren-numpad
 *     directly via /proc if installed (zero shell / pkill forks).
 *
 * Usage:
 *   doas /usr/local/sbin/fioren-suspend          (suspend, root only, zero args)
 *   /usr/local/sbin/fioren-suspend --check       (read-only hardware/state diagnostics)
 */
#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifdef SUSP_TEST_MODE
static const char *g_root = "";
static char *tpath(char *buf, size_t cap, const char *p) {
    if (g_root && g_root[0])
        snprintf(buf, cap, "%s%s", g_root, p);
    else
        snprintf(buf, cap, "%s", p);
    return buf;
}
#define P(buf, p) tpath((buf), sizeof(buf), (p))
#else
#define P(buf, p) (snprintf((buf), sizeof(buf), "%s", (p)), (buf))
#endif

#define LOCK_DIR            "/run/fioren-suspend.lock"
#define LOCK_PID_FILE       "/run/fioren-suspend.lock/pid"
#define RESUME_PID_FILE     "/run/fioren-suspend-resume.pid"
#define LAST_RESUME_FILE    "/run/fioren-last-resume"
#define LOG_FILE            "/var/log/fioren-suspend.log"
#define KEEPER_RUN_DIR      "/run/fioren-keeper"
#define KEEPER_POWER_LOCK   "/run/fioren-keeper/power.lock"
#define KEEPER_THERM_SAVED  "/run/fioren-keeper/thermal-saved"
#define CHARGE_LIMIT_CONF   "/etc/fioren-charge-limit"
#define POWER_PROFILE_CONF  "/etc/fioren-power-profile"
#define KBD_BACKLIGHT_CONF  "/etc/fioren-kbd-backlight"
#define NUMPAD_PID_FILE     "/run/fioren-numpad.pid"
#define POWER_STATE_PATH    "/sys/power/state"
#define LAST_HW_SLEEP_PATH  "/sys/power/suspend_stats/last_hw_sleep"
#define ACPI_WAKEUP_PATH    "/proc/acpi/wakeup"

static bool g_owns_lock = false;
static volatile sig_atomic_t g_stop_req = 0;

static void on_term_signal(int sig) {
    (void)sig;
    g_stop_req = 1;
}

static bool write_all_fd(int fd, const void *buf, size_t len) {
    const unsigned char *p = (const unsigned char *)buf;
    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        p += (size_t)w;
        len -= (size_t)w;
    }
    return true;
}

static bool write_text_file(const char *path, const char *text) {
    int fd = open(path, O_WRONLY | O_TRUNC | O_CLOEXEC);
    if (fd < 0) return false;
    bool ok = write_all_fd(fd, text, strlen(text));
    if (close(fd) != 0) ok = false;
    return ok;
}

static bool write_new_file(const char *path, const char *text, mode_t mode) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    bool ok = write_all_fd(fd, text, strlen(text));
    if (close(fd) != 0) ok = false;
    return ok;
}

static bool read_line_trimmed(const char *path, char *out, size_t cap) {
    if (!out || cap == 0) return false;
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t used = 0;
    while (used + 1 < cap) {
        ssize_t r = read(fd, out + used, cap - 1 - used);
        if (r < 0) {
            if (errno == EINTR) continue;
            close(fd);
            out[0] = '\0';
            return false;
        }
        if (r == 0) break;
        used += (size_t)r;
        if (memchr(out, '\n', used)) break;
    }
    close(fd);
    out[used] = '\0';
    char *nl = strpbrk(out, "\r\n");
    if (nl) *nl = '\0';
    char *s = out;
    while (*s == ' ' || *s == '\t') s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == ' ' || out[n - 1] == '\t')) out[--n] = '\0';
    return n > 0;
}

static bool parse_long_strict(const char *s, long *out) {
    if (!s || !*s) return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0') return false;
    *out = v;
    return true;
}

static bool sleep_interruptible_ms(int ms) {
    struct timespec req;
    req.tv_sec = ms / 1000;
    req.tv_nsec = (long)(ms % 1000) * 1000000L;
    struct timespec rem = {0, 0};
    while (nanosleep(&req, &rem) < 0) {
        if (errno != EINTR) return false;
        if (g_stop_req) return false;
        req = rem;
    }
    return !g_stop_req;
}

static void rotate_log_if_large(const char *log_path) {
    struct stat st;
    if (lstat(log_path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 65536)
        return;
    if (st.st_size > 1024 * 1024) /* cap memory read */
        st.st_size = 1024 * 1024;

    int fd = open(log_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    size_t sz = (size_t)st.st_size;
    char *buf = malloc(sz + 1);
    if (!buf) {
        close(fd);
        return;
    }
    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, buf + got, sz - got);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    buf[got] = '\0';

    /* Keep last 200 lines */
    int lines = 0;
    size_t start = got;
    while (start > 0) {
        start--;
        if (buf[start] == '\n' && start + 1 < got) {
            if (++lines >= 200) {
                start++;
                break;
            }
        }
    }

    char tmp[PATH_MAX + 32];
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", log_path, (long)getpid()) >= sizeof(tmp)) {
        free(buf);
        return;
    }
    int tfd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (tfd >= 0) {
        bool ok = write_all_fd(tfd, buf + start, got - start);
        if (close(tfd) == 0 && ok) {
            if (rename(tmp, log_path) != 0)
                unlink(tmp);
        } else {
            unlink(tmp);
        }
    }
    free(buf);
}

static void log_susp(const char *fmt, ...) {
    char lp[PATH_MAX];
    P(lp, LOG_FILE);
    rotate_log_if_large(lp);

    time_t now = time(NULL);
    struct tm tm_buf;
    char ts[32] = "0";
    if (localtime_r(&now, &tm_buf))
        strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm_buf);

    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    char line[600];
    int n = snprintf(line, sizeof(line), "%s %s\n", ts, msg);
    if (n <= 0) return;

    int fd = open(lp, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd >= 0) {
        (void)write_all_fd(fd, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
        close(fd);
    }
}

static bool pid_matches_comm_prefix(pid_t pid, const char *prefix) {
    if (pid <= 1) return false;
    char cp[64], comm[64];
    snprintf(cp, sizeof(cp), "/proc/%ld/comm", (long)pid);
    if (!read_line_trimmed(cp, comm, sizeof(comm)))
        return false;
    return strncmp(comm, prefix, strlen(prefix)) == 0;
}

static void cleanup_lock(void) {
    if (!g_owns_lock) return;
    char pf[PATH_MAX], ld[PATH_MAX];
    P(pf, LOCK_PID_FILE);
    P(ld, LOCK_DIR);
    unlink(pf);
    rmdir(ld);
    g_owns_lock = false;
}

static void cancel_prev_resume_helper(void) {
    char rp[PATH_MAX], buf[32];
    P(rp, RESUME_PID_FILE);
    if (read_line_trimmed(rp, buf, sizeof(buf))) {
        long rpid = 0;
        if (parse_long_strict(buf, &rpid) && rpid > 1 && rpid != (long)getpid()) {
            if (pid_matches_comm_prefix((pid_t)rpid, "fioren-suspend") ||
                pid_matches_comm_prefix((pid_t)rpid, "suspend_test")) {
                (void)kill((pid_t)rpid, SIGTERM);
            }
        }
    }
    unlink(rp);
}

static bool acquire_lock(void) {
    char ld[PATH_MAX], pf[PATH_MAX];
    P(ld, LOCK_DIR);
    P(pf, LOCK_PID_FILE);

    if (mkdir(ld, 0755) == 0) {
        g_owns_lock = true;
        char pidbuf[32];
        snprintf(pidbuf, sizeof(pidbuf), "%ld\n", (long)getpid());
        (void)write_new_file(pf, pidbuf, 0644);
        return true;
    }
    if (errno != EEXIST)
        return false;

    bool stale = false;
    char buf[32];
    if (read_line_trimmed(pf, buf, sizeof(buf))) {
        long lpid = 0;
        if (!parse_long_strict(buf, &lpid) || lpid <= 1) {
            stale = true;
        } else if (kill((pid_t)lpid, 0) != 0 && errno == ESRCH) {
            stale = true;
        }
    } else {
        struct stat st;
        if (stat(ld, &st) == 0 && (time(NULL) - st.st_mtime) >= 5)
            stale = true;
    }

    if (!stale)
        return false;

    unlink(pf);
    rmdir(ld);
    if (mkdir(ld, 0755) == 0) {
        g_owns_lock = true;
        char pidbuf[32];
        snprintf(pidbuf, sizeof(pidbuf), "%ld\n", (long)getpid());
        (void)write_new_file(pf, pidbuf, 0644);
        return true;
    }
    return false;
}

static int read_configured_charge_limit(void) {
    char cp[PATH_MAX], buf[32];
    P(cp, CHARGE_LIMIT_CONF);
    long v = 80;
    if (read_line_trimmed(cp, buf, sizeof(buf)) && parse_long_strict(buf, &v) && v >= 20 && v <= 100)
        return (int)v;
    return 80;
}

static void apply_charge_limit(void) {
    int chg = read_configured_charge_limit();
    char val[16];
    snprintf(val, sizeof(val), "%d\n", chg);

    char ps_dir[PATH_MAX];
    P(ps_dir, "/sys/class/power_supply");
    DIR *d = opendir(ps_dir);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char th[PATH_MAX];
        if ((size_t)snprintf(th, sizeof(th), "%s/%s/charge_control_end_threshold", ps_dir, de->d_name) < sizeof(th)) {
            if (access(th, W_OK) == 0)
                (void)write_text_file(th, val);
        }
    }
    closedir(d);
}

static int read_cpu_temp_c(void) {
    int primary = 0;
    int fallback = 0;
    char hdir[PATH_MAX];
    P(hdir, "/sys/class/hwmon");
    DIR *d = opendir(hdir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "hwmon", 5) != 0) continue;
            char np[PATH_MAX], nm[64];
            if ((size_t)snprintf(np, sizeof(np), "%s/%s/name", hdir, de->d_name) >= sizeof(np))
                continue;
            if (!read_line_trimmed(np, nm, sizeof(nm)))
                continue;
            int tier = 0;
            if (strcmp(nm, "k10temp") == 0 || strcmp(nm, "coretemp") == 0 ||
                strcmp(nm, "zenpower") == 0 || strcmp(nm, "cpu_thermal") == 0)
                tier = 1;
            else if (strcmp(nm, "thinkpad") == 0 || strcmp(nm, "dell_smm") == 0 || strcmp(nm, "acpitz") == 0)
                tier = 2;
            else
                continue;
            char sub[PATH_MAX];
            if ((size_t)snprintf(sub, sizeof(sub), "%s/%s", hdir, de->d_name) >= sizeof(sub))
                continue;
            DIR *sd = opendir(sub);
            if (!sd) continue;
            struct dirent *se;
            while ((se = readdir(sd)) != NULL) {
                size_t len = strlen(se->d_name);
                if (strncmp(se->d_name, "temp", 4) != 0 || len < 11 ||
                    strcmp(se->d_name + len - 6, "_input") != 0)
                    continue;
                char tp[PATH_MAX], val[32];
                if ((size_t)snprintf(tp, sizeof(tp), "%s/%s", sub, se->d_name) >= sizeof(tp))
                    continue;
                long mv = 0;
                if (read_line_trimmed(tp, val, sizeof(val)) && parse_long_strict(val, &mv) && mv > 0 && mv < 200000) {
                    int c = (int)(mv / 1000L);
                    if (tier == 1 && c > primary) primary = c;
                    else if (tier == 2 && c > fallback) fallback = c;
                }
            }
            closedir(sd);
        }
        closedir(d);
    }
    int best = primary > 0 ? primary : fallback;
    if (best <= 0) {
        char tz[PATH_MAX], val[32];
        P(tz, "/sys/class/thermal/thermal_zone0/temp");
        long mv = 0;
        if (read_line_trimmed(tz, val, sizeof(val)) && parse_long_strict(val, &mv) && mv > 0 && mv < 200000)
            best = (int)(mv / 1000L);
    }
    return best;
}

static bool token_in_words(const char *hay, const char *word) {
    size_t wlen = strlen(word);
    const char *p = hay;
    while ((p = strstr(p, word)) != NULL) {
        bool left_ok = (p == hay || isspace((unsigned char)p[-1]));
        bool right_ok = (p[wlen] == '\0' || isspace((unsigned char)p[wlen]));
        if (left_ok && right_ok) return true;
        p += wlen;
    }
    return false;
}

static void write_power_profile_sysfs(const char *acpi_p, const char *epp, const char *boost) {
    char p[PATH_MAX], line[64];

    P(p, "/sys/firmware/acpi/platform_profile");
    if (access(p, W_OK) == 0) {
        const char *chosen = acpi_p;
        if (strcmp(acpi_p, "quiet") == 0 || strcmp(acpi_p, "low-power") == 0) {
            char cp[PATH_MAX], choices[128];
            P(cp, "/sys/firmware/acpi/platform_profile_choices");
            if (read_line_trimmed(cp, choices, sizeof(choices))) {
                if (token_in_words(choices, acpi_p))
                    chosen = acpi_p;
                else if (token_in_words(choices, "quiet"))
                    chosen = "quiet";
                else if (token_in_words(choices, "low-power"))
                    chosen = "low-power";
            }
        }
        snprintf(line, sizeof(line), "%s\n", chosen);
        (void)write_text_file(p, line);
    }

    char cpu_root[PATH_MAX];
    P(cpu_root, "/sys/devices/system/cpu");
    DIR *d = opendir(cpu_root);
    if (d) {
        snprintf(line, sizeof(line), "%s\n", epp);
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)de->d_name[3]))
                continue;
            char ep[PATH_MAX];
            if ((size_t)snprintf(ep, sizeof(ep), "%s/%s/cpufreq/energy_performance_preference",
                                 cpu_root, de->d_name) < sizeof(ep)) {
                if (access(ep, W_OK) == 0)
                    (void)write_text_file(ep, line);
            }
        }
        closedir(d);
    }

    P(p, "/sys/devices/system/cpu/cpufreq/boost");
    if (access(p, W_OK) == 0) {
        snprintf(line, sizeof(line), "%s\n", boost);
        (void)write_text_file(p, line);
    } else {
        P(p, "/sys/devices/system/cpu/intel_pstate/no_turbo");
        if (access(p, W_OK) == 0) {
            const char *nt = (boost[0] == '1') ? "0\n" : "1\n";
            (void)write_text_file(p, nt);
        }
    }
}

static void restore_power_profile(void) {
    char kdir[PATH_MAX], plock[PATH_MAX], tsaved[PATH_MAX], pconf[PATH_MAX];
    P(kdir, KEEPER_RUN_DIR);
    P(plock, KEEPER_POWER_LOCK);
    P(tsaved, KEEPER_THERM_SAVED);
    P(pconf, POWER_PROFILE_CONF);

    (void)mkdir(kdir, 0755);

    int lfd = open(plock, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    bool locked = false;
    if (lfd >= 0) {
        for (int i = 0; i < 40; i++) { /* up to 2.0s */
            if (flock(lfd, LOCK_EX | LOCK_NB) == 0) {
                locked = true;
                break;
            }
            if (errno != EWOULDBLOCK && errno != EINTR) break;
            struct timespec ts = {0, 50000000L};
            nanosleep(&ts, NULL);
        }
    }

    if (access(tsaved, F_OK) == 0) {
        write_power_profile_sysfs("quiet", "power", "0");
    } else {
        char prof[64];
        if (read_line_trimmed(pconf, prof, sizeof(prof))) {
            if (strcmp(prof, "quiet") == 0 || strcmp(prof, "low-power") == 0 || strcmp(prof, "power") == 0)
                write_power_profile_sysfs("quiet", "power", "0");
            else if (strcmp(prof, "performance") == 0)
                write_power_profile_sysfs("performance", "performance", "1");
            else
                write_power_profile_sysfs("balanced", "balance_performance", "1");
        }
    }

    if (lfd >= 0) {
        if (locked) (void)flock(lfd, LOCK_UN);
        close(lfd);
    }

    char cpu_root[PATH_MAX];
    P(cpu_root, "/sys/devices/system/cpu");
    DIR *d = opendir(cpu_root);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)de->d_name[3]))
                continue;
            char minp[PATH_MAX], scalp[PATH_MAX], val[32];
            if ((size_t)snprintf(minp, sizeof(minp), "%s/%s/cpufreq/cpuinfo_min_freq", cpu_root, de->d_name) >= sizeof(minp))
                continue;
            if ((size_t)snprintf(scalp, sizeof(scalp), "%s/%s/cpufreq/scaling_min_freq", cpu_root, de->d_name) >= sizeof(scalp))
                continue;
            if (read_line_trimmed(minp, val, sizeof(val)) && access(scalp, W_OK) == 0) {
                char out[40];
                snprintf(out, sizeof(out), "%s\n", val);
                (void)write_text_file(scalp, out);
            }
        }
        closedir(d);
    }
}

#define MAX_WAKE_TARGETS 32
#define MAX_BRIDGE_BDFS  16

typedef struct {
    bool is_laptop;
    bool s2idle_active;
    char mem_sleep_mode[32];
    char sysfs_paths[MAX_WAKE_TARGETS][PATH_MAX];
    char sysfs_canon[MAX_WAKE_TARGETS][PATH_MAX];
    char sysfs_labels[MAX_WAKE_TARGETS][48];
    int  sysfs_count;
    char bridge_bdfs[MAX_BRIDGE_BDFS][32];
    int  bridge_count;
    char acpi_devs[MAX_BRIDGE_BDFS][16];
    bool acpi_enabled[MAX_BRIDGE_BDFS];
    int  acpi_count;
} WakeupPlan;

static bool is_system_battery_dir(const char *ps_root, const char *name) {
    if (!name || name[0] == '.' || strncmp(name, "hid-", 4) == 0)
        return false;
    char tp[PATH_MAX], buf[64];
    if ((size_t)snprintf(tp, sizeof(tp), "%s/%s/type", ps_root, name) >= sizeof(tp))
        return false;
    if (!read_line_trimmed(tp, buf, sizeof(buf)) || strcmp(buf, "Battery") != 0)
        return false;
    if ((size_t)snprintf(tp, sizeof(tp), "%s/%s/scope", ps_root, name) < sizeof(tp)) {
        if (read_line_trimmed(tp, buf, sizeof(buf)) && strcmp(buf, "Device") == 0)
            return false;
    }
    return true;
}

static bool detect_is_laptop(void) {
    char p[PATH_MAX];

    /* 1. ACPI lid switch present */
    P(p, "/proc/acpi/button/lid");
    DIR *d = opendir(p);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (de->d_name[0] != '.') {
                closedir(d);
                return true;
            }
        }
        closedir(d);
    }

    /* 2. System (non-HID) battery present */
    P(p, "/sys/class/power_supply");
    d = opendir(p);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (is_system_battery_dir(p, de->d_name)) {
                closedir(d);
                return true;
            }
        }
        closedir(d);
    }

    /* 3. SMBIOS chassis_type (8..11, 14, 30..32 = portable/laptop/convertible/tablet) */
    P(p, "/sys/class/dmi/id/chassis_type");
    char cbuf[32];
    long ctype = 0;
    if (read_line_trimmed(p, cbuf, sizeof(cbuf)) && parse_long_strict(cbuf, &ctype)) {
        switch (ctype) {
            case 8: case 9: case 10: case 11: case 14: case 30: case 31: case 32:
                return true;
            default:
                break;
        }
    }
    return false;
}

static bool looks_like_pci_bdf(const char *s) {
    if (!s || strlen(s) < 12) return false;
    return isxdigit((unsigned char)s[0]) && s[4] == ':' && s[7] == ':' && s[10] == '.';
}

static void wakeup_plan_add_sysfs(WakeupPlan *plan, const char *path, const char *label) {
    if (plan->sysfs_count >= MAX_WAKE_TARGETS) return;
    if (access(path, F_OK) != 0) return;

    char canon[PATH_MAX];
    if (!realpath(path, canon))
        snprintf(canon, sizeof(canon), "%s", path);

    for (int i = 0; i < plan->sysfs_count; i++) {
        if (strcmp(plan->sysfs_canon[i], canon) == 0)
            return;
    }
    int idx = plan->sysfs_count++;
    snprintf(plan->sysfs_paths[idx], sizeof(plan->sysfs_paths[idx]), "%s", path);
    snprintf(plan->sysfs_canon[idx], sizeof(plan->sysfs_canon[idx]), "%s", canon);
    snprintf(plan->sysfs_labels[idx], sizeof(plan->sysfs_labels[idx]), "%.47s", label);
}

static void wakeup_plan_add_bridge(WakeupPlan *plan, const char *bdf) {
    if (plan->bridge_count >= MAX_BRIDGE_BDFS) return;
    for (int i = 0; i < plan->bridge_count; i++) {
        if (strcmp(plan->bridge_bdfs[i], bdf) == 0)
            return;
    }
    snprintf(plan->bridge_bdfs[plan->bridge_count++], sizeof(plan->bridge_bdfs[0]), "%.31s", bdf);
}

static void discover_wakeup_plan(WakeupPlan *plan) {
    memset(plan, 0, sizeof(*plan));
    snprintf(plan->mem_sleep_mode, sizeof(plan->mem_sleep_mode), "unknown");

    plan->is_laptop = detect_is_laptop();

    char msp[PATH_MAX], msbuf[128];
    P(msp, "/sys/power/mem_sleep");
    if (read_line_trimmed(msp, msbuf, sizeof(msbuf))) {
        const char *lb = strchr(msbuf, '[');
        const char *rb = lb ? strchr(lb + 1, ']') : NULL;
        if (lb && rb && rb > lb + 1) {
            size_t len = (size_t)(rb - lb - 1);
            if (len >= sizeof(plan->mem_sleep_mode))
                len = sizeof(plan->mem_sleep_mode) - 1;
            memcpy(plan->mem_sleep_mode, lb + 1, len);
            plan->mem_sleep_mode[len] = '\0';
        }
        plan->s2idle_active = (strcmp(plan->mem_sleep_mode, "s2idle") == 0);
    }

    /* Desktops keep normal USB/PCI wakeups untouched. */
    if (!plan->is_laptop)
        return;

    /* 1. Laptop battery / EC wakeup sources (all laptop vendors) */
    char plat_dir[PATH_MAX];
    P(plat_dir, "/sys/bus/platform/devices");
    DIR *pd = opendir(plat_dir);
    if (pd) {
        struct dirent *de;
        while ((de = readdir(pd)) != NULL) {
            if (strncmp(de->d_name, "PNP0C0A:", 8) != 0) continue;
            char wp[PATH_MAX];
            if ((size_t)snprintf(wp, sizeof(wp), "%s/%s/power/wakeup", plat_dir, de->d_name) < sizeof(wp))
                wakeup_plan_add_sysfs(plan, wp, de->d_name);
        }
        closedir(pd);
    }

    char ps_dir[PATH_MAX];
    P(ps_dir, "/sys/class/power_supply");
    DIR *psd = opendir(ps_dir);
    if (psd) {
        struct dirent *de;
        while ((de = readdir(psd)) != NULL) {
            if (!is_system_battery_dir(ps_dir, de->d_name)) continue;
            char wp[PATH_MAX];
            if ((size_t)snprintf(wp, sizeof(wp), "%s/%s/device/power/wakeup", ps_dir, de->d_name) < sizeof(wp))
                wakeup_plan_add_sysfs(plan, wp, de->d_name);
        }
        closedir(psd);
    }

    /* 2. AMD s2idle spurious USB (0x0c03) / HDA (0x0403) + parent PCIe bridge (0x0604) */
    if (!plan->s2idle_active)
        return;

    char pci_dir[PATH_MAX];
    P(pci_dir, "/sys/bus/pci/devices");
    DIR *pcid = opendir(pci_dir);
    if (pcid) {
        struct dirent *de;
        while ((de = readdir(pcid)) != NULL) {
            if (!looks_like_pci_bdf(de->d_name)) continue;
            char vp[PATH_MAX], cp[PATH_MAX], vend[32], cls[32];
            if ((size_t)snprintf(vp, sizeof(vp), "%s/%s/vendor", pci_dir, de->d_name) >= sizeof(vp))
                continue;
            if ((size_t)snprintf(cp, sizeof(cp), "%s/%s/class", pci_dir, de->d_name) >= sizeof(cp))
                continue;
            if (!read_line_trimmed(vp, vend, sizeof(vend)) || strcasecmp(vend, "0x1022") != 0)
                continue;
            if (!read_line_trimmed(cp, cls, sizeof(cls)))
                continue;
            if (strncasecmp(cls, "0x0c03", 6) != 0 && strncasecmp(cls, "0x0403", 6) != 0)
                continue;

            char wp[PATH_MAX];
            if ((size_t)snprintf(wp, sizeof(wp), "%s/%s/power/wakeup", pci_dir, de->d_name) < sizeof(wp))
                wakeup_plan_add_sysfs(plan, wp, de->d_name);

            /* Resolve parent PCIe root bridge from canonical sysfs device tree */
            char dev_link[PATH_MAX], resolved[PATH_MAX];
            if ((size_t)snprintf(dev_link, sizeof(dev_link), "%s/%s", pci_dir, de->d_name) < sizeof(dev_link) &&
                realpath(dev_link, resolved) != NULL) {
                char *slash = strrchr(resolved, '/');
                if (slash && slash > resolved) {
                    *slash = '\0';
                    const char *pbdf = strrchr(resolved, '/');
                    pbdf = pbdf ? pbdf + 1 : resolved;
                    if (looks_like_pci_bdf(pbdf)) {
                        char pvp[PATH_MAX], pcp[PATH_MAX], pvend[32], pcls[32];
                        if ((size_t)snprintf(pvp, sizeof(pvp), "%s/vendor", resolved) < sizeof(pvp) &&
                            (size_t)snprintf(pcp, sizeof(pcp), "%s/class", resolved) < sizeof(pcp) &&
                            read_line_trimmed(pvp, pvend, sizeof(pvend)) && strcasecmp(pvend, "0x1022") == 0 &&
                            read_line_trimmed(pcp, pcls, sizeof(pcls)) && strncasecmp(pcls, "0x0604", 6) == 0) {
                            wakeup_plan_add_bridge(plan, pbdf);
                            char pwp[PATH_MAX];
                            if ((size_t)snprintf(pwp, sizeof(pwp), "%s/%s/power/wakeup", pci_dir, pbdf) < sizeof(pwp))
                                wakeup_plan_add_sysfs(plan, pwp, pbdf);
                        }
                    }
                }
            }
        }
        closedir(pcid);
    }

    /* 3. Match disabled AMD parent bridges against /proc/acpi/wakeup (e.g. GP17) */
    if (plan->bridge_count > 0) {
        char ap[PATH_MAX];
        P(ap, ACPI_WAKEUP_PATH);
        FILE *f = fopen(ap, "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                char dev[16];
                if (sscanf(line, " %15s", dev) != 1) continue;
                if (strcmp(dev, "Device") == 0) continue;
                for (int i = 0; i < plan->bridge_count; i++) {
                    char needle[48];
                    snprintf(needle, sizeof(needle), "pci:%s", plan->bridge_bdfs[i]);
                    if (strstr(line, needle) != NULL) {
                        bool dup = false;
                        for (int j = 0; j < plan->acpi_count; j++) {
                            if (strcmp(plan->acpi_devs[j], dev) == 0) { dup = true; break; }
                        }
                        if (!dup && plan->acpi_count < MAX_BRIDGE_BDFS) {
                            int idx = plan->acpi_count++;
                            snprintf(plan->acpi_devs[idx], sizeof(plan->acpi_devs[idx]), "%s", dev);
                            plan->acpi_enabled[idx] = (strstr(line, "*enabled") != NULL);
                        }
                        break;
                    }
                }
            }
            fclose(f);
        }
    }
}

static void disable_spurious_wakeups(void) {
    WakeupPlan plan;
    discover_wakeup_plan(&plan);

    for (int i = 0; i < plan.sysfs_count; i++) {
        if (access(plan.sysfs_paths[i], W_OK) == 0)
            (void)write_text_file(plan.sysfs_paths[i], "disabled\n");
    }

    if (plan.acpi_count > 0) {
        char ap[PATH_MAX];
        P(ap, ACPI_WAKEUP_PATH);
        if (access(ap, W_OK) == 0) {
            for (int i = 0; i < plan.acpi_count; i++) {
                if (plan.acpi_enabled[i]) {
                    char cmd[24];
                    snprintf(cmd, sizeof(cmd), "%s\n", plan.acpi_devs[i]);
                    (void)write_text_file(ap, cmd);
                }
            }
        }
    }
}

static bool contains_ci(const char *hay, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return true;
    for (; *hay; hay++) {
        if (strncasecmp(hay, needle, nlen) == 0)
            return true;
    }
    return false;
}

static bool lid_is_closed(void) {
    char ldir[PATH_MAX];
    P(ldir, "/proc/acpi/button/lid");
    DIR *d = opendir(ldir);
    if (!d) return false;
    struct dirent *de;
    bool closed = false;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char sp[PATH_MAX], line[128];
        if ((size_t)snprintf(sp, sizeof(sp), "%s/%s/state", ldir, de->d_name) >= sizeof(sp))
            continue;
        if (read_line_trimmed(sp, line, sizeof(line))) {
            closed = contains_ci(line, "closed");
            break;
        }
    }
    closedir(d);
    return closed;
}

static bool has_external_display(void) {
    char ddir[PATH_MAX];
    P(ddir, "/sys/class/drm");
    DIR *d = opendir(ddir);
    if (!d) return false;
    struct dirent *de;
    bool ext = false;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "card", 4) != 0 || !strchr(de->d_name, '-'))
            continue;
        if (strstr(de->d_name, "eDP") || strstr(de->d_name, "LVDS") || strstr(de->d_name, "DSI"))
            continue;
        char sp[PATH_MAX], st[64];
        if ((size_t)snprintf(sp, sizeof(sp), "%s/%s/status", ddir, de->d_name) >= sizeof(sp))
            continue;
        if (read_line_trimmed(sp, st, sizeof(st)) && strcmp(st, "connected") == 0) {
            ext = true;
            break;
        }
    }
    closedir(d);
    return ext;
}

typedef struct {
    char brightness_path[PATH_MAX];
    int  max_val;
    int  target_val;
} KbdBacklight;

static void discover_kbd_backlight(KbdBacklight *kb) {
    memset(kb, 0, sizeof(*kb));
    kb->max_val = 3;
    kb->target_val = 0;

    char ldir[PATH_MAX];
    P(ldir, "/sys/class/leds");
    DIR *d = opendir(ldir);
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            size_t len = strlen(de->d_name);
            if (len < 13 || strcmp(de->d_name + len - 13, "kbd_backlight") != 0)
                continue;
            char bp[PATH_MAX], mp[PATH_MAX], buf[32];
            if ((size_t)snprintf(bp, sizeof(bp), "%s/%s/brightness", ldir, de->d_name) >= sizeof(bp))
                continue;
            if (access(bp, R_OK) != 0)
                continue;
            snprintf(kb->brightness_path, sizeof(kb->brightness_path), "%s", bp);
            if ((size_t)snprintf(mp, sizeof(mp), "%s/%s/max_brightness", ldir, de->d_name) < sizeof(mp)) {
                long mv = 0;
                if (read_line_trimmed(mp, buf, sizeof(buf)) && parse_long_strict(buf, &mv) && mv >= 1 && mv <= 65535)
                    kb->max_val = (int)mv;
            }
            long cv = 0;
            if (read_line_trimmed(bp, buf, sizeof(buf)) && parse_long_strict(buf, &cv) && cv >= 1 && cv <= 65535)
                kb->target_val = (int)cv;
            break;
        }
        closedir(d);
    }

    /* Always wake with keyboard backlight ON: prefer current >0, then saved >0, else max. */
    if (kb->target_val < 1 || kb->target_val > 65535) {
        char conf[PATH_MAX], buf[32];
        P(conf, KBD_BACKLIGHT_CONF);
        long sv = 0;
        if (read_line_trimmed(conf, buf, sizeof(buf)) && parse_long_strict(buf, &sv) && sv >= 1 && sv <= 65535)
            kb->target_val = (int)sv;
        else
            kb->target_val = kb->max_val;
    }
    if (kb->target_val > kb->max_val)
        kb->target_val = kb->max_val;
}

static void signal_fioren_numpad(void) {
    char npf[PATH_MAX], buf[32];
    P(npf, NUMPAD_PID_FILE);
    if (read_line_trimmed(npf, buf, sizeof(buf))) {
        long npid = 0;
        if (parse_long_strict(buf, &npid) && npid > 1 && pid_matches_comm_prefix((pid_t)npid, "fioren-numpad")) {
            if (kill((pid_t)npid, SIGHUP) == 0)
                return;
        }
    }
    /* Skip /proc scan on machines where optional fioren-numpad is not installed/enabled. */
    if (access("/etc/runlevels/default/fioren-numpad", F_OK) != 0 &&
        access("/usr/local/bin/fioren-numpad", X_OK) != 0)
        return;

    /* Fallback: scan /proc for fioren-numpad (replaces pkill -HUP -x fioren-numpad without fork). */
    DIR *pd = opendir("/proc");
    if (!pd) return;
    struct dirent *de;
    while ((de = readdir(pd)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        long pid = 0;
        if (!parse_long_strict(de->d_name, &pid) || pid <= 1) continue;
        if (pid_matches_comm_prefix((pid_t)pid, "fioren-numpad"))
            (void)kill((pid_t)pid, SIGHUP);
    }
    closedir(pd);
}

static void cleanup_own_resume_pid(void) {
    char rp[PATH_MAX], buf[32];
    P(rp, RESUME_PID_FILE);
    long cur = 0;
    if (read_line_trimmed(rp, buf, sizeof(buf)) && parse_long_strict(buf, &cur) && cur == (long)getpid())
        unlink(rp);
}

static void run_resume_helper(const KbdBacklight *kb, int ready_rfd) {
    /* Wait until parent finishes writing RESUME_PID_FILE (zero race). */
    char sync_b = 0;
    while (read(ready_rfd, &sync_b, 1) < 0 && errno == EINTR) {}
    close(ready_rfd);

    int settle_ms = 2000;
    int kbd_gap_ms = 500;
#ifdef SUSP_TEST_MODE
    settle_ms = 80;
    kbd_gap_ms = 20;
#endif

    if (!sleep_interruptible_ms(settle_ms)) {
        cleanup_own_resume_pid();
        _exit(0);
    }

    apply_charge_limit();
    restore_power_profile();
    disable_spurious_wakeups();

    if (kb->brightness_path[0] && access(kb->brightness_path, W_OK) == 0) {
        (void)write_text_file(kb->brightness_path, "0\n");
        if (!sleep_interruptible_ms(kbd_gap_ms)) {
            cleanup_own_resume_pid();
            _exit(0);
        }
        char vbuf[16];
        snprintf(vbuf, sizeof(vbuf), "%d\n", kb->target_val);
        (void)write_text_file(kb->brightness_path, vbuf);
    } else if (access("/usr/local/bin/fioren-hwctl", X_OK) == 0) {
        pid_t hp = fork();
        if (hp == 0) {
            char vbuf[16];
            snprintf(vbuf, sizeof(vbuf), "%d", kb->target_val);
            char *const argv[] = { "/usr/local/bin/fioren-hwctl", "-q", "kbd", "set", vbuf, NULL };
            execv("/usr/local/bin/fioren-hwctl", argv);
            _exit(127);
        } else if (hp > 0) {
            int st = 0;
            while (waitpid(hp, &st, 0) < 0 && errno == EINTR) {}
        }
    }

    signal_fioren_numpad();
    cleanup_own_resume_pid();
    _exit(0);
}

static int run_check_mode(void) {
    KbdBacklight kb;
    discover_kbd_backlight(&kb);
    WakeupPlan wp;
    discover_wakeup_plan(&wp);
    int chg = read_configured_charge_limit();
    int temp = read_cpu_temp_c();
    bool lid = lid_is_closed();
    bool ext = has_external_display();
    char prof[64] = "(none)", pconf[PATH_MAX], tsaved[PATH_MAX], ld[PATH_MAX];
    P(pconf, POWER_PROFILE_CONF);
    P(tsaved, KEEPER_THERM_SAVED);
    P(ld, LOCK_DIR);
    if (!read_line_trimmed(pconf, prof, sizeof(prof)))
        snprintf(prof, sizeof(prof), "(none)");
    bool therm_guard = (access(tsaved, F_OK) == 0);
    bool lock_active = (access(ld, F_OK) == 0);

    printf("fioren-suspend (pure-C11) diagnostics:\n");
    printf("  chassis      : %s (mem_sleep=%s)\n", wp.is_laptop ? "laptop" : "desktop", wp.mem_sleep_mode);
    printf("  charge_limit : %d%%\n", chg);
    printf("  cpu_temp     : %dC\n", temp);
    printf("  lid_closed   : %s\n", lid ? "yes" : "no");
    printf("  ext_display  : %s\n", ext ? "yes" : "no");
    printf("  wakeup_guards: %d sysfs target(s)", wp.sysfs_count);
    if (wp.sysfs_count > 0) {
        printf(" [");
        for (int i = 0; i < wp.sysfs_count; i++)
            printf("%s%s", i ? ", " : "", wp.sysfs_labels[i]);
        printf("]");
    }
    printf("\n");
    printf("  acpi_wakeups : ");
    if (wp.acpi_count == 0) {
        printf("(none)\n");
    } else {
        for (int i = 0; i < wp.acpi_count; i++)
            printf("%s%s(%s)", i ? ", " : "", wp.acpi_devs[i],
                   wp.acpi_enabled[i] ? "enabled -> will disable" : "disabled");
        printf("\n");
    }
    printf("  power_profile: %s (thermal_guard=%s)\n", prof, therm_guard ? "active" : "standby");
    printf("  kbd_backlight: path=%s target=%d max=%d\n",
           kb.brightness_path[0] ? kb.brightness_path : "(none)", kb.target_val, kb.max_val);
    printf("  suspend_lock : %s\n", lock_active ? "present" : "clear");
    return 0;
}

int main(int argc, char **argv) {
#ifdef SUSP_TEST_MODE
    const char *env_root = getenv("FIOREN_SUSPEND_TEST_ROOT");
    if (env_root && env_root[0])
        g_root = env_root;
#endif
    if (argc == 2 && strcmp(argv[1], "--check") == 0)
        return run_check_mode();
    if (argc != 1) {
        fprintf(stderr, "usage: fioren-suspend [--check]\n");
        return 2;
    }

#ifndef SUSP_TEST_MODE
    if (geteuid() != 0) {
        fprintf(stderr, "fioren-suspend: must be run as root\n");
        return 1;
    }
#endif

    umask(0022);
    signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_term_signal;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    if (!acquire_lock())
        return 0;

    cancel_prev_resume_helper();

    KbdBacklight kb;
    discover_kbd_backlight(&kb);

    apply_charge_limit();
    disable_spurious_wakeups();

    char state_p[PATH_MAX], hw_p[PATH_MAX];
    P(state_p, POWER_STATE_PATH);
    P(hw_p, LAST_HW_SLEEP_PATH);

    const int max_attempts = 8;
    for (int attempt = 1; attempt <= max_attempts; attempt++) {
        if (g_stop_req) {
            cleanup_lock();
            return 1;
        }
        time_t t_start = time(NULL);
#ifndef SUSP_TEST_MODE
        sync();
#endif
        if (!write_text_file(state_p, "mem\n")) {
            log_susp("ERROR: /sys/power/state write failed on attempt=%d (%s)", attempt, strerror(errno));
            cleanup_lock();
            return 1;
        }
        time_t t_end = time(NULL);
        long long wall_s = (long long)(t_end - t_start);

        unsigned long long hw_us = 0;
        char hw_buf[64];
        if (read_line_trimmed(hw_p, hw_buf, sizeof(hw_buf))) {
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(hw_buf, &end, 10);
            if (errno == 0 && end != hw_buf && *end == '\0')
                hw_us = v;
        }
        unsigned long long hw_s = hw_us / 1000000ULL;
        int temp_c = read_cpu_temp_c();
        log_susp("RESUME attempt=%d wall=%llds hw_s0i3=%llus temp=%dC",
                 attempt, wall_s, hw_s, temp_c);

        /* Debounce laptop EC lid-state glitches before re-suspending on closed lid. */
        if (!has_external_display() && lid_is_closed()) {
            int debounce_ms = 1500;
#ifdef SUSP_TEST_MODE
            debounce_ms = 30;
#endif
            if (!sleep_interruptible_ms(debounce_ms))
                break;
            if (!has_external_display() && lid_is_closed()) {
                log_susp("LID_CLOSED spurious wake detected (attempt=%d/%d) -> re-suspending",
                         attempt, max_attempts);
                disable_spurious_wakeups();
                continue;
            }
        }
        break;
    }

    /* Record true wake timestamp for fioren-keeper's post-resume grace period. */
    char lr[PATH_MAX], tsbuf[32];
    P(lr, LAST_RESUME_FILE);
    snprintf(tsbuf, sizeof(tsbuf), "%lld\n", (long long)time(NULL));
    (void)write_new_file(lr, tsbuf, 0644);

    /* Release suspend lock BEFORE the 2.5s post-resume hardware settle helper. */
    cleanup_lock();

    /* Fork tracked detached settle helper with start-barrier pipe (zero PID-file race). */
    int pfd[2];
    if (pipe(pfd) == 0) {
        (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
        (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
        pid_t rpid = fork();
        if (rpid == 0) {
            close(pfd[1]);
            (void)setsid();
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
                if (dn != STDOUT_FILENO) dup2(dn, STDOUT_FILENO);
                if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            run_resume_helper(&kb, pfd[0]);
            _exit(0);
        }
        close(pfd[0]);
        if (rpid > 0) {
            char rp[PATH_MAX], pbuf[32];
            P(rp, RESUME_PID_FILE);
            snprintf(pbuf, sizeof(pbuf), "%ld\n", (long)rpid);
            (void)write_new_file(rp, pbuf, 0644);
            char go = 1;
            (void)write_all_fd(pfd[1], &go, 1);
        }
        close(pfd[1]);
    }
    return 0;
}

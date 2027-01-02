/*
 * fioren-keeper — ultra-lightweight pure-C OpenRC system maintainer for
 * multi-month LFS uptime with frequent s2idle suspend/resume cycles.
 *
 * Design goals:
 *   - ~350-500 KiB RSS, ZERO fork/exec during normal polling cycles
 *   - timerfd(CLOCK_BOOTTIME) + signalfd() event loop, zero zombie leaks
 *   - Automatic suspend/resume detection via (CLOCK_BOOTTIME - CLOCK_MONOTONIC)
 *   - Shared flock(/run/fioren-keeper/power.lock) coordination with fioren-suspend
 *   - Built-in RFC 5905 SNTPv4 client (adjtime slew / clock_settime step)
 *   - FD- & mmap-aware safe /tmp cleanup (never deletes open/active files after
 *     multi-week suspends) + tmpfs / disk / inode guards
 *   - Atomic log rotation (rename + SIGHUP sysklogd + gzip) incl. wtmp/btmp
 *   - Async maintenance worker under nice(19) + IOPRIO_CLASS_IDLE + hard timeouts
 *   - OpenRC service watchdog + zombie/FD/zram/NVMe sentinel
 *
 * CLI: fioren-keeper [status|check|ntp|run|gc|trim|daemon|help]
 */
#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <math.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/signalfd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define CONF_PATH          "/etc/fioren-keeper.conf"
#define RUN_DIR            "/run/fioren-keeper"
#define STATE_DIR          "/var/lib/fioren-keeper"
#define LOG_FILE           "/var/log/fioren-keeper.log"
#define THERMAL_STATE      RUN_DIR "/thermal-saved"
#define POWER_LOCK_PATH    RUN_DIR "/power.lock"
#define MAINT_LOCK_PATH    RUN_DIR "/maint.lock"
#define LAST_RESUME_FILE   "/run/fioren-last-resume"
#define LAST_DAILY_FILE    STATE_DIR "/last-daily"
#define LAST_WEEKLY_FILE   STATE_DIR "/last-weekly"
#define LAST_WDEF_FILE     STATE_DIR "/last-weekly-defer"
#define LAST_NTP_FILE      STATE_DIR "/last-ntp"
#define SUSPEND_CNT_FILE   STATE_DIR "/suspend-count"

#define MAX_USERS          16
#define MAX_WATCHDOG       16
#define MAX_NTP_SERVERS    8
#define MAX_CHILDREN       32

/* Linux ioprio constants (avoid missing <linux/ioprio.h> on minimal toolchains) */
#define FK_IOPRIO_WHO_PROCESS 1
#define FK_IOPRIO_CLASS_IDLE  3
#define FK_IOPRIO_PRIO_VALUE(cls, data) (((cls) << 13) | (data))

typedef struct {
    char target_user[128];
    int  poll_sec;
    int  temp_hot;
    int  temp_cool;
    int  temp_crit;
    int  nvme_warn;
    int  mem_warn_pct;
    int  mem_check_sec;
    int  zram_warn_pct;
    int  disk_warn_pct;
    int  tmpfs_warn_pct;
    int  inode_warn_pct;
    int  min_bat_pct;
    int  auto_ac_profile;
    char ac_profile[32];
    char bat_profile[32];
    int  bat_panel_power_savings;
    char nix_gc_age[32];
    int  tmp_max_days;
    int  cache_max_days;
    int  thumb_max_days;
    int  log_max_mb;
    int  log_old_days;
    int  log_keep;
    long daily_sec;
    long weekly_sec;
    long weekly_defer_sec;
    long resume_grace_sec;
    int  rec_warn_gb;
    int  ntp_enabled;
    long ntp_interval_sec;
    char ntp_servers[256];
    char watchdog_services[256];
    int  watchdog_sec;
    int  sentinel_sec;
} Config;

typedef struct {
    int  cpu_c;
    int  gpu_c;
    int  nvme_c;
    int  bat_c;
    int  max_c;
    bool has_gpu;
    bool has_nvme;
    bool has_bat;
} Temps;

typedef struct {
    uint64_t total_kb;
    uint64_t avail_kb;
    uint64_t slab_kb;
    uint64_t sreclaim_kb;
    uint64_t swap_total_kb;
    uint64_t swap_free_kb;
    int      avail_pct;
    bool     has_zram;
    uint64_t zram_disk_b;
    uint64_t zram_orig_b;
    uint64_t zram_compr_b;
    uint64_t zram_mem_b;
    int      zram_used_pct;
} MemStats;

typedef struct {
    bool     ok;
    uint64_t total_b;
    uint64_t used_b;
    uint64_t avail_b;
    int      used_pct;
    int      inode_pct;
} FsStats;

typedef struct {
    int  total_procs;
    int  zombies;
    char zombie_parents[192];
    char high_fd_proc[64];
    int  high_fd_count;
    int  high_fd_limit;
    int  high_fd_pct;
} ProcSentinel;

typedef struct {
    char name[48];
    int  fails;
    double next_retry_mono;
} WatchdogEntry;

typedef struct {
    char name[64];
    uid_t uid;
    gid_t gid;
    char home[256];
} TargetUser;

static Config g_cfg;
static pid_t g_maint_pid = -1;
static pid_t g_ntp_pid = -1;
static pid_t g_suspend_pid = -1;
static pid_t g_misc_pids[MAX_CHILDREN];
static int   g_misc_count = 0;

/* ------------------------------------------------------------------------- */
/* Time & low-level I/O helpers                                              */
/* ------------------------------------------------------------------------- */

static double mono_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static double boottime_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_BOOTTIME, &ts) != 0) return mono_sec();
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static time_t wall_sec(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return time(NULL);
    return ts.tv_sec;
}

static void trim_inplace(char *s) {
    if (!s) return;
    size_t n = strlen(s);
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static bool read_small_file(const char *path, char *buf, size_t cap) {
    if (!cap) return false;
    buf[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t r = read(fd, buf, cap - 1);
    close(fd);
    if (r <= 0) return false;
    buf[r] = '\0';
    trim_inplace(buf);
    return true;
}

static bool read_long_file(const char *path, long *out) {
    char buf[64];
    if (!read_small_file(path, buf, sizeof(buf)) || !buf[0]) return false;
    char *end = NULL;
    errno = 0;
    long v = strtol(buf, &end, 10);
    if (errno != 0 || end == buf) return false;
    *out = v;
    return true;
}

static bool write_sysfs_str(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t len = strlen(val);
    ssize_t w = write(fd, val, len);
    int saved = errno;
    close(fd);
    errno = saved;
    return w == (ssize_t)len;
}

static bool write_atomic_file(const char *path, const char *content, mode_t mode) {
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (n < 0 || (size_t)n >= sizeof(tmp)) return false;
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return false;
    (void)fchmod(fd, mode);
    size_t len = strlen(content);
    size_t off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, content + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    if (ok) (void)fsync(fd);
    if (close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) == 0) return true;
    unlink(tmp);
    return false;
}

static void ensure_dirs(void) {
    (void)mkdir(RUN_DIR, 0755);
    (void)mkdir(STATE_DIR, 0755);
}

static void log_msg(const char *tag, const char *fmt, ...) {
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);

    time_t now = wall_sec();
    struct tm tm;
    localtime_r(&now, &tm);
    char ts[32];
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);

    char line[600];
    int len = snprintf(line, sizeof(line), "%s [%s] %s\n", ts, tag, msg);
    if (len <= 0) return;

    int fd = open(LOG_FILE, O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd >= 0) {
        size_t want = (size_t)len < sizeof(line) ? (size_t)len : sizeof(line) - 1;
        ssize_t w = write(fd, line, want);
        (void)w;
        close(fd);
    }
}

static void set_idle_priority(void) {
    (void)nice(19);
#ifdef SYS_ioprio_set
    (void)syscall(SYS_ioprio_set, FK_IOPRIO_WHO_PROCESS, 0,
                  FK_IOPRIO_PRIO_VALUE(FK_IOPRIO_CLASS_IDLE, 0));
#endif
}

/* Shared flock with fioren-suspend for platform_profile / thermal-saved. */
static int acquire_flock(const char *path, int timeout_ms) {
    ensure_dirs();
    int fd = open(path, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    double deadline = mono_sec() + (double)timeout_ms / 1000.0;
    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            close(fd);
            return -1;
        }
        if (timeout_ms <= 0 || mono_sec() >= deadline) {
            close(fd);
            return -1;
        }
        struct timespec ts = { 0, 50000000 }; /* 50 ms */
        nanosleep(&ts, NULL);
    }
}

static void release_flock(int fd) {
    if (fd >= 0) {
        (void)flock(fd, LOCK_UN);
        close(fd);
    }
}

/* ------------------------------------------------------------------------- */
/* Configuration parser (compatible with POSIX sh /etc/fioren-keeper.conf)   */
/* ------------------------------------------------------------------------- */

static bool valid_nix_age(const char *s) {
    if (!s || !s[0] || strlen(s) > 16) return false;
    size_t i = 0;
    if (!isdigit((unsigned char)s[0])) return false;
    while (isdigit((unsigned char)s[i])) i++;
    if (s[i] == '\0') return true;
    return (s[i + 1] == '\0' && (s[i] == 'd' || s[i] == 'h' || s[i] == 'm' || s[i] == 's'));
}

static void config_defaults(Config *c) {
    memset(c, 0, sizeof(*c));
    snprintf(c->target_user, sizeof(c->target_user), "auto");
    c->poll_sec         = 20;
    c->temp_hot         = 86;
    c->temp_cool        = 70;
    c->temp_crit        = 94;
    c->nvme_warn        = 70;
    c->mem_warn_pct     = 12;
    c->mem_check_sec    = 300;
    c->zram_warn_pct    = 85;
    c->disk_warn_pct    = 85;
    c->tmpfs_warn_pct   = 75;
    c->inode_warn_pct   = 85;
    c->min_bat_pct      = 25;
    c->auto_ac_profile  = 1;
    snprintf(c->ac_profile, sizeof(c->ac_profile), "balanced");
    snprintf(c->bat_profile, sizeof(c->bat_profile), "quiet");
    c->bat_panel_power_savings = 1;
    snprintf(c->nix_gc_age, sizeof(c->nix_gc_age), "7d");
    c->tmp_max_days     = 7;
    c->cache_max_days   = 14;
    c->thumb_max_days   = 30;
    c->log_max_mb       = 8;
    c->log_old_days     = 14;
    c->log_keep         = 3;
    c->daily_sec        = 86400;
    c->weekly_sec       = 604800;
    c->weekly_defer_sec = 3600;
    c->resume_grace_sec = 120;
    c->rec_warn_gb      = 10;
    c->ntp_enabled      = 1;
    c->ntp_interval_sec = 86400;
    snprintf(c->ntp_servers, sizeof(c->ntp_servers),
             "time.cloudflare.com pool.ntp.org time.google.com");
    snprintf(c->watchdog_services, sizeof(c->watchdog_services),
             "earlyoom wpa_supplicant dhcpcd sysklogd");
    c->watchdog_sec     = 60;
    c->sentinel_sec     = 300;
}

static int clamp_int(int v, int lo, int hi) {
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static void config_load(Config *c, const char *path) {
    config_defaults(c);
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        trim_inplace(line);
        if (!line[0] || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *k = line;
        char *v = eq + 1;
        trim_inplace(k);
        trim_inplace(v);
        /* Strip inline comments when unquoted */
        if (v[0] == '"' || v[0] == '\'') {
            char q = v[0];
            v++;
            char *endq = strchr(v, q);
            if (endq) *endq = '\0';
        } else {
            char *hash = strchr(v, '#');
            if (hash) { *hash = '\0'; trim_inplace(v); }
        }

        if (!strcmp(k, "TARGET_USER"))            snprintf(c->target_user, sizeof(c->target_user), "%.127s", v);
        else if (!strcmp(k, "POLL_SEC"))          c->poll_sec = clamp_int(atoi(v), 5, 300);
        else if (!strcmp(k, "TEMP_HOT"))          c->temp_hot = clamp_int(atoi(v), 55, 105);
        else if (!strcmp(k, "TEMP_COOL"))         c->temp_cool = clamp_int(atoi(v), 40, 95);
        else if (!strcmp(k, "TEMP_CRIT"))         c->temp_crit = clamp_int(atoi(v), 70, 110);
        else if (!strcmp(k, "NVME_WARN"))         c->nvme_warn = clamp_int(atoi(v), 50, 90);
        else if (!strcmp(k, "MEM_WARN_PCT"))      c->mem_warn_pct = clamp_int(atoi(v), 3, 50);
        else if (!strcmp(k, "MEM_CHECK_SEC"))     c->mem_check_sec = clamp_int(atoi(v), 30, 3600);
        else if (!strcmp(k, "ZRAM_WARN_PCT"))     c->zram_warn_pct = clamp_int(atoi(v), 50, 99);
        else if (!strcmp(k, "DISK_WARN_PCT"))     c->disk_warn_pct = clamp_int(atoi(v), 50, 98);
        else if (!strcmp(k, "TMPFS_WARN_PCT"))    c->tmpfs_warn_pct = clamp_int(atoi(v), 40, 98);
        else if (!strcmp(k, "INODE_WARN_PCT"))    c->inode_warn_pct = clamp_int(atoi(v), 50, 98);
        else if (!strcmp(k, "MIN_BAT_PCT"))       c->min_bat_pct = clamp_int(atoi(v), 5, 95);
        else if (!strcmp(k, "AUTO_AC_PROFILE"))   c->auto_ac_profile = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "AC_PROFILE"))        snprintf(c->ac_profile, sizeof(c->ac_profile), "%.31s", v);
        else if (!strcmp(k, "BAT_PROFILE"))       snprintf(c->bat_profile, sizeof(c->bat_profile), "%.31s", v);
        else if (!strcmp(k, "BAT_PANEL_POWER_SAVINGS")) c->bat_panel_power_savings = clamp_int(atoi(v), 0, 4);
        else if (!strcmp(k, "NIX_GC_AGE")) {
            if (valid_nix_age(v)) snprintf(c->nix_gc_age, sizeof(c->nix_gc_age), "%.31s", v);
        }
        else if (!strcmp(k, "TMP_MAX_DAYS"))      c->tmp_max_days = clamp_int(atoi(v), 1, 365);
        else if (!strcmp(k, "CACHE_MAX_DAYS"))    c->cache_max_days = clamp_int(atoi(v), 1, 365);
        else if (!strcmp(k, "THUMB_MAX_DAYS"))    c->thumb_max_days = clamp_int(atoi(v), 1, 365);
        else if (!strcmp(k, "LOG_MAX_MB"))        c->log_max_mb = clamp_int(atoi(v), 1, 256);
        else if (!strcmp(k, "LOG_OLD_DAYS"))      c->log_old_days = clamp_int(atoi(v), 1, 365);
        else if (!strcmp(k, "LOG_KEEP"))          c->log_keep = clamp_int(atoi(v), 1, 10);
        else if (!strcmp(k, "DAILY_SEC"))         c->daily_sec = atol(v) >= 3600 ? atol(v) : 86400;
        else if (!strcmp(k, "WEEKLY_SEC"))        c->weekly_sec = atol(v) >= 86400 ? atol(v) : 604800;
        else if (!strcmp(k, "WEEKLY_DEFER_SEC"))  c->weekly_defer_sec = atol(v) >= 300 ? atol(v) : 3600;
        else if (!strcmp(k, "RESUME_GRACE_SEC"))  c->resume_grace_sec = atol(v) >= 10 ? atol(v) : 120;
        else if (!strcmp(k, "REC_WARN_GB"))       c->rec_warn_gb = clamp_int(atoi(v), 1, 1000);
        else if (!strcmp(k, "NTP_ENABLED"))       c->ntp_enabled = atoi(v) ? 1 : 0;
        else if (!strcmp(k, "NTP_INTERVAL_SEC"))  c->ntp_interval_sec = atol(v) >= 1800 ? atol(v) : 86400;
        else if (!strcmp(k, "NTP_SERVERS"))       snprintf(c->ntp_servers, sizeof(c->ntp_servers), "%.255s", v);
        else if (!strcmp(k, "WATCHDOG_SERVICES")) snprintf(c->watchdog_services, sizeof(c->watchdog_services), "%.255s", v);
        else if (!strcmp(k, "WATCHDOG_SEC"))      c->watchdog_sec = clamp_int(atoi(v), 15, 600);
        else if (!strcmp(k, "SENTINEL_SEC"))      c->sentinel_sec = clamp_int(atoi(v), 60, 3600);
    }
    fclose(f);
    if (c->temp_cool >= c->temp_hot - 4) c->temp_cool = c->temp_hot - 8;
}

/* ------------------------------------------------------------------------- */
/* Target user enumeration                                                   */
/* ------------------------------------------------------------------------- */

static int get_target_users(TargetUser out[MAX_USERS]) {
    int count = 0;
    if (g_cfg.target_user[0] && strcmp(g_cfg.target_user, "auto") != 0) {
        char copy[128];
        snprintf(copy, sizeof(copy), "%s", g_cfg.target_user);
        char *save = NULL;
        for (char *tok = strtok_r(copy, " \t,", &save); tok && count < MAX_USERS; tok = strtok_r(NULL, " \t,", &save)) {
            struct passwd *pw = getpwnam(tok);
            if (!pw || !pw->pw_dir || !pw->pw_dir[0]) continue;
            snprintf(out[count].name, sizeof(out[count].name), "%.63s", pw->pw_name);
            out[count].uid = pw->pw_uid;
            out[count].gid = pw->pw_gid;
            snprintf(out[count].home, sizeof(out[count].home), "%.255s", pw->pw_dir);
            count++;
        }
        return count;
    }

    setpwent();
    struct passwd *pw;
    while ((pw = getpwent()) != NULL && count < MAX_USERS) {
        if (pw->pw_uid < 1000 || pw->pw_uid >= 65534) continue;
        if (pw->pw_shell) {
            size_t sl = strlen(pw->pw_shell);
            if ((sl >= 7 && !strcmp(pw->pw_shell + sl - 7, "nologin")) ||
                (sl >= 5 && !strcmp(pw->pw_shell + sl - 5, "false")))
                continue;
        }
        if (!pw->pw_dir || !pw->pw_dir[0]) continue;
        snprintf(out[count].name, sizeof(out[count].name), "%.63s", pw->pw_name);
        out[count].uid = pw->pw_uid;
        out[count].gid = pw->pw_gid;
        snprintf(out[count].home, sizeof(out[count].home), "%.255s", pw->pw_dir);
        count++;
    }
    endpwent();
    return count;
}

/* ------------------------------------------------------------------------- */
/* Direct /sys & /proc telemetry (ZERO fork/exec)                            */
/* ------------------------------------------------------------------------- */

static void read_temps(Temps *t) {
    memset(t, 0, sizeof(*t));
    int cpu_fallback = 0;
    DIR *d = opendir("/sys/class/hwmon");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d))) {
            if (de->d_name[0] == '.') continue;
            char p[256], name[64];
            snprintf(p, sizeof(p), "/sys/class/hwmon/%.63s/name", de->d_name);
            if (!read_small_file(p, name, sizeof(name))) continue;

            int kind = 0;
            if (!strcmp(name, "k10temp") || !strcmp(name, "coretemp") ||
                !strcmp(name, "zenpower") || !strcmp(name, "cpu_thermal")) kind = 1;
            else if (!strcmp(name, "thinkpad") || !strcmp(name, "dell_smm")) kind = 5;
            else if (!strcmp(name, "amdgpu") || !strcmp(name, "i915") ||
                     !strcmp(name, "xe") || !strcmp(name, "nouveau") || !strcmp(name, "radeon")) kind = 2;
            else if (!strcmp(name, "nvme")) kind = 3;
            else if (!strncmp(name, "BAT", 3) || !strncmp(name, "CMB", 3) ||
                     !strcmp(name, "acpitz") || strstr(name, "battery") != NULL) kind = 4;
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
                long mv = 0;
                if (!read_long_file(tp, &mv) || mv <= 0 || mv > 200000) continue;
                int c = (int)(mv / 1000);
                if (kind == 1 && c > t->cpu_c) t->cpu_c = c;
                else if (kind == 5 && c > cpu_fallback) cpu_fallback = c;
                else if (kind == 2) { t->has_gpu = true; if (c > t->gpu_c) t->gpu_c = c; }
                else if (kind == 3) { t->has_nvme = true; if (c > t->nvme_c) t->nvme_c = c; }
                else if (kind == 4) { t->has_bat = true; if (c > t->bat_c) t->bat_c = c; }
            }
            closedir(hd);
        }
        closedir(d);
    }
    if (t->cpu_c == 0 && cpu_fallback > 0)
        t->cpu_c = cpu_fallback;
    if (t->cpu_c == 0) {
        long mv = 0;
        if (read_long_file("/sys/class/thermal/thermal_zone0/temp", &mv) && mv > 0 && mv < 200000)
            t->cpu_c = (int)(mv / 1000);
    }
    t->max_c = t->cpu_c;
    if (t->gpu_c > t->max_c) t->max_c = t->gpu_c;
}

static void read_mem_zram(MemStats *m) {
    memset(m, 0, sizeof(*m));
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[128];
        while (fgets(line, sizeof(line), f)) {
            uint64_t val = 0;
            if (sscanf(line, "MemTotal: %llu kB", (unsigned long long *)&val) == 1) m->total_kb = val;
            else if (sscanf(line, "MemAvailable: %llu kB", (unsigned long long *)&val) == 1) m->avail_kb = val;
            else if (sscanf(line, "Slab: %llu kB", (unsigned long long *)&val) == 1) m->slab_kb = val;
            else if (sscanf(line, "SReclaimable: %llu kB", (unsigned long long *)&val) == 1) m->sreclaim_kb = val;
            else if (sscanf(line, "SwapTotal: %llu kB", (unsigned long long *)&val) == 1) m->swap_total_kb = val;
            else if (sscanf(line, "SwapFree: %llu kB", (unsigned long long *)&val) == 1) m->swap_free_kb = val;
        }
        fclose(f);
    }
    if (m->total_kb > 0)
        m->avail_pct = (int)((m->avail_kb * 100ULL) / m->total_kb);

    char buf[256];
    if (read_small_file("/sys/block/zram0/disksize", buf, sizeof(buf))) {
        m->zram_disk_b = strtoull(buf, NULL, 10);
        if (m->zram_disk_b > 0) {
            m->has_zram = true;
            if (read_small_file("/sys/block/zram0/mm_stat", buf, sizeof(buf))) {
                unsigned long long orig = 0, compr = 0, mem = 0;
                if (sscanf(buf, "%llu %llu %llu", &orig, &compr, &mem) >= 3) {
                    m->zram_orig_b = orig;
                    m->zram_compr_b = compr;
                    m->zram_mem_b = mem;
                    m->zram_used_pct = (int)((orig * 100ULL) / m->zram_disk_b);
                }
            }
        }
    }
}

static FsStats read_fs_stats(const char *path) {
    FsStats fs;
    memset(&fs, 0, sizeof(fs));
    struct statvfs v;
    if (statvfs(path, &v) != 0 || v.f_blocks == 0) return fs;
    fs.ok = true;
    uint64_t frsize = v.f_frsize ? (uint64_t)v.f_frsize : (uint64_t)v.f_bsize;
    fs.total_b = (uint64_t)v.f_blocks * frsize;
    fs.avail_b = (uint64_t)v.f_bavail * frsize;
    uint64_t free_b = (uint64_t)v.f_bfree * frsize;
    fs.used_b = fs.total_b >= free_b ? (fs.total_b - free_b) : 0;
    if (fs.total_b > 0)
        fs.used_pct = (int)((fs.used_b * 100ULL) / fs.total_b);
    if (v.f_files > 0 && v.f_files >= v.f_ffree)
        fs.inode_pct = (int)(((uint64_t)(v.f_files - v.f_ffree) * 100ULL) / (uint64_t)v.f_files);
    return fs;
}

static bool lid_is_closed(void) {
    DIR *d = opendir("/proc/acpi/button/lid");
    if (!d) return false;
    bool closed = false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[256], buf[64];
        snprintf(p, sizeof(p), "/proc/acpi/button/lid/%.63s/state", de->d_name);
        if (read_small_file(p, buf, sizeof(buf))) {
            if (strcasestr(buf, "closed") != NULL) closed = true;
            break;
        }
    }
    closedir(d);
    return closed;
}

static bool has_external_display(void) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return false;
    bool ext = false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "card", 4) != 0 || !strchr(de->d_name, '-')) continue;
        if (strstr(de->d_name, "eDP") || strstr(de->d_name, "LVDS") || strstr(de->d_name, "DSI"))
            continue;
        char p[256], buf[32];
        snprintf(p, sizeof(p), "/sys/class/drm/%.63s/status", de->d_name);
        if (read_small_file(p, buf, sizeof(buf)) && !strcmp(buf, "connected")) {
            ext = true;
            break;
        }
    }
    closedir(d);
    return ext;
}

static bool is_system_battery_ps(const char *name) {
    if (!name || name[0] == '.' || !strncmp(name, "hid-", 4)) return false;
    char p[256], buf[64];
    snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/type", name);
    if (!read_small_file(p, buf, sizeof(buf)) || strcmp(buf, "Battery") != 0) return false;
    snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/scope", name);
    if (read_small_file(p, buf, sizeof(buf)) && !strcmp(buf, "Device")) return false;
    return true;
}

static bool is_mains_ps(const char *name) {
    if (!name || name[0] == '.') return false;
    char p[256], buf[64];
    snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/type", name);
    if (!read_small_file(p, buf, sizeof(buf))) return false;
    return !strcmp(buf, "Mains") || !strncmp(buf, "USB", 3);
}

static bool has_system_battery(void) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return false;
    bool found = false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (is_system_battery_ps(de->d_name)) { found = true; break; }
    }
    closedir(d);
    return found;
}

static bool is_on_battery(void) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return false;
    bool ac_online = false;
    bool bat_discharging = false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[256], buf[64];
        if (is_mains_ps(de->d_name)) {
            snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/online", de->d_name);
            if (read_small_file(p, buf, sizeof(buf)) && buf[0] == '1')
                ac_online = true;
        } else if (is_system_battery_ps(de->d_name)) {
            snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/status", de->d_name);
            if (read_small_file(p, buf, sizeof(buf)) && !strcmp(buf, "Discharging"))
                bat_discharging = true;
        }
    }
    closedir(d);
    return !ac_online && bat_discharging;
}

static bool on_ac_or_enough_bat(void) {
    DIR *d = opendir("/sys/class/power_supply");
    if (!d) return true;
    bool ok = true;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!is_system_battery_ps(de->d_name)) continue;
        char p[256], st[64];
        long cap = 100;
        snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/status", de->d_name);
        if (!read_small_file(p, st, sizeof(st))) continue;
        snprintf(p, sizeof(p), "/sys/class/power_supply/%.63s/capacity", de->d_name);
        (void)read_long_file(p, &cap);
        if (!strcmp(st, "Discharging") && cap < g_cfg.min_bat_pct) {
            ok = false;
            break;
        }
    }
    closedir(d);
    return ok;
}

static pid_t find_pid_by_comm(const char *wanted, pid_t skip_pid) {
    DIR *d = opendir("/proc");
    if (!d) return -1;
    pid_t found = -1;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)strtol(de->d_name, NULL, 10);
        if (pid <= 1 || pid == skip_pid) continue;
        char p[128], comm[64];
        snprintf(p, sizeof(p), "/proc/%d/comm", (int)pid);
        if (read_small_file(p, comm, sizeof(comm)) && !strcmp(comm, wanted)) {
            /* Exclude zombies */
            char sp[128], statbuf[256];
            snprintf(sp, sizeof(sp), "/proc/%d/stat", (int)pid);
            if (read_small_file(sp, statbuf, sizeof(statbuf))) {
                char *rp = strrchr(statbuf, ')');
                if (rp && rp[1] == ' ' && rp[2] == 'Z') continue;
            }
            found = pid;
            break;
        }
    }
    closedir(d);
    return found;
}

static bool pid_is_alive_non_zombie(pid_t pid) {
    if (pid <= 1) return false;
    if (kill(pid, 0) != 0 && errno != EPERM) return false;
    char sp[64], statbuf[256];
    snprintf(sp, sizeof(sp), "/proc/%d/stat", (int)pid);
    if (!read_small_file(sp, statbuf, sizeof(statbuf))) return false;
    char *rp = strrchr(statbuf, ')');
    if (rp && rp[1] == ' ' && rp[2] == 'Z') return false;
    return true;
}

static bool has_default_route(void) {
    FILE *f = fopen("/proc/net/route", "r");
    if (f) {
        char line[256];
        bool first = true;
        while (fgets(line, sizeof(line), f)) {
            if (first) { first = false; continue; }
            char iface[32];
            unsigned long dest = 1, gw = 0, flags = 0;
            if (sscanf(line, "%31s %lx %lx %lx", iface, &dest, &gw, &flags) == 4) {
                if (dest == 0 && (flags & 0x1)) {
                    fclose(f);
                    return true;
                }
            }
        }
        fclose(f);
    }
    return false;
}

static int count_open_fds(pid_t pid) {
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/fd", (int)pid);
    DIR *d = opendir(p);
    if (!d) return -1;
    int n = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] != '.') n++;
    }
    closedir(d);
    return n;
}

static int read_soft_nofile_limit(pid_t pid) {
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/limits", (int)pid);
    FILE *f = fopen(p, "r");
    if (!f) return -1;
    char line[256];
    int lim = -1;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "Max open files", 14) == 0) {
            char soft[64];
            if (sscanf(line + 14, " %63s", soft) == 1 && isdigit((unsigned char)soft[0]))
                lim = atoi(soft);
            break;
        }
    }
    fclose(f);
    return lim;
}

static bool is_watched_fd_comm(const char *comm) {
    static const char *const list[] = {
        "progressive", "fioren-bar", "pipewire", "pipewire-pulse",
        "wireplumber", "dbus-daemon", "wpa_supplicant", "dhcpcd",
        "earlyoom", "fioren-numpad", "fioren-keeper", "seatd", NULL
    };
    for (int i = 0; list[i]; i++) {
        if (!strcmp(comm, list[i])) return true;
    }
    return false;
}

static void scan_proc_sentinel(ProcSentinel *ps) {
    memset(ps, 0, sizeof(*ps));
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)strtol(de->d_name, NULL, 10);
        if (pid <= 1) continue;
        ps->total_procs++;

        char sp[64], statbuf[512];
        snprintf(sp, sizeof(sp), "/proc/%d/stat", (int)pid);
        if (!read_small_file(sp, statbuf, sizeof(statbuf))) continue;
        char *lp = strchr(statbuf, '(');
        char *rp = strrchr(statbuf, ')');
        if (!lp || !rp || rp <= lp) continue;
        char comm[64];
        size_t clen = (size_t)(rp - lp - 1);
        if (clen >= sizeof(comm)) clen = sizeof(comm) - 1;
        memcpy(comm, lp + 1, clen);
        comm[clen] = '\0';

        char state = 0;
        long ppid = 0;
        if (sscanf(rp + 2, "%c %ld", &state, &ppid) == 2 && state == 'Z') {
            ps->zombies++;
            if (strlen(ps->zombie_parents) < sizeof(ps->zombie_parents) - 40) {
                char pcomm[48] = "?";
                char pcp[64];
                snprintf(pcp, sizeof(pcp), "/proc/%ld/comm", ppid);
                (void)read_small_file(pcp, pcomm, sizeof(pcomm));
                char item[160];
                snprintf(item, sizeof(item), "%s%.47s(p=%.31s/%ld)",
                         ps->zombie_parents[0] ? ", " : "", comm, pcomm, ppid);
                strncat(ps->zombie_parents, item,
                        sizeof(ps->zombie_parents) - strlen(ps->zombie_parents) - 1);
            }
            continue;
        }

        if (is_watched_fd_comm(comm)) {
            int fds = count_open_fds(pid);
            int lim = read_soft_nofile_limit(pid);
            if (fds > 0 && lim > 0) {
                int pct = (fds * 100) / lim;
                if (pct > ps->high_fd_pct) {
                    ps->high_fd_pct = pct;
                    ps->high_fd_count = fds;
                    ps->high_fd_limit = lim;
                    snprintf(ps->high_fd_proc, sizeof(ps->high_fd_proc), "%.63s", comm);
                }
            }
        }
    }
    closedir(d);
}

static void format_top_rss(char *out, size_t cap) {
    out[0] = '\0';
    struct { pid_t pid; uint64_t rss_kb; char comm[32]; } top[3];
    memset(top, 0, sizeof(top));
    DIR *d = opendir("/proc");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)strtol(de->d_name, NULL, 10);
        if (pid <= 1) continue;
        char p[64];
        snprintf(p, sizeof(p), "/proc/%d/status", (int)pid);
        FILE *f = fopen(p, "r");
        if (!f) continue;
        char line[160], name[32] = "?";
        uint64_t rss = 0;
        while (fgets(line, sizeof(line), f)) {
            if (!strncmp(line, "Name:\t", 6)) {
                snprintf(name, sizeof(name), "%.31s", line + 6);
                trim_inplace(name);
            } else if (!strncmp(line, "VmRSS:", 6)) {
                unsigned long long v = 0;
                if (sscanf(line + 6, " %llu", &v) == 1) rss = v;
                break;
            }
        }
        fclose(f);
        if (rss == 0) continue;
        for (int i = 0; i < 3; i++) {
            if (rss > top[i].rss_kb) {
                for (int j = 2; j > i; j--) top[j] = top[j - 1];
                top[i].pid = pid;
                top[i].rss_kb = rss;
                snprintf(top[i].comm, sizeof(top[i].comm), "%s", name);
                break;
            }
        }
    }
    closedir(d);
    for (int i = 0; i < 3 && top[i].rss_kb > 0; i++) {
        char item[64];
        snprintf(item, sizeof(item), "%s%s(%lluMB/%d)",
                 i ? " " : "", top[i].comm,
                 (unsigned long long)(top[i].rss_kb / 1024), (int)top[i].pid);
        strncat(out, item, cap - strlen(out) - 1);
    }
}

/* ------------------------------------------------------------------------- */
/* Async child tracking (ZERO zombies)                                       */
/* ------------------------------------------------------------------------- */

static void track_misc_child(pid_t pid) {
    if (pid <= 0) return;
    if (g_misc_count < MAX_CHILDREN)
        g_misc_pids[g_misc_count++] = pid;
}

static void reap_all_children(void) {
    int st = 0;
    pid_t pid;
    while ((pid = waitpid(-1, &st, WNOHANG)) > 0) {
        if (pid == g_maint_pid) g_maint_pid = -1;
        else if (pid == g_ntp_pid) g_ntp_pid = -1;
        else if (pid == g_suspend_pid) g_suspend_pid = -1;
        else {
            for (int i = 0; i < g_misc_count; i++) {
                if (g_misc_pids[i] == pid) {
                    g_misc_pids[i] = g_misc_pids[--g_misc_count];
                    break;
                }
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Async non-blocking desktop notifications (drops privs, 5s hard timeout)   */
/* ------------------------------------------------------------------------- */

static bool read_proc_env_var(pid_t pid, const char *key, char *out, size_t cap) {
    char p[64];
    snprintf(p, sizeof(p), "/proc/%d/environ", (int)pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[16384];
    ssize_t r = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (r <= 0) return false;
    buf[r] = '\0';
    size_t klen = strlen(key);
    ssize_t i = 0;
    while (i < r) {
        char *entry = buf + i;
        size_t elen = strlen(entry);
        if (elen > klen + 1 && strncmp(entry, key, klen) == 0 && entry[klen] == '=') {
            snprintf(out, cap, "%s", entry + klen + 1);
            return true;
        }
        i += (ssize_t)elen + 1;
    }
    return false;
}

static void notify_user_async(const char *title, const char *body) {
    if (g_misc_count >= MAX_CHILDREN - 2) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        track_misc_child(pid);
        return;
    }

    /* Child: hard 5s timeout so a stalled D-Bus/bar NEVER lingers */
    alarm(5);
    signal(SIGALRM, SIG_DFL);
    int dn = open("/dev/null", O_RDWR);
    if (dn >= 0) {
        dup2(dn, STDIN_FILENO);
        dup2(dn, STDOUT_FILENO);
        dup2(dn, STDERR_FILENO);
        if (dn > 2) close(dn);
    }

    TargetUser users[MAX_USERS];
    int nu = get_target_users(users);
    for (int i = 0; i < nu; i++) {
        char rdir[256] = "", wsock[128] = "", dbus[320] = "";
        static const char *const pnames[] = { "progressive", "fioren-bar", "dbus-daemon", NULL };
        DIR *pd = opendir("/proc");
        if (pd) {
            struct dirent *de;
            while ((de = readdir(pd)) && (!rdir[0] || !dbus[0])) {
                if (!isdigit((unsigned char)de->d_name[0])) continue;
                pid_t pp = (pid_t)strtol(de->d_name, NULL, 10);
                char sp[64];
                snprintf(sp, sizeof(sp), "/proc/%d", (int)pp);
                struct stat pst;
                if (stat(sp, &pst) != 0 || pst.st_uid != users[i].uid) continue;
                char cp[64], comm[64];
                snprintf(cp, sizeof(cp), "/proc/%d/comm", (int)pp);
                if (!read_small_file(cp, comm, sizeof(comm))) continue;
                bool match = false;
                for (int k = 0; pnames[k]; k++) {
                    if (!strcmp(comm, pnames[k])) { match = true; break; }
                }
                if (!match) continue;
                if (!rdir[0]) (void)read_proc_env_var(pp, "XDG_RUNTIME_DIR", rdir, sizeof(rdir));
                if (!wsock[0]) (void)read_proc_env_var(pp, "WAYLAND_DISPLAY", wsock, sizeof(wsock));
                if (!dbus[0]) (void)read_proc_env_var(pp, "DBUS_SESSION_BUS_ADDRESS", dbus, sizeof(dbus));
            }
            closedir(pd);
        }
        if (!rdir[0]) {
            char cands[2][128];
            snprintf(cands[0], sizeof(cands[0]), "/run/user/%u", (unsigned)users[i].uid);
            snprintf(cands[1], sizeof(cands[1]), "/tmp/runtime-%u", (unsigned)users[i].uid);
            for (int c = 0; c < 2; c++) {
                struct stat st;
                if (lstat(cands[c], &st) == 0 && S_ISDIR(st.st_mode) && st.st_uid == users[i].uid) {
                    snprintf(rdir, sizeof(rdir), "%s", cands[c]);
                    break;
                }
            }
        }
        struct stat rst;
        if (!rdir[0] || lstat(rdir, &rst) != 0 || !S_ISDIR(rst.st_mode) || rst.st_uid != users[i].uid)
            continue;
        if (!dbus[0]) {
            char bp[300];
            snprintf(bp, sizeof(bp), "%s/bus", rdir);
            struct stat bst;
            if (stat(bp, &bst) == 0 && S_ISSOCK(bst.st_mode))
                snprintf(dbus, sizeof(dbus), "unix:path=%s", bp);
        }
        if (!dbus[0]) continue;

        char ns_bin[320] = "";
        char c1[320];
        snprintf(c1, sizeof(c1), "%s/.nix-profile/bin/notify-send", users[i].home);
        const char *ns_cands[3] = { c1, "/usr/local/bin/notify-send", "/usr/bin/notify-send" };
        for (int c = 0; c < 3; c++) {
            if (access(ns_cands[c], X_OK) == 0) {
                snprintf(ns_bin, sizeof(ns_bin), "%s", ns_cands[c]);
                break;
            }
        }
        if (!ns_bin[0]) continue;

        pid_t sub = fork();
        if (sub == 0) {
            alarm(4);
            if (initgroups(users[i].name, users[i].gid) != 0 ||
                setgid(users[i].gid) != 0 ||
                setuid(users[i].uid) != 0)
                _exit(126);
            setenv("HOME", users[i].home, 1);
            setenv("USER", users[i].name, 1);
            setenv("XDG_RUNTIME_DIR", rdir, 1);
            if (wsock[0]) setenv("WAYLAND_DISPLAY", wsock, 1);
            setenv("DBUS_SESSION_BUS_ADDRESS", dbus, 1);
            char *const argv[] = { ns_bin, "-u", "low", "--", (char *)title, (char *)body, NULL };
            execv(ns_bin, argv);
            _exit(127);
        }
        if (sub > 0) {
            int st = 0;
            while (waitpid(sub, &st, 0) < 0 && errno == EINTR) {}
        }
    }
    _exit(0);
}

/* ------------------------------------------------------------------------- */
/* Thermal guard (coordinated via shared flock with fioren-suspend)          */
/* ------------------------------------------------------------------------- */

static bool word_in_list(const char *hay, const char *word) {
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

static void write_platform_profile_compat(const char *want) {
    const char *chosen = want;
    if (!strcmp(want, "quiet") || !strcmp(want, "low-power")) {
        char choices[128];
        if (read_small_file("/sys/firmware/acpi/platform_profile_choices", choices, sizeof(choices))) {
            if (word_in_list(choices, want)) chosen = want;
            else if (word_in_list(choices, "quiet")) chosen = "quiet";
            else if (word_in_list(choices, "low-power")) chosen = "low-power";
        }
    }
    (void)write_sysfs_str("/sys/firmware/acpi/platform_profile", chosen);
}

static bool read_cpu_boost_state(char *out, size_t cap) {
    if (read_small_file("/sys/devices/system/cpu/cpufreq/boost", out, cap))
        return true;
    char nt[16];
    if (read_small_file("/sys/devices/system/cpu/intel_pstate/no_turbo", nt, sizeof(nt))) {
        snprintf(out, cap, "%s", nt[0] == '0' ? "1" : "0");
        return true;
    }
    return false;
}

static void write_cpu_boost_state(const char *boost) {
    if (write_sysfs_str("/sys/devices/system/cpu/cpufreq/boost", boost))
        return;
    (void)write_sysfs_str("/sys/devices/system/cpu/intel_pstate/no_turbo",
                          boost[0] == '1' ? "0" : "1");
}

static void set_all_cpu_epp(const char *epp) {
    DIR *d = opendir("/sys/devices/system/cpu");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "cpu", 3) != 0 || !isdigit((unsigned char)de->d_name[3])) continue;
        char p[256];
        snprintf(p, sizeof(p), "/sys/devices/system/cpu/%.16s/cpufreq/energy_performance_preference", de->d_name);
        (void)write_sysfs_str(p, epp);
    }
    closedir(d);
}

static void enforce_cooling_locked(void) {
    write_platform_profile_compat("quiet");
    set_all_cpu_epp("power");
    write_cpu_boost_state("0");
}

static void apply_cooling(void) {
    int lfd = acquire_flock(POWER_LOCK_PATH, 1500);
    char acpi[64] = "", epp[64] = "", boost[16] = "";
    (void)read_small_file("/sys/firmware/acpi/platform_profile", acpi, sizeof(acpi));
    (void)read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference", epp, sizeof(epp));
    (void)read_cpu_boost_state(boost, sizeof(boost));

    char buf[256];
    snprintf(buf, sizeof(buf), "SAVED_ACPI=%s\nSAVED_EPP=%s\nSAVED_BOOST=%s\n", acpi, epp, boost);
    (void)write_atomic_file(THERMAL_STATE, buf, 0644);
    enforce_cooling_locked();
    release_flock(lfd);
}

static void apply_panel_power_savings(int level) {
    if (level < 0) level = 0;
    if (level > 4) level = 4;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return;
    char val[8];
    snprintf(val, sizeof(val), "%d\n", level);
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "card", 4) != 0 || !strstr(de->d_name, "-eDP-")) continue;
        char p[320];
        snprintf(p, sizeof(p), "/sys/class/drm/%.127s/amdgpu/panel_power_savings", de->d_name);
        if (access(p, W_OK) == 0)
            (void)write_sysfs_str(p, val);
    }
    closedir(d);
}

static int read_panel_power_savings(void) {
    DIR *d = opendir("/sys/class/drm");
    if (!d) return -1;
    int lvl = -1;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (strncmp(de->d_name, "card", 4) != 0 || !strstr(de->d_name, "-eDP-")) continue;
        char p[320];
        snprintf(p, sizeof(p), "/sys/class/drm/%.127s/amdgpu/panel_power_savings", de->d_name);
        long v = -1;
        if (read_long_file(p, &v) && v >= 0 && v <= 4) {
            lvl = (int)v;
            break;
        }
    }
    closedir(d);
    return lvl;
}

static void apply_profile_transition(const char *prof) {
    if (!prof || !prof[0]) return;
    const char *acpi = "balanced", *epp = "balance_performance", *boost = "1";
    if (!strcmp(prof, "quiet") || !strcmp(prof, "low-power") || !strcmp(prof, "power")) {
        acpi = "quiet"; epp = "power"; boost = "0";
    } else if (!strcmp(prof, "performance")) {
        acpi = "performance"; epp = "performance"; boost = "1";
    }

    int lfd = acquire_flock(POWER_LOCK_PATH, 1500);
    if (access(THERMAL_STATE, F_OK) == 0) {
        /* Thermal cooling is active: update saved restore target without lifting cooling. */
        char buf[256];
        snprintf(buf, sizeof(buf), "SAVED_ACPI=%s\nSAVED_EPP=%s\nSAVED_BOOST=%s\n", acpi, epp, boost);
        (void)write_atomic_file(THERMAL_STATE, buf, 0644);
    } else {
        write_platform_profile_compat(acpi);
        set_all_cpu_epp(epp);
        write_cpu_boost_state(boost);
    }
    /* Keep /etc/fioren-power-profile in sync (preserving root:video 0664 for fioren-bar). */
    int fd = open("/etc/fioren-power-profile", O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
    if (fd >= 0) {
        char line[40];
        int n = snprintf(line, sizeof(line), "%s\n", acpi);
        if (n > 0) { ssize_t w = write(fd, line, (size_t)n); (void)w; }
        close(fd);
    }
    release_flock(lfd);
}

static void restore_cooling(void) {
    int lfd = acquire_flock(POWER_LOCK_PATH, 1500);
    FILE *f = fopen(THERMAL_STATE, "r");
    if (!f) {
        release_flock(lfd);
        return;
    }
    char acpi[64] = "", epp[64] = "", boost[16] = "";
    char line[128];
    while (fgets(line, sizeof(line), f)) {
        trim_inplace(line);
        if (!strncmp(line, "SAVED_ACPI=", 11)) snprintf(acpi, sizeof(acpi), "%.63s", line + 11);
        else if (!strncmp(line, "SAVED_EPP=", 10)) snprintf(epp, sizeof(epp), "%.63s", line + 10);
        else if (!strncmp(line, "SAVED_BOOST=", 12)) snprintf(boost, sizeof(boost), "%.15s", line + 12);
    }
    fclose(f);
    if (acpi[0]) write_platform_profile_compat(acpi);
    if (epp[0]) set_all_cpu_epp(epp);
    if (boost[0]) write_cpu_boost_state(boost);
    unlink(THERMAL_STATE);
    release_flock(lfd);
}

/* Reconcile thermal-saved after resume so fioren-suspend & fioren-keeper stay in sync. */
static void reconcile_thermal_post_resume(void) {
    Temps t;
    read_temps(&t);
    int lfd = acquire_flock(POWER_LOCK_PATH, 1500);
    bool has_state = (access(THERMAL_STATE, F_OK) == 0);
    if (has_state) {
        if (t.max_c <= g_cfg.temp_cool) {
            release_flock(lfd);
            restore_cooling();
            log_msg("THERMAL", "Post-resume reconcile: cooled (%dC) -> cleared thermal-saved", t.max_c);
            return;
        }
        enforce_cooling_locked();
        log_msg("THERMAL", "Post-resume reconcile: still warm (%dC) -> re-enforced quiet cooling", t.max_c);
    }
    release_flock(lfd);
}

/* ------------------------------------------------------------------------- */
/* Zero-dependency RFC 5905 SNTPv4 client (adjtime slew / clock_settime)     */
/* ------------------------------------------------------------------------- */

#define NTP_EPOCH_DELTA 2208988800ULL

static bool sntp_query_server(const char *host, double *offset_out, double *delay_out) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, "123", &hints, &res) != 0 || !res) return false;

    bool ok = false;
    for (struct addrinfo *ai = res; ai && !ok; ai = ai->ai_next) {
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC | SOCK_NONBLOCK, ai->ai_protocol);
        if (fd < 0) continue;

        uint8_t req[48];
        memset(req, 0, sizeof(req));
        req[0] = 0x23; /* LI=0, VN=4, Mode=3 (client) */

        struct timespec t1_ts;
        clock_gettime(CLOCK_REALTIME, &t1_ts);
        uint32_t t1_sec = (uint32_t)((uint64_t)t1_ts.tv_sec + NTP_EPOCH_DELTA);
        uint32_t t1_frac = (uint32_t)(((uint64_t)t1_ts.tv_nsec << 32) / 1000000000ULL);
        /* Mix low bits with monotonic/pid nonce to verify Originate Timestamp */
        t1_frac ^= ((uint32_t)getpid() & 0xFFFFU);

        uint32_t nsec = htonl(t1_sec);
        uint32_t nfrac = htonl(t1_frac);
        memcpy(req + 40, &nsec, 4);
        memcpy(req + 44, &nfrac, 4);

        if (sendto(fd, req, sizeof(req), 0, ai->ai_addr, ai->ai_addrlen) != (ssize_t)sizeof(req)) {
            close(fd);
            continue;
        }

        struct pollfd pfd = { .fd = fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 2000);
        if (pr <= 0 || !(pfd.revents & POLLIN)) {
            close(fd);
            continue;
        }

        uint8_t rep[48];
        ssize_t r = recv(fd, rep, sizeof(rep), 0);
        struct timespec t4_ts;
        clock_gettime(CLOCK_REALTIME, &t4_ts);
        close(fd);
        if (r < 48) continue;

        uint8_t li = (rep[0] >> 6) & 3;
        uint8_t mode = rep[0] & 7;
        uint8_t stratum = rep[1];
        if (li == 3 || mode != 4 || stratum == 0 || stratum > 15) continue;

        /* Verify Originate Timestamp matches our T1 to block spoofed packets */
        if (memcmp(rep + 24, req + 40, 8) != 0) continue;

        uint32_t r2s, r2f, r3s, r3f;
        memcpy(&r2s, rep + 32, 4); memcpy(&r2f, rep + 36, 4);
        memcpy(&r3s, rep + 40, 4); memcpy(&r3f, rep + 44, 4);
        uint32_t t2_sec = ntohl(r2s), t2_frac = ntohl(r2f);
        uint32_t t3_sec = ntohl(r3s), t3_frac = ntohl(r3f);
        if (t2_sec == 0 || t3_sec == 0) continue;

        double t1 = (double)t1_sec + (double)t1_frac / 4294967296.0;
        double t2 = (double)t2_sec + (double)t2_frac / 4294967296.0;
        double t3 = (double)t3_sec + (double)t3_frac / 4294967296.0;
        double t4 = (double)((uint64_t)t4_ts.tv_sec + NTP_EPOCH_DELTA) + (double)t4_ts.tv_nsec * 1e-9;

        double delay = (t4 - t1) - (t3 - t2);
        double offset = ((t2 - t1) + (t3 - t4)) * 0.5;
        if (delay < -0.05 || delay > 2.0 || !isfinite(offset)) continue;

        /* Sanity floor: refuse servers claiming pre-2025 timestamps */
        if ((uint64_t)t3_sec < NTP_EPOCH_DELTA + 1735689600ULL) continue;

        *offset_out = offset;
        *delay_out = delay;
        ok = true;
    }
    freeaddrinfo(res);
    return ok;
}

static int run_sntp_sync(bool apply_clock, bool verbose) {
    if (!has_default_route()) {
        if (verbose) printf("fioren-keeper ntp: offline (no default route)\n");
        return 1;
    }
    char copy[256];
    snprintf(copy, sizeof(copy), "%s", g_cfg.ntp_servers);
    char *save = NULL;
    double best_off = 0.0, best_delay = 999.0;
    char best_srv[128] = "";
    int got = 0;

    for (char *srv = strtok_r(copy, " \t,", &save); srv; srv = strtok_r(NULL, " \t,", &save)) {
        double off = 0.0, del = 0.0;
        if (sntp_query_server(srv, &off, &del)) {
            got++;
            if (del < best_delay) {
                best_delay = del;
                best_off = off;
                snprintf(best_srv, sizeof(best_srv), "%.127s", srv);
            }
            if (del < 0.12) break; /* Fast clean response */
        }
    }
    if (got == 0) {
        if (verbose) fprintf(stderr, "fioren-keeper ntp: all NTP servers unreachable\n");
        log_msg("NTP", "Sync skipped (servers unreachable)");
        return 1;
    }

    const char *action = "check-only";
    if (apply_clock && geteuid() == 0) {
        if (fabs(best_off) < 0.015) {
            action = "in-sync";
        } else if (fabs(best_off) <= 0.500) {
            struct timeval tv;
            double sec_d = floor(best_off);
            double usec_d = (best_off - sec_d) * 1e6;
            tv.tv_sec = (time_t)sec_d;
            tv.tv_usec = (suseconds_t)llround(usec_d);
            if (tv.tv_usec >= 1000000) { tv.tv_sec++; tv.tv_usec -= 1000000; }
            if (adjtime(&tv, NULL) == 0) action = "slewed";
            else action = "slew-failed";
        } else {
            struct timespec cur;
            clock_gettime(CLOCK_REALTIME, &cur);
            double target = (double)cur.tv_sec + (double)cur.tv_nsec * 1e-9 + best_off;
            struct timespec nt;
            nt.tv_sec = (time_t)floor(target);
            nt.tv_nsec = (long)((target - floor(target)) * 1e9);
            if (nt.tv_nsec < 0) { nt.tv_sec--; nt.tv_nsec += 1000000000L; }
            if (nt.tv_nsec >= 1000000000L) { nt.tv_sec++; nt.tv_nsec -= 1000000000L; }
            if (clock_settime(CLOCK_REALTIME, &nt) == 0) action = "stepped";
            else action = "step-failed";
        }
        ensure_dirs();
        char stbuf[256];
        snprintf(stbuf, sizeof(stbuf), "%ld %.1f %.1f %s %s\n",
                 (long)wall_sec(), best_off * 1000.0, best_delay * 1000.0, best_srv, action);
        (void)write_atomic_file(LAST_NTP_FILE, stbuf, 0644);
        log_msg("NTP", "Clock %s via %s (offset=%+.1fms rtt=%.1fms)",
                action, best_srv, best_off * 1000.0, best_delay * 1000.0);
    }

    if (verbose) {
        printf("ntp server : %s\noffset     : %+.2f ms\nrtt        : %.2f ms\naction     : %s\n",
               best_srv, best_off * 1000.0, best_delay * 1000.0, action);
    }
    return 0;
}

static void launch_sntp_async(void) {
    if (!g_cfg.ntp_enabled || g_ntp_pid > 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        g_ntp_pid = pid;
        return;
    }
    alarm(12);
    signal(SIGALRM, SIG_DFL);
    set_idle_priority();
    (void)run_sntp_sync(true, false);
    _exit(0);
}

/* ------------------------------------------------------------------------- */
/* FD- & mmap-aware safe /tmp cleanup (never deletes open files!)            */
/* ------------------------------------------------------------------------- */

typedef struct {
    dev_t dev;
    ino_t ino;
} InodeKey;

typedef struct {
    InodeKey *slots;
    size_t    cap;
    size_t    len;
} InodeSet;

static uint64_t hash_inode(dev_t dev, ino_t ino) {
    uint64_t h = ((uint64_t)dev * 11400714819323198485ULL) ^ ((uint64_t)ino * 14029467366897019727ULL);
    h ^= h >> 33;
    return h;
}

static void iset_init(InodeSet *s, size_t cap) {
    s->cap = cap;
    s->len = 0;
    s->slots = calloc(cap, sizeof(InodeKey));
}

static void iset_free(InodeSet *s) {
    free(s->slots);
    s->slots = NULL;
    s->cap = s->len = 0;
}

static void iset_grow(InodeSet *s) {
    size_t ncap = s->cap ? s->cap * 2 : 4096;
    InodeKey *ns = calloc(ncap, sizeof(InodeKey));
    if (!ns) return;
    for (size_t i = 0; i < s->cap; i++) {
        if (s->slots[i].ino == 0 && s->slots[i].dev == 0) continue;
        size_t idx = (size_t)(hash_inode(s->slots[i].dev, s->slots[i].ino) & (ncap - 1));
        while (ns[idx].ino != 0 || ns[idx].dev != 0) idx = (idx + 1) & (ncap - 1);
        ns[idx] = s->slots[i];
    }
    free(s->slots);
    s->slots = ns;
    s->cap = ncap;
}

static void iset_add(InodeSet *s, dev_t dev, ino_t ino) {
    if (!s->slots || (dev == 0 && ino == 0)) return;
    if ((s->len + 1) * 10 >= s->cap * 7) iset_grow(s);
    size_t idx = (size_t)(hash_inode(dev, ino) & (s->cap - 1));
    while (s->slots[idx].ino != 0 || s->slots[idx].dev != 0) {
        if (s->slots[idx].dev == dev && s->slots[idx].ino == ino) return;
        idx = (idx + 1) & (s->cap - 1);
    }
    s->slots[idx].dev = dev;
    s->slots[idx].ino = ino;
    s->len++;
}

static bool iset_has(const InodeSet *s, dev_t dev, ino_t ino) {
    if (!s->slots || (dev == 0 && ino == 0)) return false;
    size_t idx = (size_t)(hash_inode(dev, ino) & (s->cap - 1));
    while (s->slots[idx].ino != 0 || s->slots[idx].dev != 0) {
        if (s->slots[idx].dev == dev && s->slots[idx].ino == ino) return true;
        idx = (idx + 1) & (s->cap - 1);
    }
    return false;
}

/* Populate InodeSet with every file open in /proc/<pid>/fd and mapped in /proc/<pid>/maps. */
static void collect_active_inodes(InodeSet *set, dev_t filter_dev) {
    DIR *pd = opendir("/proc");
    if (!pd) return;
    struct dirent *de;
    while ((de = readdir(pd))) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        char fddir[64];
        snprintf(fddir, sizeof(fddir), "/proc/%.16s/fd", de->d_name);
        DIR *fd = opendir(fddir);
        if (fd) {
            int dfd = dirfd(fd);
            struct dirent *fde;
            while ((fde = readdir(fd))) {
                if (fde->d_name[0] == '.') continue;
                struct stat st;
                /* fstatat without AT_SYMLINK_NOFOLLOW follows /proc/<pid>/fd/<N> to target inode */
                if (fstatat(dfd, fde->d_name, &st, 0) == 0 && st.st_dev == filter_dev)
                    iset_add(set, st.st_dev, st.st_ino);
            }
            closedir(fd);
        }

        char mapsp[64];
        snprintf(mapsp, sizeof(mapsp), "/proc/%.16s/maps", de->d_name);
        FILE *mf = fopen(mapsp, "r");
        if (mf) {
            char line[384];
            while (fgets(line, sizeof(line), mf)) {
                unsigned int maj = 0, min = 0;
                unsigned long long ino = 0;
                char perms[8];
                if (sscanf(line, "%*x-%*x %7s %*x %x:%x %llu", perms, &maj, &min, &ino) == 4 && ino != 0) {
                    dev_t mdev = (((dev_t)(maj & 0xfff)) << 8) | ((dev_t)(min & 0xff)) |
                                 (((dev_t)(min & ~0xffU)) << 12) | (((dev_t)(maj & ~0xfffU)) << 32);
                    if (mdev == filter_dev)
                        iset_add(set, mdev, (ino_t)ino);
                }
            }
            fclose(mf);
        }
    }
    closedir(pd);
}

static bool tmp_name_protected(const char *name) {
    static const char *const prefixes[] = {
        ".X", ".ICE", "wayland-", "dbus-", "pipewire-", "pulse-",
        "ssh-", "fioren-", "runtime-", "nix-", ".org.chromium.",
        "scoped_dir", "falkon-", NULL
    };
    for (int i = 0; prefixes[i]; i++) {
        if (strncmp(name, prefixes[i], strlen(prefixes[i])) == 0) return true;
    }
    size_t len = strlen(name);
    if ((len > 5 && !strcmp(name + len - 5, ".lock")) ||
        (len > 5 && !strcmp(name + len - 5, ".sock")) ||
        (len > 4 && !strcmp(name + len - 4, ".pid")))
        return true;
    return false;
}

static uint64_t clean_dir_fd_aware(int dirfd_cur, dev_t root_dev, const InodeSet *active,
                                   time_t cutoff, int depth, int max_depth, bool protect_names) {
    if (depth > max_depth) return 0;
    int dupfd = fcntl(dirfd_cur, F_DUPFD_CLOEXEC, 3);
    if (dupfd < 0) return 0;
    DIR *d = fdopendir(dupfd);
    if (!d) { close(dupfd); return 0; }

    uint64_t freed = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        if (protect_names && tmp_name_protected(de->d_name)) continue;

        struct stat st;
        if (fstatat(dirfd_cur, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (st.st_dev != root_dev) continue;
        if (S_ISLNK(st.st_mode)) continue; /* Never follow or touch symlinks */

        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd_cur, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) {
                freed += clean_dir_fd_aware(sub, root_dev, active, cutoff, depth + 1, max_depth, protect_names);
                close(sub);
            }
            if (st.st_mtime < cutoff && !iset_has(active, st.st_dev, st.st_ino))
                (void)unlinkat(dirfd_cur, de->d_name, AT_REMOVEDIR);
        } else if (S_ISREG(st.st_mode)) {
            if (st.st_mtime < cutoff && !iset_has(active, st.st_dev, st.st_ino)) {
                if (unlinkat(dirfd_cur, de->d_name, 0) == 0)
                    freed += (uint64_t)(st.st_blocks > 0 ? st.st_blocks * 512 : st.st_size);
            }
        }
    }
    closedir(d);
    return freed;
}

static uint64_t clean_tmp_at_path(const char *root_path, long sleep_grace_sec) {
    struct stat rst;
    if (lstat(root_path, &rst) != 0 || !S_ISDIR(rst.st_mode)) return 0;

    InodeSet active;
    iset_init(&active, 4096);
    collect_active_inodes(&active, rst.st_dev);

    time_t now = wall_sec();
    /* Extend age cutoff by recent suspend sleep duration so waking after a
     * >7-day suspend never purges recently used temporary files. */
    time_t age_sec = (time_t)g_cfg.tmp_max_days * 86400 + (sleep_grace_sec > 0 ? sleep_grace_sec : 0);
    time_t cutoff = now > age_sec ? (now - age_sec) : 0;

    int dfd = open(root_path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    uint64_t freed = 0;
    if (dfd >= 0) {
        freed = clean_dir_fd_aware(dfd, rst.st_dev, &active, cutoff, 1, 4, true);
        close(dfd);
    }
    iset_free(&active);
    return freed;
}

/* ------------------------------------------------------------------------- */
/* Atomic log rotation (rename + SIGHUP sysklogd + gzip)                     */
/* ------------------------------------------------------------------------- */

static int run_cmd_timeout(char *const argv[], int timeout_sec, char *out_buf, size_t out_cap) {
    if (out_buf && out_cap) out_buf[0] = '\0';
    int pfd[2] = { -1, -1 };
    if (out_buf && out_cap > 0 && pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0)
        return -1;

    pid_t pid = fork();
    if (pid < 0) {
        if (pfd[0] >= 0) close(pfd[0]);
        if (pfd[1] >= 0) close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        set_idle_priority();
        if (pfd[0] >= 0) close(pfd[0]);
        int dn = open("/dev/null", O_RDONLY);
        if (dn >= 0) { dup2(dn, STDIN_FILENO); if (dn > 2) close(dn); }
        if (pfd[1] >= 0) {
            dup2(pfd[1], STDOUT_FILENO);
            dup2(pfd[1], STDERR_FILENO);
            close(pfd[1]);
        } else {
            int wn = open("/dev/null", O_WRONLY);
            if (wn >= 0) { dup2(wn, STDOUT_FILENO); dup2(wn, STDERR_FILENO); if (wn > 2) close(wn); }
        }
        execvp(argv[0], argv);
        _exit(127);
    }

    if (pfd[1] >= 0) close(pfd[1]);
    double deadline = mono_sec() + (double)timeout_sec;
    size_t got = 0;
    bool timed_out = false;
    int status = 0;

    for (;;) {
        if (pfd[0] >= 0) {
            struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
            int rem_ms = (int)((deadline - mono_sec()) * 1000.0);
            if (rem_ms <= 0) { timed_out = true; break; }
            int wait_ms = rem_ms > 200 ? 200 : rem_ms;
            int pr = poll(&pf, 1, wait_ms);
            if (pr > 0 && (pf.revents & (POLLIN | POLLHUP))) {
                char tmp[512];
                ssize_t r = read(pfd[0], tmp, sizeof(tmp));
                if (r > 0 && out_buf && got + 1 < out_cap) {
                    size_t n = (size_t)r;
                    if (got + n >= out_cap) n = out_cap - 1 - got;
                    memcpy(out_buf + got, tmp, n);
                    got += n;
                    out_buf[got] = '\0';
                } else if (r == 0) {
                    close(pfd[0]);
                    pfd[0] = -1;
                }
            }
        } else {
            if (mono_sec() >= deadline) { timed_out = true; break; }
            struct timespec ts = { 0, 100000000 };
            nanosleep(&ts, NULL);
        }
        pid_t w = waitpid(pid, &status, WNOHANG);
        if (w == pid) {
            /* Drain any remaining pipe bytes */
            if (pfd[0] >= 0 && out_buf && got + 1 < out_cap) {
                ssize_t r;
                while ((r = read(pfd[0], out_buf + got, out_cap - 1 - got)) > 0) {
                    got += (size_t)r;
                    out_buf[got] = '\0';
                    if (got + 1 >= out_cap) break;
                }
            }
            break;
        }
    }

    if (pfd[0] >= 0) close(pfd[0]);
    if (timed_out) {
        kill(pid, SIGTERM);
        struct timespec ts = { 0, 300000000 };
        nanosleep(&ts, NULL);
        if (waitpid(pid, &status, WNOHANG) == 0) {
            kill(pid, SIGKILL);
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        }
        return 124;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

static void hup_sysklogd(void) {
    long pid = 0;
    if (read_long_file("/run/sysklogd.pid", &pid) || read_long_file("/run/syslogd.pid", &pid)) {
        if (pid > 1 && kill((pid_t)pid, SIGHUP) == 0) return;
    }
    pid_t p = find_pid_by_comm("syslogd", -1);
    if (p <= 1) p = find_pid_by_comm("sysklogd", -1);
    if (p > 1) (void)kill(p, SIGHUP);
}

static bool rotate_single_log(const char *path, uint64_t max_bytes) {
    struct stat st;
    if (lstat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if ((uint64_t)st.st_size <= max_bytes) return false;
    if (strlen(path) >= PATH_MAX - 24) return false;

    /* Shift compressed generations: .(k-1).gz -> .k.gz */
    char oldp[PATH_MAX + 32], newp[PATH_MAX + 32];
    for (int k = g_cfg.log_keep; k >= 2; k--) {
        snprintf(oldp, sizeof(oldp), "%.4070s.%d.gz", path, k - 1);
        snprintf(newp, sizeof(newp), "%.4070s.%d.gz", path, k);
        (void)rename(oldp, newp);
    }

    char rot1[PATH_MAX + 16];
    snprintf(rot1, sizeof(rot1), "%.4070s.1", path);
    if (rename(path, rot1) != 0) return false;

    /* Recreate empty log preserving mode & ownership atomically */
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, st.st_mode & 0777);
    if (fd >= 0) {
        (void)fchown(fd, st.st_uid, st.st_gid);
        (void)fchmod(fd, st.st_mode & 0777);
        close(fd);
    }

    /* Compress .1 -> .1.gz under idle priority + 60s timeout */
    char *const gz_argv[] = { "gzip", "-9", "-f", rot1, NULL };
    (void)run_cmd_timeout(gz_argv, 60, NULL, 0);
    return true;
}

static void rotate_logs(void) {
    uint64_t max_b = (uint64_t)g_cfg.log_max_mb * 1024ULL * 1024ULL;
    int rotated = 0;

    DIR *d = opendir("/var/log");
    if (!d) return;
    struct dirent *de;
    time_t old_cut = wall_sec() - (time_t)g_cfg.log_old_days * 86400;

    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "/var/log/%s", de->d_name);
        size_t nl = strlen(de->d_name);

        if ((nl > 4 && !strcmp(de->d_name + nl - 4, ".log")) ||
            !strcmp(de->d_name, "wtmp") ||
            !strcmp(de->d_name, "btmp") ||
            !strcmp(de->d_name, "dmesg")) {
            if (rotate_single_log(full, max_b)) rotated++;
        } else if ((nl > 3 && !strcmp(de->d_name + nl - 3, ".gz")) ||
                   (nl > 6 && !strcmp(de->d_name + nl - 6, ".log.1"))) {
            struct stat st;
            if (lstat(full, &st) == 0 && S_ISREG(st.st_mode) && st.st_mtime < old_cut)
                (void)unlink(full);
        }
    }
    closedir(d);

    if (rotated > 0) {
        hup_sysklogd();
        log_msg("LOG", "Atomically rotated %d log file(s) (> %d MiB, gzipped + HUP sysklogd)",
                rotated, g_cfg.log_max_mb);
    }
}

/* ------------------------------------------------------------------------- */
/* User cache & runtime thumbnail pruning (strict privilege drop, no shell)  */
/* ------------------------------------------------------------------------- */

static uint64_t dir_size_bytes(int dirfd_cur, dev_t root_dev, int depth) {
    if (depth > 8) return 0;
    int dupfd = fcntl(dirfd_cur, F_DUPFD_CLOEXEC, 3);
    if (dupfd < 0) return 0;
    DIR *d = fdopendir(dupfd);
    if (!d) { close(dupfd); return 0; }
    uint64_t tot = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        struct stat st;
        if (fstatat(dirfd_cur, de->d_name, &st, AT_SYMLINK_NOFOLLOW) != 0) continue;
        if (st.st_dev != root_dev || S_ISLNK(st.st_mode)) continue;
        if (S_ISDIR(st.st_mode)) {
            int sub = openat(dirfd_cur, de->d_name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
            if (sub >= 0) {
                tot += dir_size_bytes(sub, root_dev, depth + 1);
                close(sub);
            }
        } else if (S_ISREG(st.st_mode)) {
            tot += (uint64_t)(st.st_blocks > 0 ? st.st_blocks * 512 : st.st_size);
        }
    }
    closedir(d);
    return tot;
}

static uint64_t prune_dir_by_age(const char *path, int max_days) {
    struct stat rst;
    if (lstat(path, &rst) != 0 || !S_ISDIR(rst.st_mode)) return 0;
    int dfd = open(path, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
    if (dfd < 0) return 0;
    InodeSet empty;
    memset(&empty, 0, sizeof(empty));
    time_t cutoff = wall_sec() - (time_t)max_days * 86400;
    uint64_t freed = clean_dir_fd_aware(dfd, rst.st_dev, &empty, cutoff, 1, 6, false);
    close(dfd);
    return freed;
}

static void clean_user_caches(void) {
    TargetUser users[MAX_USERS];
    int nu = get_target_users(users);
    for (int i = 0; i < nu; i++) {
        int pfd[2];
        if (pipe2(pfd, O_CLOEXEC) != 0) continue;
        pid_t pid = fork();
        if (pid < 0) { close(pfd[0]); close(pfd[1]); continue; }
        if (pid == 0) {
            close(pfd[0]);
            set_idle_priority();
            alarm(120);
            if (initgroups(users[i].name, users[i].gid) != 0 ||
                setgid(users[i].gid) != 0 ||
                setuid(users[i].uid) != 0)
                _exit(1);

            struct { uint64_t freed_b; uint64_t rec_b; } res = { 0, 0 };
            char p[PATH_MAX];
            snprintf(p, sizeof(p), "%s/.cache/nix", users[i].home);
            res.freed_b += prune_dir_by_age(p, g_cfg.cache_max_days);
            snprintf(p, sizeof(p), "%s/.cache/thumbnails", users[i].home);
            res.freed_b += prune_dir_by_age(p, g_cfg.thumb_max_days);
            snprintf(p, sizeof(p), "%s/.cache/pcmanfm-qt", users[i].home);
            res.freed_b += prune_dir_by_age(p, g_cfg.thumb_max_days);

            /* Also prune stale launcher wall-thumbs in user runtime dir older than 3 days */
            char rdirs[2][160];
            snprintf(rdirs[0], sizeof(rdirs[0]), "/run/user/%u/fioren-wall-thumbs", (unsigned)users[i].uid);
            snprintf(rdirs[1], sizeof(rdirs[1]), "/tmp/runtime-%u/fioren-wall-thumbs", (unsigned)users[i].uid);
            for (int r = 0; r < 2; r++)
                res.freed_b += prune_dir_by_age(rdirs[r], 3);

            snprintf(p, sizeof(p), "%s/Videos/Recordings", users[i].home);
            struct stat rst;
            if (lstat(p, &rst) == 0 && S_ISDIR(rst.st_mode)) {
                int rdfd = open(p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
                if (rdfd >= 0) {
                    res.rec_b = dir_size_bytes(rdfd, rst.st_dev, 1);
                    close(rdfd);
                }
            }
            ssize_t w = write(pfd[1], &res, sizeof(res));
            (void)w;
            close(pfd[1]);
            _exit(0);
        }
        close(pfd[1]);
        struct { uint64_t freed_b; uint64_t rec_b; } res = { 0, 0 };
        ssize_t r = read(pfd[0], &res, sizeof(res));
        close(pfd[0]);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        if (r == (ssize_t)sizeof(res)) {
            if (res.freed_b >= 4096)
                log_msg("CACHE", "(%s) Freed %llu KiB from caches/thumbs",
                        users[i].name, (unsigned long long)(res.freed_b / 1024));
            if (res.rec_b > (uint64_t)g_cfg.rec_warn_gb * 1024ULL * 1024ULL * 1024ULL)
                log_msg("DISK", "Note: %s/Videos/Recordings is %llu GiB (not auto-deleted)",
                        users[i].home, (unsigned long long)(res.rec_b / (1024ULL * 1024ULL * 1024ULL)));
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Lean Nix GC (O(1) statvfs delta, no 3x du /nix/store, no redundant opt)   */
/* ------------------------------------------------------------------------- */

static bool nix_is_busy(void) {
    static const char *const busy[] = {
        "nix", "nix-build", "nix-env", "nix-collect-garbage", "nix-store", NULL
    };
    for (int i = 0; busy[i]; i++) {
        if (find_pid_by_comm(busy[i], -1) > 1) return true;
    }
    return false;
}

static void run_nix_gc(void) {
    if (nix_is_busy()) {
        log_msg("NIX", "Skipped GC (nix process active)");
        return;
    }
    FsStats before = read_fs_stats("/");
    TargetUser users[MAX_USERS];
    int nu = get_target_users(users);
    bool ran = false;

    for (int i = 0; i < nu; i++) {
        char gc_bin[320];
        snprintf(gc_bin, sizeof(gc_bin), "%s/.nix-profile/bin/nix-collect-garbage", users[i].home);
        if (access(gc_bin, X_OK) != 0) continue;
        ran = true;

        int pfd[2];
        if (pipe2(pfd, O_CLOEXEC | O_NONBLOCK) != 0) continue;
        pid_t pid = fork();
        if (pid < 0) { close(pfd[0]); close(pfd[1]); continue; }
        if (pid == 0) {
            close(pfd[0]);
            set_idle_priority();
            if (initgroups(users[i].name, users[i].gid) != 0 ||
                setgid(users[i].gid) != 0 ||
                setuid(users[i].uid) != 0)
                _exit(126);
            setenv("HOME", users[i].home, 1);
            setenv("USER", users[i].name, 1);
            char path_env[384];
            snprintf(path_env, sizeof(path_env), "%s/.nix-profile/bin:/usr/bin:/bin", users[i].home);
            setenv("PATH", path_env, 1);
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) { dup2(dn, STDIN_FILENO); if (dn > 2) close(dn); }
            dup2(pfd[1], STDOUT_FILENO);
            dup2(pfd[1], STDERR_FILENO);
            close(pfd[1]);
            char *const argv[] = { gc_bin, "--delete-older-than", g_cfg.nix_gc_age, NULL };
            execv(gc_bin, argv);
            _exit(127);
        }
        close(pfd[1]);
        double deadline = mono_sec() + 600.0; /* 10 min hard timeout */
        char tail[256] = "";
        size_t tlen = 0;
        int st = 0;
        bool timed_out = false;
        for (;;) {
            if (pfd[0] >= 0) {
                struct pollfd pf = { .fd = pfd[0], .events = POLLIN };
                int rem = (int)((deadline - mono_sec()) * 1000.0);
                if (rem <= 0) { timed_out = true; break; }
                int pr = poll(&pf, 1, rem > 300 ? 300 : rem);
                if (pr > 0 && (pf.revents & (POLLIN | POLLHUP))) {
                    char chunk[256];
                    ssize_t r = read(pfd[0], chunk, sizeof(chunk) - 1);
                    if (r > 0) {
                        chunk[r] = '\0';
                        for (ssize_t k = 0; k < r; k++)
                            if (chunk[k] == '\n' || chunk[k] == '\r') chunk[k] = ' ';
                        if ((size_t)r >= sizeof(tail) - 1) {
                            memcpy(tail, chunk + r - (sizeof(tail) - 1), sizeof(tail) - 1);
                            tlen = sizeof(tail) - 1;
                        } else if (tlen + (size_t)r < sizeof(tail)) {
                            memcpy(tail + tlen, chunk, (size_t)r);
                            tlen += (size_t)r;
                        } else {
                            size_t keep = sizeof(tail) - 1 - (size_t)r;
                            memmove(tail, tail + tlen - keep, keep);
                            memcpy(tail + keep, chunk, (size_t)r);
                            tlen = sizeof(tail) - 1;
                        }
                        tail[tlen] = '\0';
                    } else if (r == 0) {
                        close(pfd[0]);
                        pfd[0] = -1;
                    }
                }
            } else {
                if (mono_sec() >= deadline) { timed_out = true; break; }
                struct timespec ts = { 0, 200000000 };
                nanosleep(&ts, NULL);
            }
            if (waitpid(pid, &st, WNOHANG) == pid) break;
        }
        if (pfd[0] >= 0) close(pfd[0]);
        if (timed_out) {
            kill(pid, SIGTERM);
            struct timespec ts = { 0, 500000000 };
            nanosleep(&ts, NULL);
            if (waitpid(pid, &st, WNOHANG) == 0) {
                kill(pid, SIGKILL);
                while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
            }
            log_msg("NIX", "(%s) GC timed out after 600s", users[i].name);
        } else {
            trim_inplace(tail);
            log_msg("NIX", "(%s) GC (%s): %s", users[i].name, g_cfg.nix_gc_age, tail[0] ? tail : "done");
        }
    }

    if (ran && before.ok) {
        FsStats after = read_fs_stats("/");
        if (after.ok && after.avail_b > before.avail_b) {
            uint64_t freed_mb = (after.avail_b - before.avail_b) / (1024ULL * 1024ULL);
            if (freed_mb > 0) log_msg("NIX", "Reclaimed ~%llu MiB on /", (unsigned long long)freed_mb);
        }
    }
}

static void run_fstrim(void) {
    char out[256] = "";
    char *const argv[] = { "fstrim", "-v", "/", NULL };
    int rc = run_cmd_timeout(argv, 120, out, sizeof(out));
    for (char *p = out; *p; p++) if (*p == '\n' || *p == '\r') *p = ' ';
    trim_inplace(out);
    if (rc == 0) log_msg("TRIM", "%s", out[0] ? out : "/ trimmed");
    else if (rc == 124) log_msg("TRIM", "fstrim timed out after 120s");
    else log_msg("TRIM", "fstrim rc=%d (%s)", rc, out);
}

/* ------------------------------------------------------------------------- */
/* OpenRC Service Watchdog (zero-fork check, backoff-guarded restart)        */
/* ------------------------------------------------------------------------- */

static bool service_enabled_in_runlevel(const char *svc) {
    char p[192];
    snprintf(p, sizeof(p), "/etc/runlevels/default/%.47s", svc);
    if (access(p, F_OK) == 0) return true;
    snprintf(p, sizeof(p), "/etc/runlevels/boot/%.47s", svc);
    return access(p, F_OK) == 0;
}

static bool service_process_alive(const char *svc) {
    /* 1. Check standard OpenRC pidfile /run/<svc>.pid */
    char pf[128];
    snprintf(pf, sizeof(pf), "/run/%.47s.pid", svc);
    long pid = 0;
    if (read_long_file(pf, &pid) && pid_is_alive_non_zombie((pid_t)pid))
        return true;

    /* 2. Check /run/openrc/daemons/<svc>/001/pid (supervise-daemon) */
    snprintf(pf, sizeof(pf), "/run/openrc/daemons/%.47s/001/pid", svc);
    if (read_long_file(pf, &pid) && pid_is_alive_non_zombie((pid_t)pid))
        return true;

    /* 3. Fallback by process comm name */
    const char *comm = svc;
    if (!strcmp(svc, "sysklogd")) {
        if (find_pid_by_comm("syslogd", -1) > 1) return true;
    }
    return find_pid_by_comm(comm, -1) > 1;
}

static void init_watchdog(WatchdogEntry wd[MAX_WATCHDOG], int *nwd) {
    *nwd = 0;
    char copy[256];
    snprintf(copy, sizeof(copy), "%s", g_cfg.watchdog_services);
    bool has_numpad = false;
    char *save = NULL;
    for (char *tok = strtok_r(copy, " \t,", &save); tok && *nwd < MAX_WATCHDOG; tok = strtok_r(NULL, " \t,", &save)) {
        if (!strcmp(tok, "fioren-keeper")) continue;
        if (!strcmp(tok, "fioren-numpad")) has_numpad = true;
        snprintf(wd[*nwd].name, sizeof(wd[*nwd].name), "%.47s", tok);
        wd[*nwd].fails = 0;
        wd[*nwd].next_retry_mono = 0.0;
        (*nwd)++;
    }
    /* Auto-watch optional fioren-numpad whenever enabled in OpenRC runlevels. */
    if (!has_numpad && *nwd < MAX_WATCHDOG && service_enabled_in_runlevel("fioren-numpad")) {
        snprintf(wd[*nwd].name, sizeof(wd[*nwd].name), "fioren-numpad");
        wd[*nwd].fails = 0;
        wd[*nwd].next_retry_mono = 0.0;
        (*nwd)++;
    }
}

static void tick_watchdog(WatchdogEntry wd[MAX_WATCHDOG], int nwd, double now_m) {
    for (int i = 0; i < nwd; i++) {
        if (!service_enabled_in_runlevel(wd[i].name)) continue;
        if (service_process_alive(wd[i].name)) {
            wd[i].fails = 0;
            continue;
        }
        /* Only auto-recover services OpenRC believes were started (respect manual `rc-service stop`). */
        char sp[160];
        snprintf(sp, sizeof(sp), "/run/openrc/started/%.47s", wd[i].name);
        if (access(sp, F_OK) != 0) continue;

        if (now_m < wd[i].next_retry_mono) continue;
        wd[i].fails++;
        double backoff = wd[i].fails == 1 ? 60.0 : (wd[i].fails == 2 ? 300.0 : 1800.0);
        wd[i].next_retry_mono = now_m + backoff;

        log_msg("WATCHDOG", "Service '%s' crashed (marked started but dead); recovering via rc-service (attempt %d)",
                wd[i].name, wd[i].fails);
        if (g_misc_count < MAX_CHILDREN - 2) {
            pid_t pid = fork();
            if (pid == 0) {
                alarm(20);
                set_idle_priority();
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                char *const argv[] = { "/sbin/rc-service", wd[i].name, "zap", "start", NULL };
                execv(argv[0], argv);
                execvp("rc-service", argv);
                _exit(127);
            } else if (pid > 0) {
                track_misc_child(pid);
            }
        }
    }
}

/* ------------------------------------------------------------------------- */
/* Maintenance orchestration (daily / weekly)                                */
/* ------------------------------------------------------------------------- */

static void write_ts_file(const char *path, time_t ts) {
    char buf[32];
    snprintf(buf, sizeof(buf), "%ld\n", (long)ts);
    (void)write_atomic_file(path, buf, 0644);
}

static void run_daily_sync(bool force, long sleep_grace_sec) {
    int lfd = acquire_flock(MAINT_LOCK_PATH, 0);
    if (lfd < 0) {
        if (force) fprintf(stderr, "fioren-keeper: maintenance already running\n");
        return;
    }
    set_idle_priority();
    rotate_logs();
    uint64_t tmp_freed = clean_tmp_at_path("/tmp", sleep_grace_sec);
    if (tmp_freed >= 4096)
        log_msg("TMP", "Freed %llu KiB from /tmp (FD/mmap-safe)", (unsigned long long)(tmp_freed / 1024));
    clean_user_caches();
    if (force || on_ac_or_enough_bat()) {
        run_nix_gc();
    } else {
        log_msg("NIX", "Deferred GC (discharging below %d%%)", g_cfg.min_bat_pct);
    }
    write_ts_file(LAST_DAILY_FILE, wall_sec());
    release_flock(lfd);
}

static void run_weekly_sync(long sleep_grace_sec) {
    int lfd = acquire_flock(MAINT_LOCK_PATH, 0);
    if (lfd < 0) return;
    if (!on_ac_or_enough_bat()) {
        write_ts_file(LAST_WDEF_FILE, wall_sec());
        log_msg("WEEKLY", "Deferred weekly maintenance (discharging below %d%%; retry in %lds)",
                g_cfg.min_bat_pct, g_cfg.weekly_defer_sec);
        release_flock(lfd);
        return;
    }
    set_idle_priority();
    rotate_logs();
    uint64_t tmp_freed = clean_tmp_at_path("/tmp", sleep_grace_sec);
    if (tmp_freed >= 4096)
        log_msg("TMP", "Freed %llu KiB from /tmp (FD/mmap-safe)", (unsigned long long)(tmp_freed / 1024));
    clean_user_caches();
    run_nix_gc();
    run_fstrim();

    FsStats rootfs = read_fs_stats("/");
    MemStats ms;
    read_mem_zram(&ms);
    log_msg("HEALTH", "Weekly: /=%d%% (%lluGiB avail) mem_avail=%d%% (%lluMiB) zram=%d%% up=%.1fh",
            rootfs.used_pct, (unsigned long long)(rootfs.avail_b / (1024ULL * 1024ULL * 1024ULL)),
            ms.avail_pct, (unsigned long long)(ms.avail_kb / 1024ULL),
            ms.zram_used_pct, boottime_sec() / 3600.0);

    time_t done = wall_sec();
    write_ts_file(LAST_DAILY_FILE, done);
    write_ts_file(LAST_WEEKLY_FILE, done);
    unlink(LAST_WDEF_FILE);
    release_flock(lfd);
}

static void launch_maint_async(bool weekly, long sleep_grace_sec) {
    if (g_maint_pid > 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        g_maint_pid = pid;
        return;
    }
    signal(SIGTERM, SIG_DFL);
    signal(SIGINT, SIG_DFL);
    if (weekly) run_weekly_sync(sleep_grace_sec);
    else run_daily_sync(false, sleep_grace_sec);
    _exit(0);
}

/* ------------------------------------------------------------------------- */
/* Status & Check commands (instant < 20ms, zero slow du /nix/store)         */
/* ------------------------------------------------------------------------- */

static void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b >= 1024ULL * 1024ULL * 1024ULL)
        snprintf(out, cap, "%.1fGi", (double)b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= 1024ULL * 1024ULL)
        snprintf(out, cap, "%.1fMi", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024ULL)
        snprintf(out, cap, "%lluKi", (unsigned long long)(b / 1024ULL));
    else
        snprintf(out, cap, "%lluB", (unsigned long long)b);
}

static void fmt_epoch(const char *path, char *out, size_t cap) {
    long ts = 0;
    if (!read_long_file(path, &ts) || ts <= 0) {
        snprintf(out, cap, "never");
        return;
    }
    time_t t = (time_t)ts;
    struct tm tm;
    localtime_r(&t, &tm);
    strftime(out, cap, "%Y-%m-%d %H:%M", &tm);
}

static void fmt_duration(double sec, char *out, size_t cap) {
    long s = (long)sec;
    if (s < 0) s = 0;
    long days = s / 86400; s %= 86400;
    long hrs  = s / 3600;  s %= 3600;
    long mins = s / 60;
    if (days > 0) snprintf(out, cap, "%ldd %ldh %ldm", days, hrs, mins);
    else if (hrs > 0) snprintf(out, cap, "%ldh %ldm", hrs, mins);
    else snprintf(out, cap, "%ldm %lds", mins, s % 60);
}

static int cmd_status(bool check_only) {
    Temps t;
    read_temps(&t);
    MemStats ms;
    read_mem_zram(&ms);
    ProcSentinel ps;
    scan_proc_sentinel(&ps);

    char gov[48] = "?", epp[48] = "?", boost[16] = "?", prof[48] = "?";
    (void)read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/scaling_governor", gov, sizeof(gov));
    (void)read_small_file("/sys/devices/system/cpu/cpu0/cpufreq/energy_performance_preference", epp, sizeof(epp));
    (void)read_cpu_boost_state(boost, sizeof(boost));
    (void)read_small_file("/sys/firmware/acpi/platform_profile", prof, sizeof(prof));

    const char *guard = (access(THERMAL_STATE, F_OK) == 0) ? "ACTIVE (cooling)" : "standby";
    pid_t kp_pid = find_pid_by_comm("fioren-keeper", getpid());
    if (kp_pid <= 1) {
        long pf_pid = 0;
        if (read_long_file("/run/fioren-keeper.pid", &pf_pid) &&
            pf_pid != (long)getpid() && pid_is_alive_non_zombie((pid_t)pf_pid))
            kp_pid = (pid_t)pf_pid;
    }
    bool eo_ok = service_process_alive("earlyoom");
    bool np_en = service_enabled_in_runlevel("fioren-numpad");
    bool np_ok = service_process_alive("fioren-numpad");
    bool wp_en = service_enabled_in_runlevel("wpa_supplicant");
    bool wp_ok = service_process_alive("wpa_supplicant");
    bool dh_ok = service_process_alive("dhcpcd");
    bool sy_ok = service_process_alive("sysklogd");

    double boot_s = boottime_sec();
    double active_s = mono_sec();
    double slept_s = boot_s > active_s ? (boot_s - active_s) : 0.0;
    char up_boot[48], up_act[48], up_slp[48];
    fmt_duration(boot_s, up_boot, sizeof(up_boot));
    fmt_duration(active_s, up_act, sizeof(up_act));
    fmt_duration(slept_s, up_slp, sizeof(up_slp));
    long susp_cnt = 0;
    (void)read_long_file(SUSPEND_CNT_FILE, &susp_cnt);

    FsStats fs_root = read_fs_stats("/");
    FsStats fs_efi  = read_fs_stats("/boot/efi");
    FsStats fs_tmp  = read_fs_stats("/tmp");
    FsStats fs_run  = read_fs_stats("/run");
    FsStats fs_shm  = read_fs_stats("/dev/shm");

    if (check_only) {
        int warns = 0;
        if (t.max_c >= g_cfg.temp_hot) { printf("WARN: high temp CPU=%dC GPU=%dC\n", t.cpu_c, t.gpu_c); warns++; }
        if (t.has_nvme && t.nvme_c >= g_cfg.nvme_warn) { printf("WARN: high NVMe temp %dC\n", t.nvme_c); warns++; }
        if (ms.avail_pct < g_cfg.mem_warn_pct) { printf("WARN: low MemAvailable %d%%\n", ms.avail_pct); warns++; }
        if (ms.has_zram && ms.zram_used_pct >= g_cfg.zram_warn_pct) { printf("WARN: zram0 high %d%%\n", ms.zram_used_pct); warns++; }
        if (fs_root.ok && (fs_root.used_pct >= g_cfg.disk_warn_pct || fs_root.inode_pct >= g_cfg.inode_warn_pct)) {
            printf("WARN: / disk=%d%% inode=%d%%\n", fs_root.used_pct, fs_root.inode_pct); warns++;
        }
        if (fs_tmp.ok && fs_tmp.used_pct >= g_cfg.tmpfs_warn_pct) { printf("WARN: /tmp %d%%\n", fs_tmp.used_pct); warns++; }
        if (fs_run.ok && fs_run.used_pct >= g_cfg.tmpfs_warn_pct) { printf("WARN: /run %d%%\n", fs_run.used_pct); warns++; }
        if (fs_shm.ok && fs_shm.used_pct >= g_cfg.tmpfs_warn_pct) { printf("WARN: /dev/shm %d%%\n", fs_shm.used_pct); warns++; }
        if (ps.zombies > 10) { printf("WARN: %d zombie processes (%s)\n", ps.zombies, ps.zombie_parents); warns++; }
        if (ps.high_fd_pct >= 80) { printf("WARN: %s FD usage %d/%d (%d%%)\n", ps.high_fd_proc, ps.high_fd_count, ps.high_fd_limit, ps.high_fd_pct); warns++; }
        if (warns == 0) printf("OK: system healthy (CPU=%dC GPU=%dC MemAvail=%d%% /= %d%% zombies=%d)\n",
                               t.cpu_c, t.gpu_c, ms.avail_pct, fs_root.used_pct, ps.zombies);
        return warns > 0 ? 2 : 0;
    }

    char m_used[24], m_tot[24], m_av[24], m_slab[24];
    uint64_t used_kb = ms.total_kb >= ms.avail_kb ? (ms.total_kb - ms.avail_kb) : 0;
    fmt_bytes(used_kb * 1024ULL, m_used, sizeof(m_used));
    fmt_bytes(ms.total_kb * 1024ULL, m_tot, sizeof(m_tot));
    fmt_bytes(ms.avail_kb * 1024ULL, m_av, sizeof(m_av));
    fmt_bytes(ms.slab_kb * 1024ULL, m_slab, sizeof(m_slab));

    char r_u[24], r_t[24], r_a[24], t_u[24], t_t[24], rn_u[24], rn_t[24], sh_u[24], sh_t[24];
    fmt_bytes(fs_root.used_b, r_u, sizeof(r_u)); fmt_bytes(fs_root.total_b, r_t, sizeof(r_t)); fmt_bytes(fs_root.avail_b, r_a, sizeof(r_a));
    fmt_bytes(fs_tmp.used_b, t_u, sizeof(t_u)); fmt_bytes(fs_tmp.total_b, t_t, sizeof(t_t));
    fmt_bytes(fs_run.used_b, rn_u, sizeof(rn_u)); fmt_bytes(fs_run.total_b, rn_t, sizeof(rn_t));
    fmt_bytes(fs_shm.used_b, sh_u, sizeof(sh_u)); fmt_bytes(fs_shm.total_b, sh_t, sizeof(sh_t));

    char ld[32], lw[32], ntp_line[160] = "never";
    fmt_epoch(LAST_DAILY_FILE, ld, sizeof(ld));
    fmt_epoch(LAST_WEEKLY_FILE, lw, sizeof(lw));
    {
        char raw[160];
        if (read_small_file(LAST_NTP_FILE, raw, sizeof(raw))) {
            long nts = 0; double off = 0, rtt = 0; char srv[64] = "", act[32] = "";
            if (sscanf(raw, "%ld %lf %lf %63s %31s", &nts, &off, &rtt, srv, act) >= 4) {
                time_t tt = (time_t)nts; struct tm tm; localtime_r(&tt, &tm);
                char ts[24]; strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M", &tm);
                snprintf(ntp_line, sizeof(ntp_line), "%s (%+.1fms via %s, %s)", ts, off, srv, act);
            }
        }
    }

    printf("fioren-keeper : %s", kp_pid > 1 ? "running" : "stopped");
    if (kp_pid > 1) printf(" (pid %d)", (int)kp_pid);
    printf(" | earlyoom=%s", eo_ok ? "ok" : "DOWN");
    if (np_en || np_ok) printf(" numpad=%s", np_ok ? "ok" : "DOWN");
    if (wp_en || wp_ok) printf(" wpa=%s", wp_ok ? "ok" : "DOWN");
    printf(" dhcp=%s syslog=%s\n", dh_ok ? "ok" : "DOWN", sy_ok ? "ok" : "DOWN");
    printf("uptime        : total=%s (active=%s, slept=%s, resumes=%ld)\n",
           up_boot, up_act, up_slp, susp_cnt);
    int abm = read_panel_power_savings();
    printf("thermal       : CPU=%dC", t.cpu_c);
    if (t.has_gpu) printf(" GPU=%dC", t.gpu_c);
    if (t.has_nvme) printf(" NVMe=%dC", t.nvme_c);
    if (t.has_bat) printf(" BAT=%dC", t.bat_c);
    printf(" | profile=%s gov=%s epp=%s boost=%s", prof, gov, epp, boost);
    if (abm >= 0) printf(" abm=%d", abm);
    printf(" | guard=%s\n", guard);
    printf("memory        : used=%s/%s avail=%s (%d%%) slab=%s\n",
           m_used, m_tot, m_av, ms.avail_pct, m_slab);
    if (ms.has_zram) {
        char zo[24], zc[24], zd[24];
        fmt_bytes(ms.zram_orig_b, zo, sizeof(zo));
        fmt_bytes(ms.zram_compr_b, zc, sizeof(zc));
        fmt_bytes(ms.zram_disk_b, zd, sizeof(zd));
        double ratio = ms.zram_compr_b > 0 ? (double)ms.zram_orig_b / (double)ms.zram_compr_b : 0.0;
        printf("zram0         : data=%s compr=%s (%.2fx) / %s (%d%%)\n", zo, zc, ratio, zd, ms.zram_used_pct);
    }
    printf("disk /        : %s/%s (%d%%, inode %d%%) avail=%s", r_u, r_t, fs_root.used_pct, fs_root.inode_pct, r_a);
    if (fs_efi.ok) printf(" | /boot/efi=%d%%", fs_efi.used_pct);
    printf("\n");
    printf("tmpfs         : /tmp=%s/%s(%d%%) /run=%s/%s(%d%%) /dev/shm=%s/%s(%d%%)\n",
           t_u, t_t, fs_tmp.used_pct, rn_u, rn_t, fs_run.used_pct, sh_u, sh_t, fs_shm.used_pct);
    printf("sentinel      : procs=%d zombies=%d", ps.total_procs, ps.zombies);
    if (ps.zombies > 0 && ps.zombie_parents[0])
        printf(" [%s]", ps.zombie_parents);
    if (ps.high_fd_proc[0])
        printf(" | max-daemon-fd=%s(%d/%d, %d%%)", ps.high_fd_proc, ps.high_fd_count, ps.high_fd_limit, ps.high_fd_pct);
    printf("\n");
    printf("clock / ntp   : %s\n", ntp_line);
    printf("maintenance   : last-daily=%s | last-weekly=%s\n", ld, lw);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Daemon main loop (timerfd CLOCK_BOOTTIME + signalfd, ZERO fork idle)      */
/* ------------------------------------------------------------------------- */

static bool recently_resumed(double now_m, double last_resume_m, time_t now_w) {
    if (last_resume_m > 0.0 && (now_m - last_resume_m) < (double)g_cfg.resume_grace_sec)
        return true;
    long lr = 0;
    if (read_long_file(LAST_RESUME_FILE, &lr) && lr > 0) {
        long diff = (long)now_w - lr;
        if (diff >= 0 && diff < g_cfg.resume_grace_sec) return true;
    }
    return false;
}

static int run_daemon(void) {
    if (geteuid() != 0) {
        fprintf(stderr, "fioren-keeper: root privileges required\n");
        return 1;
    }
    ensure_dirs();

    sigset_t smask;
    sigemptyset(&smask);
    sigaddset(&smask, SIGTERM);
    sigaddset(&smask, SIGINT);
    sigaddset(&smask, SIGHUP);
    sigaddset(&smask, SIGUSR1);
    sigaddset(&smask, SIGCHLD);
    sigprocmask(SIG_BLOCK, &smask, NULL);

    int sfd = signalfd(-1, &smask, SFD_CLOEXEC | SFD_NONBLOCK);
    int tfd = timerfd_create(CLOCK_BOOTTIME, TFD_CLOEXEC | TFD_NONBLOCK);
    if (sfd < 0 || tfd < 0) {
        perror("fioren-keeper: signalfd/timerfd_create");
        return 1;
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = 1;
    its.it_interval.tv_sec = g_cfg.poll_sec;
    timerfd_settime(tfd, 0, &its, NULL);

    WatchdogEntry wd[MAX_WATCHDOG];
    int nwd = 0;
    init_watchdog(wd, &nwd);

    double prev_sleep_total = boottime_sec() - mono_sec();
    double last_resume_m = -1000.0;
    long   recent_sleep_sec = 0;
    double resume_hook_at_m = 0.0;
    bool   resume_hook_pending = false;

    double last_crit_m = -1000.0;
    double last_nvme_warn_m = -1000.0;
    double last_mem_check_m = -1000.0;
    double last_mem_warn_m = -1000.0;
    double last_fs_warn_m = -1000.0;
    double last_wd_m = 0.0;
    double last_sent_m = -1000.0;
    double last_zombie_warn_m = -1000.0;
    double last_fd_warn_m = -1000.0;
    double last_ntp_m = -100000.0;
    int    lid_closed_streak = 0;
    bool   has_bat = has_system_battery();
    bool   prev_on_bat = has_bat ? is_on_battery() : false;
    if (has_bat)
        apply_panel_power_savings(prev_on_bat ? g_cfg.bat_panel_power_savings : 0);

    long susp_cnt = 0;
    (void)read_long_file(SUSPEND_CNT_FILE, &susp_cnt);

    log_msg("START", "fioren-keeper (pure-C) started (poll=%ds hot=%dC cool=%dC gc=%s ntp=%d)",
            g_cfg.poll_sec, g_cfg.temp_hot, g_cfg.temp_cool, g_cfg.nix_gc_age, g_cfg.ntp_enabled);

    bool running = true;
    while (running) {
        struct pollfd pfds[2] = {
            { .fd = sfd, .events = POLLIN },
            { .fd = tfd, .events = POLLIN },
        };
        int pr = poll(pfds, 2, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        bool force_tick = false;
        if (pfds[0].revents & POLLIN) {
            struct signalfd_siginfo si;
            while (read(sfd, &si, sizeof(si)) == (ssize_t)sizeof(si)) {
                if (si.ssi_signo == SIGTERM || si.ssi_signo == SIGINT) {
                    running = false;
                } else if (si.ssi_signo == SIGHUP) {
                    config_load(&g_cfg, CONF_PATH);
                    init_watchdog(wd, &nwd);
                    its.it_value.tv_sec = 1;
                    its.it_interval.tv_sec = g_cfg.poll_sec;
                    timerfd_settime(tfd, 0, &its, NULL);
                    log_msg("RELOAD", "Reloaded %s (poll=%ds hot=%dC cool=%dC)",
                            CONF_PATH, g_cfg.poll_sec, g_cfg.temp_hot, g_cfg.temp_cool);
                    force_tick = true;
                } else if (si.ssi_signo == SIGUSR1) {
                    force_tick = true;
                } else if (si.ssi_signo == SIGCHLD) {
                    reap_all_children();
                }
            }
        }
        if (!running) break;

        bool timer_fired = false;
        if (pfds[1].revents & POLLIN) {
            uint64_t exp = 0;
            while (read(tfd, &exp, sizeof(exp)) == (ssize_t)sizeof(exp)) {}
            timer_fired = true;
        }
        if (!timer_fired && !force_tick) continue;

        reap_all_children();

        double now_m = mono_sec();
        double now_b = boottime_sec();
        time_t now_w = wall_sec();

        /* 1. Automatic suspend/resume detection via CLOCK_BOOTTIME - CLOCK_MONOTONIC */
        double cur_sleep_total = now_b - now_m;
        double sleep_delta = cur_sleep_total - prev_sleep_total;
        if (sleep_delta > 5.0) {
            prev_sleep_total = cur_sleep_total;
            last_resume_m = now_m;
            recent_sleep_sec += (long)sleep_delta;
            if (recent_sleep_sec > 365L * 86400L) recent_sleep_sec = 365L * 86400L;
            susp_cnt++;
            char scbuf[32];
            snprintf(scbuf, sizeof(scbuf), "%ld\n", susp_cnt);
            (void)write_atomic_file(SUSPEND_CNT_FILE, scbuf, 0644);
            resume_hook_pending = true;
            resume_hook_at_m = now_m + 10.0; /* Let fioren-suspend 2.5s restore finish first */
            log_msg("RESUME", "Detected suspend/resume (slept %.0fs, total resumes=%ld)", sleep_delta, susp_cnt);
        } else if (sleep_delta < -5.0) {
            prev_sleep_total = cur_sleep_total;
        }
        /* Decay sleep_grace gradually once awake > 24h so old temp files eventually clean */
        if (recent_sleep_sec > 0 && (now_m - last_resume_m) > 86400.0)
            recent_sleep_sec = 0;

        /* 2. Post-resume health hook */
        if (resume_hook_pending && now_m >= resume_hook_at_m) {
            resume_hook_pending = false;
            reconcile_thermal_post_resume();
            if (g_cfg.ntp_enabled) {
                last_ntp_m = now_m;
                launch_sntp_async();
            }
        }

        /* 2b. AC <-> Battery transition auto-profile + AMD panel power savings (ABM) */
        if (has_bat) {
            bool cur_on_bat = is_on_battery();
            if (cur_on_bat != prev_on_bat) {
                prev_on_bat = cur_on_bat;
                int abm_lvl = cur_on_bat ? g_cfg.bat_panel_power_savings : 0;
                apply_panel_power_savings(abm_lvl);
                if (g_cfg.auto_ac_profile) {
                    const char *tgt = cur_on_bat ? g_cfg.bat_profile : g_cfg.ac_profile;
                    apply_profile_transition(tgt);
                    log_msg("POWER", "%s -> profile=%s abm=%d",
                            cur_on_bat ? "AC -> Battery" : "Battery -> AC", tgt, abm_lvl);
                } else {
                    log_msg("POWER", "%s -> abm=%d",
                            cur_on_bat ? "AC -> Battery" : "Battery -> AC", abm_lvl);
                }
            }
        }

        /* 3. Fast-path Thermal Guard (CPU / GPU / NVMe) */
        Temps t;
        read_temps(&t);
        bool cooling_active = (access(THERMAL_STATE, F_OK) == 0);
        if (t.max_c >= g_cfg.temp_hot && !cooling_active) {
            apply_cooling();
            log_msg("THERMAL", "Hot (CPU=%dC GPU=%dC >= %dC): forced quiet + epp=power + boost=0",
                    t.cpu_c, t.gpu_c, g_cfg.temp_hot);
            char body[128];
            snprintf(body, sizeof(body), "Suhu tinggi (%dC) — mode hemat aktif otomatis", t.max_c);
            notify_user_async("fioren-keeper", body);
        } else if (t.max_c <= g_cfg.temp_cool && cooling_active) {
            restore_cooling();
            log_msg("THERMAL", "Cooled (CPU=%dC GPU=%dC <= %dC): restored previous profile",
                    t.cpu_c, t.gpu_c, g_cfg.temp_cool);
        }
        if (t.max_c >= g_cfg.temp_crit && (now_m - last_crit_m) >= 300.0) {
            last_crit_m = now_m;
            char top[192];
            format_top_rss(top, sizeof(top));
            log_msg("CRITICAL", "Temp %dC >= %dC! Top RSS: %s", t.max_c, g_cfg.temp_crit, top);
            char body[128];
            snprintf(body, sizeof(body), "Suhu kritis %dC! Cek fioren-keeper status", t.max_c);
            notify_user_async("fioren-keeper", body);
        }
        if (t.has_nvme && t.nvme_c >= g_cfg.nvme_warn && (now_m - last_nvme_warn_m) >= 600.0) {
            last_nvme_warn_m = now_m;
            log_msg("NVME", "High NVMe temperature: %dC (>= %dC)", t.nvme_c, g_cfg.nvme_warn);
        }

        /* 4. Pocket-wake safety net (tracked child, ZERO zombies) */
        if (lid_is_closed() && !has_external_display() && is_on_battery() &&
            find_pid_by_comm("fioren-lock", -1) > 1) {
            lid_closed_streak++;
            if (lid_closed_streak >= 2 && g_suspend_pid <= 0 &&
                access("/usr/local/sbin/fioren-suspend", X_OK) == 0) {
                lid_closed_streak = 0;
                log_msg("LID", "Lid closed while locked on battery -> safety re-suspend");
                pid_t sp = fork();
                if (sp == 0) {
                    int dn = open("/dev/null", O_RDWR);
                    if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                    char *const argv[] = { "/usr/local/sbin/fioren-suspend", NULL };
                    execv(argv[0], argv);
                    _exit(127);
                } else if (sp > 0) {
                    g_suspend_pid = sp;
                }
            }
        } else {
            lid_closed_streak = 0;
        }

        /* 5. Memory + zram + Disk/Tmpfs/Inode check (every MEM_CHECK_SEC) */
        if (force_tick || (now_m - last_mem_check_m) >= (double)g_cfg.mem_check_sec) {
            last_mem_check_m = now_m;
            MemStats ms;
            read_mem_zram(&ms);
            if ((ms.total_kb > 0 && ms.avail_pct < g_cfg.mem_warn_pct) ||
                (ms.has_zram && ms.zram_used_pct >= g_cfg.zram_warn_pct)) {
                if ((now_m - last_mem_warn_m) >= 1800.0) {
                    last_mem_warn_m = now_m;
                    char top[192];
                    format_top_rss(top, sizeof(top));
                    log_msg("RAM", "Pressure: MemAvail=%d%% (%lluMiB) zram=%d%% slab=%lluMiB Top: %s",
                            ms.avail_pct, (unsigned long long)(ms.avail_kb / 1024ULL),
                            ms.zram_used_pct, (unsigned long long)(ms.slab_kb / 1024ULL), top);
                }
            }

            if ((now_m - last_fs_warn_m) >= 1800.0) {
                static const struct { const char *p; bool is_tmpfs; } fss[] = {
                    { "/", false }, { "/boot/efi", false },
                    { "/tmp", true }, { "/run", true }, { "/dev/shm", true }
                };
                for (size_t i = 0; i < sizeof(fss) / sizeof(fss[0]); i++) {
                    FsStats fs = read_fs_stats(fss[i].p);
                    if (!fs.ok) continue;
                    int lim = fss[i].is_tmpfs ? g_cfg.tmpfs_warn_pct : g_cfg.disk_warn_pct;
                    if (fs.used_pct >= lim || fs.inode_pct >= g_cfg.inode_warn_pct) {
                        last_fs_warn_m = now_m;
                        log_msg("DISK", "High usage on %s: space=%d%% inodes=%d%%",
                                fss[i].p, fs.used_pct, fs.inode_pct);
                        char body[128];
                        snprintf(body, sizeof(body), "Storage %s tinggi: %d%% (inode %d%%)",
                                 fss[i].p, fs.used_pct, fs.inode_pct);
                        notify_user_async("fioren-keeper", body);
                        break;
                    }
                }
            }
        }

        /* 6. Process Sentinel (zombies & daemon FD leaks, every SENTINEL_SEC) */
        if (force_tick || (now_m - last_sent_m) >= (double)g_cfg.sentinel_sec) {
            last_sent_m = now_m;
            ProcSentinel ps;
            scan_proc_sentinel(&ps);
            if (ps.zombies > 10 && (now_m - last_zombie_warn_m) >= 1800.0) {
                last_zombie_warn_m = now_m;
                log_msg("SENTINEL", "Zombie spike: %d zombies (%s)", ps.zombies, ps.zombie_parents);
            }
            if (ps.high_fd_pct >= 80 && (now_m - last_fd_warn_m) >= 1800.0) {
                last_fd_warn_m = now_m;
                log_msg("SENTINEL", "High FD count on %s: %d/%d (%d%%)",
                        ps.high_fd_proc, ps.high_fd_count, ps.high_fd_limit, ps.high_fd_pct);
            }
        }

        /* 7. OpenRC Service Watchdog (every WATCHDOG_SEC) */
        if ((now_m - last_wd_m) >= (double)g_cfg.watchdog_sec) {
            last_wd_m = now_m;
            tick_watchdog(wd, nwd, now_m);
        }

        /* 8. Periodic SNTPv4 clock sync (once per NTP_INTERVAL_SEC when online) */
        if (g_cfg.ntp_enabled && (now_m - last_ntp_m) >= (double)g_cfg.ntp_interval_sec) {
            last_ntp_m = now_m;
            launch_sntp_async();
        }

        /* 9. Async Daily / Weekly Maintenance */
        if (g_maint_pid <= 0 && !recently_resumed(now_m, last_resume_m, now_w) &&
            !(lid_is_closed() && !has_external_display())) {
            long lw = 0, lw_def = 0, ld = 0;
            (void)read_long_file(LAST_WEEKLY_FILE, &lw);
            (void)read_long_file(LAST_WDEF_FILE, &lw_def);
            long el_w = (long)now_w - lw;
            long el_def = (long)now_w - lw_def;
            bool need_weekly = false;
            if (lw == 0 || el_w < 0 || el_w >= g_cfg.weekly_sec) {
                if (lw_def == 0 || el_def < 0 || el_def >= g_cfg.weekly_defer_sec || on_ac_or_enough_bat())
                    need_weekly = true;
            }
            if (need_weekly) {
                launch_maint_async(true, recent_sleep_sec);
            } else {
                (void)read_long_file(LAST_DAILY_FILE, &ld);
                long el_d = (long)now_w - ld;
                if (ld == 0 || el_d < 0 || el_d >= g_cfg.daily_sec)
                    launch_maint_async(false, recent_sleep_sec);
            }
        }
    }

    if (g_maint_pid > 0) {
        kill(g_maint_pid, SIGTERM);
        int st = 0;
        while (waitpid(g_maint_pid, &st, 0) < 0 && errno == EINTR) {}
    }
    if (g_ntp_pid > 0) {
        kill(g_ntp_pid, SIGTERM);
        int st = 0;
        while (waitpid(g_ntp_pid, &st, 0) < 0 && errno == EINTR) {}
    }
    reap_all_children();
    if (access(THERMAL_STATE, F_OK) == 0) restore_cooling();
    close(tfd);
    close(sfd);
    log_msg("STOP", "fioren-keeper daemon stopped cleanly");
    return 0;
}

static void usage(FILE *f) {
    fprintf(f,
        "Usage: fioren-keeper [status|check|ntp|run|gc|trim|daemon|help]\n"
        "  status            Instant system health summary (default)\n"
        "  check             Non-mutating health audit (exit 0=ok, 2=warnings)\n"
        "  ntp [--check]     One-shot SNTPv4 clock check/sync\n"
        "  run               Run daily safe maintenance now (root)\n"
        "  gc                Run Nix garbage collection now (root)\n"
        "  trim              Run fstrim / now (root)\n"
        "  daemon            Run background maintainer daemon (root)\n");
}

int main(int argc, char **argv) {
    config_load(&g_cfg, CONF_PATH);
    const char *cmd = (argc > 1) ? argv[1] : "status";

    if (!strcmp(cmd, "status")) {
        return cmd_status(false);
    } else if (!strcmp(cmd, "check")) {
        return cmd_status(true);
    } else if (!strcmp(cmd, "ntp")) {
        bool dry = (argc > 2 && (!strcmp(argv[2], "--check") || !strcmp(argv[2], "--dry-run")));
        return run_sntp_sync(!dry && geteuid() == 0, true);
    } else if (!strcmp(cmd, "daemon")) {
        return run_daemon();
    } else if (!strcmp(cmd, "run")) {
        if (geteuid() != 0) { fprintf(stderr, "fioren-keeper: root required\n"); return 1; }
        ensure_dirs();
        run_daily_sync(true, 0);
        return cmd_status(false);
    } else if (!strcmp(cmd, "gc")) {
        if (geteuid() != 0) { fprintf(stderr, "fioren-keeper: root required\n"); return 1; }
        ensure_dirs();
        int lfd = acquire_flock(MAINT_LOCK_PATH, 0);
        if (lfd < 0) { fprintf(stderr, "fioren-keeper: maintenance already running\n"); return 1; }
        set_idle_priority();
        run_nix_gc();
        release_flock(lfd);
        return 0;
    } else if (!strcmp(cmd, "trim")) {
        if (geteuid() != 0) { fprintf(stderr, "fioren-keeper: root required\n"); return 1; }
        ensure_dirs();
        int lfd = acquire_flock(MAINT_LOCK_PATH, 0);
        if (lfd < 0) { fprintf(stderr, "fioren-keeper: maintenance already running\n"); return 1; }
        set_idle_priority();
        run_fstrim();
        release_flock(lfd);
        return 0;
    } else if (!strcmp(cmd, "--test-clean-tmp") && argc > 2) {
        /* Safe sandbox self-test hook for FD-aware cleanup verification */
        uint64_t freed = clean_tmp_at_path(argv[2], 0);
        printf("freed=%llu\n", (unsigned long long)freed);
        return 0;
    } else if (!strcmp(cmd, "help") || !strcmp(cmd, "-h") || !strcmp(cmd, "--help")) {
        usage(stdout);
        return 0;
    }
    usage(stderr);
    return 1;
}

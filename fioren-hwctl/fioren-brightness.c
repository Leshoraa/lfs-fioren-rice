/*
 * fioren-brightness — zero-fork native sysfs backlight controller for /usr/local/bin/brightness.
 *
 * Writes exact 1% steps directly to the best /sys/class/backlight device
 * (preferring raw > platform > firmware) and wakes fioren-bar immediately via
 * SIGRTMIN + 6 so holding brightness glides smoothly while fioren-bar keeps
 * its lean 500 ms idle poll interval.
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool read_long_file(const char *path, long *out) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[64];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf) return false;
    *out = v;
    return true;
}

static bool write_long_file(const char *path, long v) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    char buf[32];
    int n = snprintf(buf, sizeof(buf), "%ld\n", v);
    ssize_t w = (n > 0) ? write(fd, buf, (size_t)n) : -1;
    close(fd);
    return w == n;
}

static int backlight_type_rank(const char *name) {
    char tp[320], buf[32];
    snprintf(tp, sizeof(tp), "/sys/class/backlight/%.200s/type", name);
    int fd = open(tp, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 1;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
        buf[--n] = '\0';
    if (strcmp(buf, "raw") == 0) return 4;
    if (strcmp(buf, "platform") == 0) return 3;
    if (strcmp(buf, "firmware") == 0) return 2;
    return 1;
}

static bool find_bl_dir(char *out, size_t cap) {
    DIR *d = opendir("/sys/class/backlight");
    if (!d) return false;
    char best[256] = "";
    int best_rank = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char cand[320];
        snprintf(cand, sizeof(cand), "/sys/class/backlight/%.200s/brightness", de->d_name);
        if (access(cand, F_OK) != 0) continue;
        int rank = backlight_type_rank(de->d_name);
        if (rank > best_rank) {
            best_rank = rank;
            snprintf(best, sizeof(best), "/sys/class/backlight/%.200s", de->d_name);
        }
    }
    closedir(d);
    if (!best[0]) return false;
    snprintf(out, cap, "%s", best);
    return true;
}

static bool pid_catches_sig(pid_t pid, int sig) {
    char p[64], buf[4096];
    snprintf(p, sizeof(p), "/proc/%d/status", (int)pid);
    int fd = open(p, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    const char *k = strstr(buf, "SigCgt:\t");
    if (!k) return false;
    unsigned long long mask = strtoull(k + 8, NULL, 16);
    return (sig >= 1 && sig <= 64) && ((mask & (1ULL << (sig - 1))) != 0);
}

static void signal_fioren_bar(void) {
    DIR *d = opendir("/proc");
    if (!d) return;
    int sig = SIGRTMIN + 6;
    uid_t me = getuid();
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!isdigit((unsigned char)de->d_name[0])) continue;
        pid_t pid = (pid_t)atoi(de->d_name);
        if (pid <= 1) continue;
        char p[64], comm[64] = "";
        snprintf(p, sizeof(p), "/proc/%d/comm", (int)pid);
        struct stat st;
        if (stat(p, &st) != 0 || st.st_uid != me) continue;
        int fd = open(p, O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        ssize_t n = read(fd, comm, sizeof(comm) - 1);
        close(fd);
        if ((n == 10 && memcmp(comm, "fioren-bar", 10) == 0) ||
            (n == 11 && memcmp(comm, "fioren-bar\n", 11) == 0)) {
            if (pid_catches_sig(pid, sig))
                kill(pid, sig);
        }
    }
    closedir(d);
}

int main(int argc, char **argv) {
    const char *cmd = (argc > 1) ? argv[1] : "get";
    int delta = 0;
    if (!strcmp(cmd, "up")) delta = 1;
    else if (!strcmp(cmd, "down")) delta = -1;
    else if (strcmp(cmd, "get") != 0) {
        fprintf(stderr, "usage: brightness up|down|get\n");
        return 1;
    }

    char dir[256];
    if (!find_bl_dir(dir, sizeof(dir))) {
        fprintf(stderr, "fioren-brightness: no backlight device\n");
        return 1;
    }
    char bp[320], mp[320];
    snprintf(bp, sizeof(bp), "%s/brightness", dir);
    snprintf(mp, sizeof(mp), "%s/max_brightness", dir);
    long cur = 0, mx = 0;
    if (!read_long_file(bp, &cur) || !read_long_file(mp, &mx) || mx <= 0) {
        fprintf(stderr, "fioren-brightness: failed reading backlight\n");
        return 1;
    }
    int cur_pct = (int)lround((double)cur * 100.0 / (double)mx);
    if (cur_pct < 0) cur_pct = 0;
    if (cur_pct > 100) cur_pct = 100;
    if (delta == 0) {
        printf("%d%%\n", cur_pct);
        return 0;
    }
    if (delta < 0 && cur <= 1)
        return 0;
    int tgt = cur_pct + delta;
    if (tgt < 1) tgt = 1;
    if (tgt > 100) tgt = 100;
    long nv = (long)lround((double)tgt * (double)mx / 100.0);
    if (nv < 1) nv = 1;
    if (nv > mx) nv = mx;
    /* Guarantee strict monotonicity: down never jumps up (even when cur rounds to 0%), up never drops. */
    if (delta < 0 && nv >= cur) {
        nv = (cur > 1) ? cur - 1 : 1;
    } else if (delta > 0 && nv <= cur) {
        nv = (cur < mx) ? cur + 1 : mx;
    }
    if (nv == cur) return 0;
    if (!write_long_file(bp, nv)) {
        fprintf(stderr, "fioren-brightness: failed writing %s (%s)\n", bp, strerror(errno));
        return 1;
    }
    signal_fioren_bar();
    return 0;
}

/*
 * wifi-tui — minimal, resilient pure-C11 Wi-Fi TUI for Fioren LFS
 * (iw + wpa_supplicant/wpa_cli + dhcpcd, zero Python, zero ncurses).
 *
 * Features:
 *   - Shared flock(/run/fioren-wifictl/op.lock) serialization with fioren-wifictl
 *   - Preserves all global wpa_supplicant directives & non-quoted/enterprise blocks
 *   - Live wpa_cli reconfigure/select_network without dropping MAC/DHCP leases
 *   - Always re-enables backup saved networks so auto-reconnect survives roam/suspend
 *   - Atomic 0600 config writes + explicit password memory wiping
 *   - Flicker-free single-buffer ANSI/termios UI with 5s live status refresh & resize
 *
 * Usage:
 *   doas /usr/local/sbin/wifi-tui          (interactive TUI, root required)
 *   /usr/local/sbin/wifi-tui --status      (read-only Wi-Fi interface/link summary)
 */
#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

#ifdef WIFI_TUI_TEST_MODE
static const char *g_test_root = "";
static char *wt_path(char *buf, size_t cap, const char *p) {
    if (g_test_root && g_test_root[0])
        snprintf(buf, cap, "%s%s", g_test_root, p);
    else
        snprintf(buf, cap, "%s", p);
    return buf;
}
#define WP(buf, p) wt_path((buf), sizeof(buf), (p))
#else
#define WP(buf, p) (snprintf((buf), sizeof(buf), "%s", (p)), (buf))
#endif

#define CONF_PATH          "/etc/wpa_supplicant/wpa_supplicant.conf"
#define CONFD_PATH         "/etc/conf.d/wpa_supplicant"
#define LOCK_DIR           "/run/fioren-wifictl"
#define LOCK_PATH          "/run/fioren-wifictl/op.lock"
#define STATUS_REFRESH_MS  5000

/* ---- Small utilities ---- */

static void wipe_mem(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static void sleep_ms(int ms) {
    struct timespec req = { ms / 1000, (long)(ms % 1000) * 1000000L };
    struct timespec rem = { 0, 0 };
    while (nanosleep(&req, &rem) < 0 && errno == EINTR)
        req = rem;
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

static bool read_small_trimmed(const char *path, char *out, size_t cap) {
    out[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t r = read(fd, out, cap - 1);
    close(fd);
    if (r <= 0) { out[0] = '\0'; return false; }
    out[r] = '\0';
    char *s = out;
    while (*s && isspace((unsigned char)*s)) s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    size_t n = strlen(out);
    while (n > 0 && isspace((unsigned char)out[n - 1])) out[--n] = '\0';
    return n > 0;
}

static bool is_exec_file(const char *p) {
    struct stat st;
    return p && p[0] && stat(p, &st) == 0 && S_ISREG(st.st_mode) && access(p, X_OK) == 0;
}

static void bin_path(const char *name, const char *fallback, char *out, size_t cap) {
    const char *path = getenv("PATH");
    if (path) {
        const char *p = path;
        while (*p) {
            const char *col = strchr(p, ':');
            size_t len = col ? (size_t)(col - p) : strlen(p);
            char cand[PATH_MAX];
            if (len > 0 && len + 1 + strlen(name) + 1 < sizeof(cand)) {
                memcpy(cand, p, len);
                cand[len] = '/';
                strcpy(cand + len + 1, name);
                if (is_exec_file(cand)) {
                    snprintf(out, cap, "%s", cand);
                    return;
                }
            }
            if (!col) break;
            p = col + 1;
        }
    }
    snprintf(out, cap, "%s", fallback);
}

/* ---- Dynamic string builder ---- */

typedef struct {
    char  *data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_init(StrBuf *sb) {
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static void sb_free(StrBuf *sb) {
    free(sb->data);
    sb->data = NULL;
    sb->len = 0;
    sb->cap = 0;
}

static bool sb_append_n(StrBuf *sb, const char *s, size_t n) {
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 256;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char *nb = realloc(sb->data, ncap);
        if (!nb) return false;
        sb->data = nb;
        sb->cap = ncap;
    }
    if (n > 0) memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
    return true;
}

static bool sb_append(StrBuf *sb, const char *s) {
    return sb_append_n(sb, s, strlen(s));
}

static bool sb_appendf(StrBuf *sb, const char *fmt, ...) {
    char tmp[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) return false;
    if ((size_t)n < sizeof(tmp))
        return sb_append_n(sb, tmp, (size_t)n);
    char *big = malloc((size_t)n + 1);
    if (!big) return false;
    va_start(ap, fmt);
    vsnprintf(big, (size_t)n + 1, fmt, ap);
    va_end(ap);
    bool ok = sb_append_n(sb, big, (size_t)n);
    free(big);
    return ok;
}

/* ---- Bounded non-shell subprocess runner ---- */

typedef struct {
    int    rc;
    StrBuf out;
    StrBuf err;
} CmdRes;

static void cmdres_free(CmdRes *r) {
    sb_free(&r->out);
    sb_free(&r->err);
}

static CmdRes run_cmd(char *const argv[], const char *stdin_text, int timeout_ms) {
    CmdRes res;
    res.rc = 127;
    sb_init(&res.out);
    sb_init(&res.err);

    int out_p[2] = {-1, -1}, err_p[2] = {-1, -1}, in_p[2] = {-1, -1};
    if (pipe(out_p) != 0 || pipe(err_p) != 0 || (stdin_text && pipe(in_p) != 0)) {
        if (out_p[0] >= 0) { close(out_p[0]); close(out_p[1]); }
        if (err_p[0] >= 0) { close(err_p[0]); close(err_p[1]); }
        if (in_p[0] >= 0) { close(in_p[0]); close(in_p[1]); }
        sb_append(&res.err, "pipe failed");
        return res;
    }

    int fds_cloexec[] = { out_p[0], out_p[1], err_p[0], err_p[1], in_p[0], in_p[1] };
    for (size_t i = 0; i < 6; i++) {
        if (fds_cloexec[i] >= 0) (void)fcntl(fds_cloexec[i], F_SETFD, FD_CLOEXEC);
    }

    pid_t pid = fork();
    if (pid < 0) {
        for (size_t i = 0; i < 6; i++) if (fds_cloexec[i] >= 0) close(fds_cloexec[i]);
        sb_append(&res.err, strerror(errno));
        return res;
    }
    if (pid == 0) {
        if (stdin_text) {
            dup2(in_p[0], STDIN_FILENO);
        } else {
            int dn = open("/dev/null", O_RDONLY);
            if (dn >= 0) {
                if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
        }
        dup2(out_p[1], STDOUT_FILENO);
        dup2(err_p[1], STDERR_FILENO);
        for (size_t i = 0; i < 6; i++) if (fds_cloexec[i] >= 0) close(fds_cloexec[i]);
        signal(SIGPIPE, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        execvp(argv[0], argv);
        _exit(127);
    }

    close(out_p[1]);
    close(err_p[1]);
    if (stdin_text) {
        close(in_p[0]);
        (void)write_all_fd(in_p[1], stdin_text, strlen(stdin_text));
        close(in_p[1]);
    }

    int fl0 = fcntl(out_p[0], F_GETFL, 0);
    if (fl0 >= 0) (void)fcntl(out_p[0], F_SETFL, fl0 | O_NONBLOCK);
    int fl1 = fcntl(err_p[0], F_GETFL, 0);
    if (fl1 >= 0) (void)fcntl(err_p[0], F_SETFL, fl1 | O_NONBLOCK);

    int64_t deadline = mono_ms() + timeout_ms;
    bool out_open = true, err_open = true, timed_out = false;
    const size_t cap_bytes = 512 * 1024;

    while (out_open || err_open) {
        int64_t rem = deadline - mono_ms();
        if (rem <= 0) { timed_out = true; break; }
        struct pollfd pfds[2];
        int np = 0, oi = -1, ei = -1;
        if (out_open) { oi = np; pfds[np++] = (struct pollfd){ .fd = out_p[0], .events = POLLIN }; }
        if (err_open) { ei = np; pfds[np++] = (struct pollfd){ .fd = err_p[0], .events = POLLIN }; }
        int pr = poll(pfds, (nfds_t)np, (int)(rem > 2000 ? 2000 : rem));
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) continue;
        char buf[4096];
        if (oi >= 0 && (pfds[oi].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(out_p[0], buf, sizeof(buf));
            if (r > 0) {
                if (res.out.len < cap_bytes) sb_append_n(&res.out, buf, (size_t)r);
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                out_open = false;
            }
        }
        if (ei >= 0 && (pfds[ei].revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t r = read(err_p[0], buf, sizeof(buf));
            if (r > 0) {
                if (res.err.len < cap_bytes) sb_append_n(&res.err, buf, (size_t)r);
            } else if (r == 0 || (errno != EAGAIN && errno != EINTR)) {
                err_open = false;
            }
        }
    }
    close(out_p[0]);
    close(err_p[0]);

    if (timed_out) {
        (void)kill(pid, SIGKILL);
        int st = 0;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        res.rc = 124;
        sb_free(&res.err);
        sb_append(&res.err, "timeout");
        return res;
    }

    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(st)) res.rc = WEXITSTATUS(st);
    else if (WIFSIGNALED(st)) res.rc = 128 + WTERMSIG(st);
    else res.rc = 1;
    if (!res.out.data) sb_append(&res.out, "");
    if (!res.err.data) sb_append(&res.err, "");
    return res;
}

/* ---- Shared op.lock with fioren-wifictl ---- */

static int acquire_op_lock(int timeout_ms, char *err_out, size_t err_cap) {
    char ldir[PATH_MAX], lpath[PATH_MAX];
    WP(ldir, LOCK_DIR);
    WP(lpath, LOCK_PATH);
    (void)mkdir(ldir, 0700);
    int fd = open(lpath, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) {
        snprintf(err_out, err_cap, "Gagal membuka lock %.140s: %s", lpath, strerror(errno));
        return -1;
    }
    int64_t deadline = mono_ms() + timeout_ms;
    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0)
            return fd;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            snprintf(err_out, err_cap, "flock gagal: %s", strerror(errno));
            close(fd);
            return -1;
        }
        if (mono_ms() >= deadline) {
            snprintf(err_out, err_cap, "Operasi Wi-Fi lain sedang berjalan, coba lagi sebentar.");
            close(fd);
            return -1;
        }
        sleep_ms(50);
    }
}

static void release_op_lock(int fd) {
    if (fd >= 0) {
        (void)flock(fd, LOCK_UN);
        close(fd);
    }
}

/* ---- Hardware / iw / wpa_cli helpers ---- */

static bool find_iface(char *out, size_t cap) {
    out[0] = '\0';
    char iw[PATH_MAX];
    bin_path("iw", "/usr/sbin/iw", iw, sizeof(iw));
    char *argv[] = { iw, "dev", NULL };
    CmdRes r = run_cmd(argv, NULL, 5000);
    if (r.out.data) {
        char *p = r.out.data;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            char *s = p;
            while (*s == ' ' || *s == '\t') s++;
            if (strncmp(s, "Interface", 9) == 0 && (s[9] == ' ' || s[9] == '\t')) {
                s += 9;
                while (*s == ' ' || *s == '\t') s++;
                char *e = s;
                while (*e && !isspace((unsigned char)*e)) e++;
                if (e > s) {
                    size_t n = (size_t)(e - s);
                    if (n >= cap) n = cap - 1;
                    memcpy(out, s, n);
                    out[n] = '\0';
                    cmdres_free(&r);
                    return true;
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    cmdres_free(&r);

    struct dirent **nl = NULL;
    int cnt = scandir("/sys/class/net", &nl, NULL, alphasort);
    if (cnt > 0) {
        for (int i = 0; i < cnt; i++) {
            if (nl[i]->d_name[0] != '.') {
                char wp[PATH_MAX];
                struct stat st;
                if ((size_t)snprintf(wp, sizeof(wp), "/sys/class/net/%s/wireless", nl[i]->d_name) < sizeof(wp) &&
                    stat(wp, &st) == 0 && S_ISDIR(st.st_mode)) {
                    snprintf(out, cap, "%.63s", nl[i]->d_name);
                    for (int j = 0; j < cnt; j++) free(nl[j]);
                    free(nl);
                    return true;
                }
            }
        }
        for (int j = 0; j < cnt; j++) free(nl[j]);
        free(nl);
    }
    return false;
}

static const char *detect_rfkill_state(void) {
    DIR *d = opendir("/sys/class/rfkill");
    if (!d) return "on";
    bool hard = false, soft = false;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char tp[PATH_MAX], hp[PATH_MAX], sp[PATH_MAX], buf[32];
        if ((size_t)snprintf(tp, sizeof(tp), "/sys/class/rfkill/%s/type", de->d_name) >= sizeof(tp))
            continue;
        if (!read_small_trimmed(tp, buf, sizeof(buf)) || strcmp(buf, "wlan") != 0)
            continue;
        if ((size_t)snprintf(hp, sizeof(hp), "/sys/class/rfkill/%s/hard", de->d_name) < sizeof(hp) &&
            read_small_trimmed(hp, buf, sizeof(buf)) && strcmp(buf, "1") == 0)
            hard = true;
        if ((size_t)snprintf(sp, sizeof(sp), "/sys/class/rfkill/%s/soft", de->d_name) < sizeof(sp) &&
            read_small_trimmed(sp, buf, sizeof(buf)) && strcmp(buf, "1") == 0)
            soft = true;
    }
    closedir(d);
    if (hard) return "hard";
    if (soft) return "soft";
    return "on";
}

static bool ensure_radio_up(const char *iface, char *err_out, size_t err_cap) {
    const char *rf = detect_rfkill_state();
    if (strcmp(rf, "hard") == 0) {
        snprintf(err_out, err_cap, "Wi-Fi dikunci oleh tombol hardware (rfkill hard-block).");
        return false;
    }
    if (strcmp(rf, "soft") == 0) {
        char rfk[PATH_MAX];
        bin_path("rfkill", "/usr/sbin/rfkill", rfk, sizeof(rfk));
        if (is_exec_file(rfk)) {
            char *argv[] = { rfk, "unblock", "wifi", NULL };
            CmdRes r = run_cmd(argv, NULL, 5000);
            cmdres_free(&r);
        }
    }
    char ipb[PATH_MAX];
    bin_path("ip", "/usr/sbin/ip", ipb, sizeof(ipb));
    char *argv[] = { ipb, "link", "set", (char *)iface, "up", NULL };
    CmdRes r = run_cmd(argv, NULL, 5000);
    cmdres_free(&r);
    return true;
}

static bool wpa_ctrl_available(const char *iface) {
    if (!iface || !iface[0]) return false;
    char sock[PATH_MAX], wcli[PATH_MAX];
    snprintf(sock, sizeof(sock), "/run/wpa_supplicant/%s", iface);
    bin_path("wpa_cli", "/usr/sbin/wpa_cli", wcli, sizeof(wcli));
    return access(sock, F_OK) == 0 && is_exec_file(wcli);
}

static CmdRes wpa_cli_1(const char *iface, const char *arg1, int timeout_ms) {
    char wcli[PATH_MAX];
    bin_path("wpa_cli", "/usr/sbin/wpa_cli", wcli, sizeof(wcli));
    char *argv[] = { wcli, "-i", (char *)iface, (char *)arg1, NULL };
    return run_cmd(argv, NULL, timeout_ms);
}

static CmdRes wpa_cli_2(const char *iface, const char *arg1, const char *arg2, int timeout_ms) {
    char wcli[PATH_MAX];
    bin_path("wpa_cli", "/usr/sbin/wpa_cli", wcli, sizeof(wcli));
    char *argv[] = { wcli, "-i", (char *)iface, (char *)arg1, (char *)arg2, NULL };
    return run_cmd(argv, NULL, timeout_ms);
}

static void unescape_wpa_ssid(const char *raw, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; raw[i] && o + 1 < cap; ) {
        if (raw[i] == '\\' && raw[i + 1]) {
            if (raw[i + 1] == 'x' && raw[i + 2] && raw[i + 3] &&
                isxdigit((unsigned char)raw[i + 2]) && isxdigit((unsigned char)raw[i + 3])) {
                char hx[3] = { raw[i + 2], raw[i + 3], '\0' };
                unsigned long v = strtoul(hx, NULL, 16);
                out[o++] = (v < 0x20 || v == 0x7f) ? ' ' : (char)v;
                i += 4;
                continue;
            }
            out[o++] = raw[i + 1];
            i += 2;
        } else {
            out[o++] = raw[i++];
        }
    }
    out[o] = '\0';
}

static bool current_ssid(const char *iface, char *out, size_t cap) {
    out[0] = '\0';
    char iw[PATH_MAX];
    bin_path("iw", "/usr/sbin/iw", iw, sizeof(iw));
    char *argv[] = { iw, "dev", (char *)iface, "link", NULL };
    CmdRes r = run_cmd(argv, NULL, 5000);
    if (r.out.data) {
        char *p = r.out.data;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            char *s = p;
            while (*s == ' ' || *s == '\t') s++;
            if (strncmp(s, "SSID:", 5) == 0) {
                s += 5;
                while (*s == ' ' || *s == '\t') s++;
                size_t n = strlen(s);
                while (n > 0 && (s[n - 1] == '\r' || s[n - 1] == ' ' || s[n - 1] == '\t')) s[--n] = '\0';
                if (n > 0) {
                    unescape_wpa_ssid(s, out, cap);
                    cmdres_free(&r);
                    return true;
                }
            }
            if (!nl) break;
            p = nl + 1;
        }
    }
    cmdres_free(&r);
    return false;
}

static bool current_ip(const char *iface, char *out, size_t cap) {
    out[0] = '\0';
    char ipb[PATH_MAX];
    bin_path("ip", "/usr/sbin/ip", ipb, sizeof(ipb));
    char *argv[] = { ipb, "-4", "-o", "addr", "show", "dev", (char *)iface, NULL };
    CmdRes r = run_cmd(argv, NULL, 5000);
    if (r.out.data) {
        char *in = strstr(r.out.data, "inet ");
        if (in) {
            in += 5;
            while (*in == ' ') in++;
            char *e = in;
            while (*e && !isspace((unsigned char)*e)) e++;
            if (e > in) {
                size_t n = (size_t)(e - in);
                if (n >= cap) n = cap - 1;
                memcpy(out, in, n);
                out[n] = '\0';
                cmdres_free(&r);
                return true;
            }
        }
    }
    cmdres_free(&r);
    return false;
}

/* ---- wpa_supplicant.conf preservation parser & writer ---- */

typedef struct {
    char *ssid;
    char *block;
} SavedNet;

typedef struct {
    char     **global_lines;
    size_t     nglobal;
    SavedNet  *saved;
    size_t     nsaved;
    char     **opaque;
    size_t     nopaque;
} WpaConfig;

static void wpaconf_free(WpaConfig *c) {
    for (size_t i = 0; i < c->nglobal; i++) free(c->global_lines[i]);
    free(c->global_lines);
    for (size_t i = 0; i < c->nsaved; i++) {
        free(c->saved[i].ssid);
        free(c->saved[i].block);
    }
    free(c->saved);
    for (size_t i = 0; i < c->nopaque; i++) free(c->opaque[i]);
    free(c->opaque);
    memset(c, 0, sizeof(*c));
}

static bool wpaconf_push_str(char ***arr, size_t *cnt, const char *s, bool prepend) {
    char *dup = strdup(s);
    if (!dup) return false;
    char **na = realloc(*arr, (*cnt + 1) * sizeof(*na));
    if (!na) { free(dup); return false; }
    *arr = na;
    if (prepend && *cnt > 0) {
        memmove(&(*arr)[1], &(*arr)[0], (*cnt) * sizeof(*na));
        (*arr)[0] = dup;
    } else {
        (*arr)[*cnt] = dup;
    }
    (*cnt)++;
    return true;
}

static int wpaconf_find_saved(const WpaConfig *c, const char *ssid) {
    for (size_t i = 0; i < c->nsaved; i++) {
        if (strcmp(c->saved[i].ssid, ssid) == 0) return (int)i;
    }
    return -1;
}

static bool wpaconf_set_saved(WpaConfig *c, const char *ssid, const char *block, bool move_dup_to_opaque) {
    int idx = wpaconf_find_saved(c, ssid);
    if (idx >= 0) {
        if (move_dup_to_opaque && strcmp(c->saved[idx].block, block) != 0)
            (void)wpaconf_push_str(&c->opaque, &c->nopaque, c->saved[idx].block, false);
        char *nb = strdup(block);
        if (!nb) return false;
        free(c->saved[idx].block);
        c->saved[idx].block = nb;
        return true;
    }
    SavedNet *ns = realloc(c->saved, (c->nsaved + 1) * sizeof(*ns));
    if (!ns) return false;
    c->saved = ns;
    c->saved[c->nsaved].ssid = strdup(ssid);
    c->saved[c->nsaved].block = strdup(block);
    if (!c->saved[c->nsaved].ssid || !c->saved[c->nsaved].block) {
        free(c->saved[c->nsaved].ssid);
        free(c->saved[c->nsaved].block);
        return false;
    }
    c->nsaved++;
    return true;
}

static void wpaconf_del_saved(WpaConfig *c, const char *ssid) {
    int idx = wpaconf_find_saved(c, ssid);
    if (idx < 0) return;
    free(c->saved[idx].ssid);
    free(c->saved[idx].block);
    if ((size_t)idx + 1 < c->nsaved)
        memmove(&c->saved[idx], &c->saved[idx + 1], (c->nsaved - (size_t)idx - 1) * sizeof(SavedNet));
    c->nsaved--;
}

static bool extract_quoted_ssid_from_body(const char *body, size_t len, char *out, size_t cap) {
    const char *p = body, *end = body + len;
    while (p < end) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *le = nl ? nl : end;
        const char *s = p;
        while (s < le && (*s == ' ' || *s == '\t')) s++;
        if (le - s >= 6 && memcmp(s, "ssid=\"", 6) == 0) {
            const char *q = s + 6;
            const char *qend = NULL;
            while (q < le) {
                if (*q == '\\' && q + 1 < le) { q += 2; continue; }
                if (*q == '"') { qend = q; break; }
                q++;
            }
            if (qend) {
                size_t rawlen = (size_t)(qend - (s + 6));
                char raw[512];
                if (rawlen >= sizeof(raw)) rawlen = sizeof(raw) - 1;
                memcpy(raw, s + 6, rawlen);
                raw[rawlen] = '\0';
                unescape_wpa_ssid(raw, out, cap);
                return true;
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static bool wpaconf_has_global_key(const WpaConfig *c, const char *key) {
    size_t klen = strlen(key);
    for (size_t i = 0; i < c->nglobal; i++) {
        const char *ln = c->global_lines[i];
        while (*ln == ' ' || *ln == '\t') ln++;
        const char *eq = strchr(ln, '=');
        if (!eq) continue;
        const char *ke = eq;
        while (ke > ln && (*(ke - 1) == ' ' || *(ke - 1) == '\t')) ke--;
        if ((size_t)(ke - ln) == klen && memcmp(ln, key, klen) == 0)
            return true;
    }
    return false;
}

static bool read_wpa_config(WpaConfig *cfg, char *err_out, size_t err_cap) {
    memset(cfg, 0, sizeof(*cfg));
    char cp[PATH_MAX];
    WP(cp, CONF_PATH);

    struct stat st;
    if (stat(cp, &st) != 0) {
        if (errno == ENOENT) {
            (void)wpaconf_push_str(&cfg->global_lines, &cfg->nglobal, "ctrl_interface=/run/wpa_supplicant", false);
            (void)wpaconf_push_str(&cfg->global_lines, &cfg->nglobal, "update_config=1", false);
            return true;
        }
        snprintf(err_out, err_cap, "Gagal membaca %.140s: %s", cp, strerror(errno));
        return false;
    }
    if (st.st_size > 2 * 1024 * 1024) {
        snprintf(err_out, err_cap, "Config terlalu besar: %.160s", cp);
        return false;
    }

    int fd = open(cp, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(err_out, err_cap, "Gagal membaca %.140s: %s", cp, strerror(errno));
        return false;
    }
    size_t sz = (size_t)st.st_size;
    char *text = malloc(sz + 1);
    if (!text) { close(fd); snprintf(err_out, err_cap, "OOM"); return false; }
    size_t got = 0;
    while (got < sz) {
        ssize_t r = read(fd, text + got, sz - got);
        if (r < 0) { if (errno == EINTR) continue; break; }
        if (r == 0) break;
        got += (size_t)r;
    }
    close(fd);
    text[got] = '\0';

    /* Extract network={ ... \n} blocks and collect global lines outside blocks. */
    StrBuf globals;
    sb_init(&globals);
    size_t pos = 0;
    while (pos < got) {
        const char *hit = strstr(text + pos, "network");
        if (!hit) {
            sb_append_n(&globals, text + pos, got - pos);
            break;
        }
        /* Ensure match is at token start (start of file or whitespace) */
        if (hit > text && !isspace((unsigned char)*(hit - 1))) {
            sb_append_n(&globals, text + pos, (size_t)((hit + 7) - (text + pos)));
            pos = (size_t)(hit - text) + 7;
            continue;
        }
        const char *q = hit + 7;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '=') {
            sb_append_n(&globals, text + pos, (size_t)(q - (text + pos)));
            pos = (size_t)(q - text);
            continue;
        }
        q++;
        while (*q == ' ' || *q == '\t') q++;
        if (*q != '{') {
            sb_append_n(&globals, text + pos, (size_t)(q - (text + pos)));
            pos = (size_t)(q - text);
            continue;
        }
        const char *body_start = q + 1;
        const char *end_brace = strstr(body_start, "\n}");
        if (!end_brace) {
            sb_append_n(&globals, text + pos, got - pos);
            break;
        }

        sb_append_n(&globals, text + pos, (size_t)(hit - (text + pos)));

        size_t body_len = (size_t)(end_brace - body_start);
        StrBuf full;
        sb_init(&full);
        sb_append(&full, "network={");
        sb_append_n(&full, body_start, body_len);
        sb_append(&full, "\n}");

        char ssid[256];
        if (extract_quoted_ssid_from_body(body_start, body_len, ssid, sizeof(ssid)))
            (void)wpaconf_set_saved(cfg, ssid, full.data, true);
        else
            (void)wpaconf_push_str(&cfg->opaque, &cfg->nopaque, full.data, false);
        sb_free(&full);
        pos = (size_t)((end_brace + 2) - text);
    }
    free(text);

    if (globals.data) {
        char *p = globals.data;
        while (*p) {
            char *nl = strchr(p, '\n');
            if (nl) *nl = '\0';
            size_t n = strlen(p);
            while (n > 0 && (p[n - 1] == '\r' || p[n - 1] == ' ' || p[n - 1] == '\t')) p[--n] = '\0';
            const char *t = p;
            while (*t == ' ' || *t == '\t') t++;
            if (*t) (void)wpaconf_push_str(&cfg->global_lines, &cfg->nglobal, p, false);
            if (!nl) break;
            p = nl + 1;
        }
    }
    sb_free(&globals);

    if (!wpaconf_has_global_key(cfg, "update_config"))
        (void)wpaconf_push_str(&cfg->global_lines, &cfg->nglobal, "update_config=1", true);
    if (!wpaconf_has_global_key(cfg, "ctrl_interface"))
        (void)wpaconf_push_str(&cfg->global_lines, &cfg->nglobal, "ctrl_interface=/run/wpa_supplicant", true);
    return true;
}

static char *update_block_flags(const char *block, int prio, bool clear_disabled) {
    StrBuf out;
    sb_init(&out);
    char *copy = strdup(block);
    if (!copy) return NULL;

    char *p = copy;
    bool first = true;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        bool skip = (strncmp(s, "priority=", 9) == 0) ||
                    (clear_disabled && strncmp(s, "disabled=", 9) == 0);
        if (!skip) {
            bool is_close = (strcmp(s, "}") == 0 && (!nl || *(nl + 1) == '\0'));
            if (is_close && prio >= 0) {
                if (!first) sb_append(&out, "\n");
                sb_appendf(&out, "\tpriority=%d", prio);
                first = false;
            }
            if (!first) sb_append(&out, "\n");
            sb_append(&out, p);
            first = false;
        }
        if (!nl) break;
        p = nl + 1;
    }
    free(copy);
    return out.data;
}

static void mkdir_parent(const char *path) {
    char copy[PATH_MAX];
    snprintf(copy, sizeof(copy), "%s", path);
    char *sl = strrchr(copy, '/');
    if (!sl || sl == copy) return;
    *sl = '\0';
    for (char *p = copy + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            (void)mkdir(copy, 0755);
            *p = '/';
        }
    }
    (void)mkdir(copy, 0755);
}

static bool atomic_write_file(const char *path, const char *content, size_t len, mode_t mode,
                              char *err_out, size_t err_cap) {
    mkdir_parent(path);
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", path);
    char *sl = strrchr(dir, '/');
    if (sl) *sl = '\0';
    else strcpy(dir, ".");

    static unsigned int seq = 0;
    char tmp[PATH_MAX + 48];
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s/.tmp.wt.%ld.%u", dir, (long)getpid(), ++seq) >= sizeof(tmp)) {
        snprintf(err_out, err_cap, "Path terlalu panjang");
        return false;
    }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) {
        snprintf(err_out, err_cap, "Gagal membuat %.140s: %s", tmp, strerror(errno));
        return false;
    }
    (void)fchmod(fd, mode);
    bool ok = write_all_fd(fd, content, len);
    if (ok && fsync(fd) != 0 && errno != EINVAL) ok = false;
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, path) != 0) {
        snprintf(err_out, err_cap, "Gagal menulis %.140s: %s", path, strerror(errno));
        unlink(tmp);
        return false;
    }
    return true;
}

static bool write_saved_blocks(const WpaConfig *cfg, const char *iface, const char *active_ssid,
                               char *err_out, size_t err_cap) {
    StrBuf content;
    sb_init(&content);
    for (size_t i = 0; i < cfg->nglobal; i++) {
        if (i > 0) sb_append(&content, "\n");
        sb_append(&content, cfg->global_lines[i]);
    }
    sb_append(&content, "\n\n");

    size_t nblk = 0;
    for (size_t i = 0; i < cfg->nsaved; i++) {
        bool is_act = (active_ssid && strcmp(cfg->saved[i].ssid, active_ssid) == 0);
        char *upd = update_block_flags(cfg->saved[i].block, is_act ? 5 : 1, is_act);
        if (!upd) { sb_free(&content); snprintf(err_out, err_cap, "OOM"); return false; }
        if (nblk++ > 0) sb_append(&content, "\n\n");
        sb_append(&content, upd);
        free(upd);
    }
    for (size_t i = 0; i < cfg->nopaque; i++) {
        if (nblk++ > 0) sb_append(&content, "\n\n");
        sb_append(&content, cfg->opaque[i]);
    }
    if (nblk > 0) sb_append(&content, "\n");

    char cp[PATH_MAX], cd[PATH_MAX];
    WP(cp, CONF_PATH);
    WP(cd, CONFD_PATH);
    bool ok = atomic_write_file(cp, content.data ? content.data : "", content.len, 0600, err_out, err_cap);
    sb_free(&content);
    if (!ok) return false;

    char confd[128];
    int n = snprintf(confd, sizeof(confd), "WPA_IFACE=\"%s\"\n", iface);
    if (n <= 0 || (size_t)n >= sizeof(confd)) return false;
    return atomic_write_file(cd, confd, (size_t)n, 0644, err_out, err_cap);
}

static char *make_network_block(const char *ssid, const char *password, bool hidden,
                                char *err_out, size_t err_cap) {
    if (!ssid || !ssid[0]) {
        snprintf(err_out, err_cap, "SSID tidak valid.");
        return NULL;
    }
    for (const char *p = ssid; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7f) {
            snprintf(err_out, err_cap, "SSID tidak valid.");
            return NULL;
        }
    }

    if (!password || !password[0]) {
        StrBuf sb;
        sb_init(&sb);
        sb_append(&sb, "network={\n\tssid=\"");
        for (const char *p = ssid; *p; p++) {
            if (*p == '\\' || *p == '"') sb_append_n(&sb, "\\", 1);
            sb_append_n(&sb, p, 1);
        }
        sb_append(&sb, "\"\n\tkey_mgmt=NONE");
        if (hidden) sb_append(&sb, "\n\tscan_ssid=1");
        sb_append(&sb, "\n}");
        return sb.data;
    }

    char wpp[PATH_MAX];
    bin_path("wpa_passphrase", "/usr/sbin/wpa_passphrase", wpp, sizeof(wpp));
    char pw_in[128];
    snprintf(pw_in, sizeof(pw_in), "%s\n", password);
    char *argv[] = { wpp, (char *)ssid, NULL };
    CmdRes r = run_cmd(argv, pw_in, 10000);
    wipe_mem(pw_in, sizeof(pw_in));
    if (r.rc != 0 || !r.out.data || !r.out.data[0]) {
        snprintf(err_out, err_cap, "%s", (r.err.data && r.err.data[0]) ? r.err.data : "wpa_passphrase gagal");
        char *nl = strpbrk(err_out, "\r\n");
        if (nl) *nl = '\0';
        cmdres_free(&r);
        return NULL;
    }

    StrBuf sb;
    sb_init(&sb);
    char *p = r.out.data;
    bool first = true;
    while (*p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        const char *s = p;
        while (*s == ' ' || *s == '\t') s++;
        if (*s != '#') {
            bool is_close = (strcmp(s, "}") == 0 && (!nl || *(nl + 1) == '\0'));
            if (is_close && hidden) {
                if (!first) sb_append(&sb, "\n");
                sb_append(&sb, "\tscan_ssid=1");
                first = false;
            }
            if (!first) sb_append(&sb, "\n");
            sb_append(&sb, p);
            first = false;
        }
        if (!nl) break;
        p = nl + 1;
    }
    cmdres_free(&r);
    return sb.data;
}

/* ---- Scanning ---- */

typedef struct {
    char   ssid[256];
    double signal;
    char   sec[16];
} WifiNet;

typedef struct {
    WifiNet *items;
    size_t   len;
    size_t   cap;
} NetList;

static void netlist_free(NetList *nl) {
    free(nl->items);
    nl->items = NULL;
    nl->len = 0;
    nl->cap = 0;
}

static void netlist_upsert(NetList *nl, const char *ssid, double signal, const char *sec) {
    if (!ssid || !ssid[0]) return;
    for (size_t i = 0; i < nl->len; i++) {
        if (strcmp(nl->items[i].ssid, ssid) == 0) {
            if (signal > nl->items[i].signal) {
                nl->items[i].signal = signal;
                snprintf(nl->items[i].sec, sizeof(nl->items[i].sec), "%s", sec);
            }
            return;
        }
    }
    if (nl->len == nl->cap) {
        size_t ncap = nl->cap ? nl->cap * 2 : 32;
        WifiNet *ni = realloc(nl->items, ncap * sizeof(*ni));
        if (!ni) return;
        nl->items = ni;
        nl->cap = ncap;
    }
    WifiNet *it = &nl->items[nl->len++];
    snprintf(it->ssid, sizeof(it->ssid), "%s", ssid);
    it->signal = signal;
    snprintf(it->sec, sizeof(it->sec), "%s", sec);
}

static int net_cmp_desc(const void *a, const void *b) {
    const WifiNet *na = (const WifiNet *)a;
    const WifiNet *nb = (const WifiNet *)b;
    if (nb->signal > na->signal) return 1;
    if (nb->signal < na->signal) return -1;
    return strcmp(na->ssid, nb->ssid);
}

static void parse_wpa_scan_results(const char *text, NetList *out) {
    const char *p = strchr(text, '\n'); /* skip header */
    if (!p) return;
    p++;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t llen = nl ? (size_t)(nl - p) : strlen(p);
        char line[1024];
        if (llen >= sizeof(line)) llen = sizeof(line) - 1;
        memcpy(line, p, llen);
        line[llen] = '\0';
        if (llen > 0 && line[llen - 1] == '\r') line[--llen] = '\0';

        char *cols[5] = {0};
        int nc = 0;
        char *c = line;
        while (nc < 5) {
            cols[nc++] = c;
            if (nc == 5) break;
            char *tab = strchr(c, '\t');
            if (!tab) break;
            *tab = '\0';
            c = tab + 1;
        }
        if (nc == 5 && cols[4][0] && strstr(cols[4], "\\x00") == NULL) {
            char ssid[256];
            unescape_wpa_ssid(cols[4], ssid, sizeof(ssid));
            char *s = ssid;
            while (*s == ' ' || *s == '\t') s++;
            if (s != ssid) memmove(ssid, s, strlen(s) + 1);
            size_t sl = strlen(ssid);
            while (sl > 0 && (ssid[sl - 1] == ' ' || ssid[sl - 1] == '\t')) ssid[--sl] = '\0';
            if (sl > 0) {
                char *ep = NULL;
                double sig = strtod(cols[2], &ep);
                if (ep == cols[2]) sig = -100.0;
                const char *fl = cols[3];
                const char *sec = "Open";
                if (strstr(fl, "EAP")) sec = "802.1X";
                else if (strstr(fl, "SAE") && strstr(fl, "PSK")) sec = "WPA2/3";
                else if (strstr(fl, "SAE")) sec = "WPA3";
                else if (strstr(fl, "PSK")) sec = "WPA2";
                else if (strstr(fl, "OWE")) sec = "OWE";
                netlist_upsert(out, ssid, sig, sec);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (out->len > 1) qsort(out->items, out->len, sizeof(WifiNet), net_cmp_desc);
}

static bool scan_networks(const char *iface, NetList *out, char *err_out, size_t err_cap) {
    memset(out, 0, sizeof(*out));
    err_out[0] = '\0';
    if (!ensure_radio_up(iface, err_out, err_cap))
        return false;

    char iw[PATH_MAX];
    bin_path("iw", "/usr/sbin/iw", iw, sizeof(iw));
    char *argv[] = { iw, "dev", (char *)iface, "scan", NULL };
    CmdRes r = run_cmd(argv, NULL, 18000);
    if (r.rc != 0) {
        cmdres_free(&r);
        sleep_ms(800);
        r = run_cmd(argv, NULL, 18000);
    }

    if (r.rc != 0) {
        if (wpa_ctrl_available(iface)) {
            CmdRes sc = wpa_cli_1(iface, "scan", 4000);
            cmdres_free(&sc);
            sleep_ms(1000);
            CmdRes sr = wpa_cli_1(iface, "scan_results", 5000);
            if (sr.rc == 0 && sr.out.data && sr.out.data[0]) {
                parse_wpa_scan_results(sr.out.data, out);
                cmdres_free(&sr);
                cmdres_free(&r);
                return true;
            }
            cmdres_free(&sr);
        }
        const char *em = (r.err.data && r.err.data[0]) ? r.err.data : "Scan Wi-Fi gagal.";
        snprintf(err_out, err_cap, "%s", em);
        char *nl = strpbrk(err_out, "\r\n");
        if (nl) *nl = '\0';
        cmdres_free(&r);
        return false;
    }

    bool have_cur = false;
    WifiNet cur;
    memset(&cur, 0, sizeof(cur));

    char *p = r.out.data;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        if (strncmp(p, "BSS ", 4) == 0) {
            if (have_cur && cur.ssid[0])
                netlist_upsert(out, cur.ssid, cur.signal, cur.sec);
            have_cur = true;
            memset(&cur, 0, sizeof(cur));
            cur.signal = -100.0;
            strcpy(cur.sec, "Open");
        } else if (have_cur) {
            char *s = p;
            while (*s == ' ' || *s == '\t') s++;
            if (strncmp(s, "signal:", 7) == 0) {
                char *v = s + 7;
                while (*v == ' ' || *v == '\t') v++;
                char *ep = NULL;
                double sig = strtod(v, &ep);
                if (ep != v) cur.signal = sig;
            } else if (strncmp(s, "SSID:", 5) == 0) {
                char *v = s + 5;
                while (*v == ' ' || *v == '\t') v++;
                size_t n = strlen(v);
                while (n > 0 && (v[n - 1] == '\r' || v[n - 1] == ' ' || v[n - 1] == '\t')) v[--n] = '\0';
                if (n > 0 && strstr(v, "\\x00") == NULL)
                    unescape_wpa_ssid(v, cur.ssid, sizeof(cur.ssid));
            } else if (strncmp(s, "RSN:", 4) == 0) {
                strcpy(cur.sec, "WPA2/3");
            } else if (strncmp(s, "WPA:", 4) == 0 && strcmp(cur.sec, "Open") == 0) {
                strcpy(cur.sec, "WPA");
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    if (have_cur && cur.ssid[0])
        netlist_upsert(out, cur.ssid, cur.signal, cur.sec);
    cmdres_free(&r);
    if (out->len > 1) qsort(out->items, out->len, sizeof(WifiNet), net_cmp_desc);
    return true;
}

/* ---- Connection apply flow ---- */

static bool wpa_find_network_id(const char *iface, const char *target_ssid,
                                char *target_id, size_t tid_cap,
                                char all_ids[][16], size_t max_ids, size_t *nid_count) {
    target_id[0] = '\0';
    *nid_count = 0;
    CmdRes r = wpa_cli_1(iface, "list_networks", 5000);
    if (r.rc != 0 || !r.out.data) { cmdres_free(&r); return false; }

    char *p = strchr(r.out.data, '\n');
    if (p) p++;
    while (p && *p) {
        char *nl = strchr(p, '\n');
        if (nl) *nl = '\0';
        char *t1 = strchr(p, '\t');
        if (t1) {
            *t1 = '\0';
            char *t2 = strchr(t1 + 1, '\t');
            if (t2) *t2 = '\0';
            bool all_dig = (p[0] != '\0');
            for (const char *d = p; *d; d++) if (!isdigit((unsigned char)*d)) all_dig = false;
            if (all_dig) {
                if (*nid_count < max_ids)
                    snprintf(all_ids[(*nid_count)++], 16, "%s", p);
                char dec[256];
                unescape_wpa_ssid(t1 + 1, dec, sizeof(dec));
                if (strcmp(dec, target_ssid) == 0)
                    snprintf(target_id, tid_cap, "%s", p);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }
    cmdres_free(&r);
    return target_id[0] != '\0';
}

static bool restart_wifi_fallback(const char *iface, char *err_out, size_t err_cap) {
    char rcu[PATH_MAX], rcs[PATH_MAX], dhcp[PATH_MAX];
    bin_path("rc-update", "/sbin/rc-update", rcu, sizeof(rcu));
    bin_path("rc-service", "/sbin/rc-service", rcs, sizeof(rcs));
    bin_path("dhcpcd", "/usr/sbin/dhcpcd", dhcp, sizeof(dhcp));

    char *a1[] = { rcu, "add", "wpa_supplicant", "default", NULL };
    CmdRes r1 = run_cmd(a1, NULL, 8000);
    cmdres_free(&r1);

    char *a2[] = { rcs, "wpa_supplicant", "restart", NULL };
    CmdRes r2 = run_cmd(a2, NULL, 20000);
    if (r2.rc != 0) {
        const char *em = (r2.err.data && r2.err.data[0]) ? r2.err.data
                       : (r2.out.data && r2.out.data[0]) ? r2.out.data : "gagal";
        snprintf(err_out, err_cap, "wpa_supplicant gagal restart: %s", em);
        char *nl = strpbrk(err_out, "\r\n");
        if (nl) *nl = '\0';
        cmdres_free(&r2);
        return false;
    }
    cmdres_free(&r2);

    char *a3[] = { rcs, "dhcpcd", "status", NULL };
    CmdRes r3 = run_cmd(a3, NULL, 5000);
    if (r3.rc == 0) {
        char *a4[] = { dhcp, "-n", (char *)iface, NULL };
        CmdRes r4 = run_cmd(a4, NULL, 6000);
        cmdres_free(&r4);
    } else {
        char *a4[] = { rcs, "dhcpcd", "start", NULL };
        CmdRes r4 = run_cmd(a4, NULL, 15000);
        cmdres_free(&r4);
    }
    cmdres_free(&r3);
    return true;
}

static bool status_has_line(const char *txt, const char *exact) {
    if (!txt) return false;
    size_t elen = strlen(exact);
    const char *p = txt;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len > 0 && p[len - 1] == '\r') len--;
        if (len == elen && memcmp(p, exact, elen) == 0) return true;
        if (!nl) break;
        p = nl + 1;
    }
    return false;
}

static void apply_wifi_connect(const char *iface, const char *ssid, char *status_out, size_t cap) {
    char old_ip[64] = "";
    (void)current_ip(iface, old_ip, sizeof(old_ip));
    bool used_live = false;

    if (wpa_ctrl_available(iface)) {
        CmdRes rec = wpa_cli_1(iface, "reconfigure", 6000);
        bool rec_ok = (rec.rc == 0 && rec.out.data && strstr(rec.out.data, "OK") != NULL);
        cmdres_free(&rec);
        if (rec_ok) {
            char nid[16], all_ids[128][16];
            size_t nid_cnt = 0;
            if (wpa_find_network_id(iface, ssid, nid, sizeof(nid), all_ids, 128, &nid_cnt)) {
                CmdRes en = wpa_cli_2(iface, "enable_network", nid, 4000);
                cmdres_free(&en);
                CmdRes sel = wpa_cli_2(iface, "select_network", nid, 4000);
                bool sel_ok = (sel.rc == 0 && sel.out.data && strstr(sel.out.data, "OK") != NULL);
                cmdres_free(&sel);
                if (sel_ok) {
                    used_live = true;
                    bool associated = false;
                    char want_ssid[300];
                    snprintf(want_ssid, sizeof(want_ssid), "ssid=%s", ssid);
                    for (int i = 0; i < 12; i++) {
                        sleep_ms(800);
                        CmdRes st = wpa_cli_1(iface, "status", 4000);
                        if (st.out.data &&
                            status_has_line(st.out.data, "wpa_state=COMPLETED") &&
                            status_has_line(st.out.data, want_ssid)) {
                            associated = true;
                            cmdres_free(&st);
                            break;
                        }
                        cmdres_free(&st);
                        char cs[256];
                        if (current_ssid(iface, cs, sizeof(cs)) && strcmp(cs, ssid) == 0) {
                            associated = true;
                            break;
                        }
                    }
                    /* Always re-enable backup saved networks so auto-reconnect survives roam/suspend. */
                    for (size_t k = 0; k < nid_cnt; k++) {
                        if (strcmp(all_ids[k], nid) != 0) {
                            CmdRes e2 = wpa_cli_2(iface, "enable_network", all_ids[k], 3000);
                            cmdres_free(&e2);
                        }
                    }
                    if (associated) {
                        CmdRes sv = wpa_cli_1(iface, "save_config", 4000);
                        cmdres_free(&sv);
                    }
                }
            }
        }
    }

    if (!used_live) {
        char err[256];
        if (!restart_wifi_fallback(iface, err, sizeof(err))) {
            snprintf(status_out, cap, "Error: %s", err);
            return;
        }
    }

    char dhcp[PATH_MAX];
    bin_path("dhcpcd", "/usr/sbin/dhcpcd", dhcp, sizeof(dhcp));
    bool nudged = false;
    for (int step = 0; step < 16; step++) {
        char cs[256] = "", ip[64] = "";
        bool have_cs = current_ssid(iface, cs, sizeof(cs)) && strcmp(cs, ssid) == 0;
        bool have_ip = current_ip(iface, ip, sizeof(ip));
        if (have_cs && have_ip && (strcmp(ip, old_ip) != 0 || step >= 5)) {
            snprintf(status_out, cap, "Terhubung ke %s (%s)", ssid, ip);
            return;
        }
        if (have_cs && !nudged && step == 5) {
            nudged = true;
            char *da[] = { dhcp, "-n", (char *)iface, NULL };
            CmdRes dr = run_cmd(da, NULL, 5000);
            cmdres_free(&dr);
        }
        sleep_ms(500);
    }

    char cs[256] = "", ip[64] = "";
    bool have_cs = current_ssid(iface, cs, sizeof(cs)) && strcmp(cs, ssid) == 0;
    bool have_ip = current_ip(iface, ip, sizeof(ip));
    if (have_cs && have_ip)
        snprintf(status_out, cap, "Terhubung ke %s (%s)", ssid, ip);
    else if (have_cs)
        snprintf(status_out, cap, "Tersambung ke %s, menunggu IP DHCP...", ssid);
    else
        snprintf(status_out, cap, "Gagal konek ke %s (coba tekan 'p' untuk ganti password).", ssid);
}

/* ---- Pure-C11 ANSI/termios TUI ---- */

static struct termios g_orig_term;
static bool g_term_raw = false;
static volatile sig_atomic_t g_resized = 0;
static volatile sig_atomic_t g_quit_sig = 0;

static void on_winch(int s) { (void)s; g_resized = 1; }
static void on_quit_sig(int s) { (void)s; g_quit_sig = 1; }

static void term_restore(void) {
    if (!g_term_raw) return;
    const char *seq = "\033[0m\033[?25h\033[?1049l";
    (void)write_all_fd(STDOUT_FILENO, seq, strlen(seq));
    tcsetattr(STDIN_FILENO, TCSANOW, &g_orig_term);
    g_term_raw = false;
}

static bool term_enter_raw(void) {
    if (tcgetattr(STDIN_FILENO, &g_orig_term) != 0) return false;
    struct termios raw = g_orig_term;
    raw.c_iflag &= ~(unsigned int)(ICRNL | IXON | BRKINT | INPCK | ISTRIP);
    raw.c_oflag |= OPOST;
    raw.c_lflag &= ~(unsigned int)(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0) return false;
    g_term_raw = true;
    atexit(term_restore);
    const char *seq = "\033[?1049h\033[?25l\033[2J\033[H";
    (void)write_all_fd(STDOUT_FILENO, seq, strlen(seq));
    return true;
}

static void term_size(int *rows, int *cols) {
    struct winsize ws;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 0 && ws.ws_col > 0) {
        *rows = ws.ws_row;
        *cols = ws.ws_col;
    } else {
        *rows = 24;
        *cols = 80;
    }
}

enum {
    KEY_NONE = 0,
    KEY_TIMEOUT = -1,
    KEY_RESIZE_EV = -2,
    KEY_UP = 1001,
    KEY_DOWN = 1002,
    KEY_ENTER = 1003,
    KEY_ESC = 1004,
    KEY_BACKSPACE = 1005,
    KEY_CTRL_C = 1006,
};

static int read_key_timeout(int timeout_ms, char *utf8_out, size_t utf8_cap) {
    if (utf8_out && utf8_cap > 0) utf8_out[0] = '\0';
    if (g_quit_sig) return KEY_CTRL_C;
    if (g_resized) { g_resized = 0; return KEY_RESIZE_EV; }

    struct pollfd p = { .fd = STDIN_FILENO, .events = POLLIN };
    int pr = poll(&p, 1, timeout_ms);
    if (g_quit_sig) return KEY_CTRL_C;
    if (g_resized) { g_resized = 0; return KEY_RESIZE_EV; }
    if (pr <= 0) return KEY_TIMEOUT;

    unsigned char c = 0;
    ssize_t r = read(STDIN_FILENO, &c, 1);
    if (r <= 0) return KEY_TIMEOUT;

    if (c == 3) return KEY_CTRL_C;
    if (c == '\r' || c == '\n') return KEY_ENTER;
    if (c == 0x7f || c == 0x08) return KEY_BACKSPACE;
    if (c == 0x1b) {
        struct pollfd pe = { .fd = STDIN_FILENO, .events = POLLIN };
        if (poll(&pe, 1, 40) > 0) {
            unsigned char s1 = 0, s2 = 0;
            if (read(STDIN_FILENO, &s1, 1) == 1 && (s1 == '[' || s1 == 'O')) {
                if (poll(&pe, 1, 20) > 0 && read(STDIN_FILENO, &s2, 1) == 1) {
                    if (s2 == 'A') return KEY_UP;
                    if (s2 == 'B') return KEY_DOWN;
                    /* Drain remaining CSI sequence bytes (e.g. ~, ;, digits) */
                    while (s2 < '@' || s2 > '~') {
                        if (poll(&pe, 1, 10) <= 0 || read(STDIN_FILENO, &s2, 1) != 1) break;
                    }
                }
            }
            return KEY_NONE;
        }
        return KEY_ESC;
    }

    if (utf8_out && utf8_cap >= 5) {
        size_t need = 1;
        if ((c & 0xE0) == 0xC0) need = 2;
        else if ((c & 0xF0) == 0xE0) need = 3;
        else if ((c & 0xF8) == 0xF0) need = 4;
        utf8_out[0] = (char)c;
        size_t got = 1;
        while (got < need) {
            struct pollfd pu = { .fd = STDIN_FILENO, .events = POLLIN };
            if (poll(&pu, 1, 15) <= 0) break;
            ssize_t rr = read(STDIN_FILENO, &utf8_out[got], 1);
            if (rr != 1) break;
            got++;
        }
        utf8_out[got] = '\0';
    }
    return (int)c;
}

static void sb_append_clipped(StrBuf *sb, const char *text, int max_cols) {
    if (max_cols <= 0 || !text) return;
    int cols = 0;
    const unsigned char *p = (const unsigned char *)text;
    while (*p && cols < max_cols) {
        size_t clen = 1;
        if ((*p & 0xE0) == 0xC0) clen = 2;
        else if ((*p & 0xF0) == 0xE0) clen = 3;
        else if ((*p & 0xF8) == 0xF0) clen = 4;
        for (size_t i = 1; i < clen; i++) {
            if (!p[i]) { clen = i; break; }
        }
        if (*p < 0x20 || *p == 0x7f) sb_append_n(sb, " ", 1);
        else sb_append_n(sb, (const char *)p, clen);
        p += clen;
        cols++;
    }
}

static void draw_status_bar_now(int rows, int cols, const char *msg) {
    StrBuf sb;
    sb_init(&sb);
    sb_appendf(&sb, "\033[%d;1H\033[0m\033[K", rows > 0 ? rows : 1);
    sb_append_clipped(&sb, msg, cols > 1 ? cols - 1 : 0);
    if (sb.data) (void)write_all_fd(STDOUT_FILENO, sb.data, sb.len);
    sb_free(&sb);
}

static bool prompt_line(const char *prompt, bool masked, char *out, size_t cap) {
    out[0] = '\0';
    size_t len = 0;
    const char *show_cur = "\033[?25h";
    (void)write_all_fd(STDOUT_FILENO, show_cur, strlen(show_cur));

    bool accepted = false;
    for (;;) {
        int rows = 24, cols = 80;
        term_size(&rows, &cols);
        int row = rows >= 2 ? rows - 1 : 1;

        StrBuf sb;
        sb_init(&sb);
        sb_appendf(&sb, "\033[%d;1H\033[0m\033[K", row);
        StrBuf line;
        sb_init(&line);
        sb_append(&line, prompt);
        if (masked) {
            /* Count UTF-8 codepoints for accurate star count */
            for (size_t i = 0; i < len; i++) {
                if (((unsigned char)out[i] & 0xC0) != 0x80)
                    sb_append_n(&line, "*", 1);
            }
        } else {
            sb_append_n(&line, out, len);
        }
        sb_append_clipped(&sb, line.data ? line.data : "", cols > 1 ? cols - 1 : 0);
        if (sb.data) (void)write_all_fd(STDOUT_FILENO, sb.data, sb.len);
        sb_free(&line);
        sb_free(&sb);

        char u8[8];
        int k = read_key_timeout(200, u8, sizeof(u8));
        if (k == KEY_TIMEOUT || k == KEY_RESIZE_EV || k == KEY_NONE) continue;
        if (k == KEY_CTRL_C || k == KEY_ESC) {
            wipe_mem(out, cap);
            accepted = false;
            break;
        }
        if (k == KEY_ENTER) {
            accepted = true;
            break;
        }
        if (k == KEY_BACKSPACE) {
            while (len > 0) {
                unsigned char prev = (unsigned char)out[--len];
                out[len] = '\0';
                if ((prev & 0xC0) != 0x80) break;
            }
            continue;
        }
        if (k >= 0x20 && k < 1000 && u8[0]) {
            size_t ulen = strlen(u8);
            if (len + ulen < cap) {
                memcpy(out + len, u8, ulen);
                len += ulen;
                out[len] = '\0';
            }
        }
    }

    const char *hide_cur = "\033[?25l";
    (void)write_all_fd(STDOUT_FILENO, hide_cur, strlen(hide_cur));
    return accepted;
}

static void connect_flow(const char *iface, const char *ssid, const char *sec,
                         const WpaConfig *saved_view, bool force_ask, bool hidden,
                         char *status_out, size_t status_cap) {
    char password[128] = "";
    bool have_pw = false;
    bool is_saved = (wpaconf_find_saved(saved_view, ssid) >= 0);

    if (!is_saved || force_ask) {
        if (strcmp(sec, "Open") != 0) {
            char pr[320];
            snprintf(pr, sizeof(pr), "Password '%s' (ESC batal): ", ssid);
            if (!prompt_line(pr, true, password, sizeof(password))) {
                snprintf(status_out, status_cap, "Batal.");
                wipe_mem(password, sizeof(password));
                return;
            }
            size_t plen = strlen(password);
            if (plen < 8 || plen > 63) {
                snprintf(status_out, status_cap, "Password WPA harus 8..63 karakter.");
                wipe_mem(password, sizeof(password));
                return;
            }
            have_pw = true;
        }
    }

    int rows = 24, cols = 80;
    term_size(&rows, &cols);
    char msg[320];
    snprintf(msg, sizeof(msg), "Menghubungkan ke %s...", ssid);
    draw_status_bar_now(rows, cols, msg);

    char err[256] = "";
    if (!ensure_radio_up(iface, err, sizeof(err))) {
        snprintf(status_out, status_cap, "Error: %s", err);
        wipe_mem(password, sizeof(password));
        return;
    }

    int lfd = acquire_op_lock(5000, err, sizeof(err));
    if (lfd < 0) {
        snprintf(status_out, status_cap, "Error: %s", err);
        wipe_mem(password, sizeof(password));
        return;
    }

    WpaConfig cur_cfg;
    if (!read_wpa_config(&cur_cfg, err, sizeof(err))) {
        release_op_lock(lfd);
        snprintf(status_out, status_cap, "Error: %s", err);
        wipe_mem(password, sizeof(password));
        return;
    }

    bool ok = true;
    if (wpaconf_find_saved(&cur_cfg, ssid) >= 0 && !force_ask) {
        ok = write_saved_blocks(&cur_cfg, iface, ssid, err, sizeof(err));
    } else {
        char *blk = make_network_block(ssid, have_pw ? password : "", hidden, err, sizeof(err));
        if (!blk) {
            ok = false;
        } else {
            ok = wpaconf_set_saved(&cur_cfg, ssid, blk, false) &&
                 write_saved_blocks(&cur_cfg, iface, ssid, err, sizeof(err));
            free(blk);
        }
    }
    wipe_mem(password, sizeof(password));
    wpaconf_free(&cur_cfg);

    if (!ok) {
        release_op_lock(lfd);
        snprintf(status_out, status_cap, "Error: %s", err);
        return;
    }

    apply_wifi_connect(iface, ssid, status_out, status_cap);
    release_op_lock(lfd);
}

static void render_ui(const char *iface, const char *cur_ssid, const char *ip,
                      const NetList *nets, const WpaConfig *cfg,
                      int idx, int *scroll, const char *status) {
    int rows = 24, cols = 80;
    term_size(&rows, &cols);
    int w = cols > 1 ? cols - 1 : 0;

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, "\033[H\033[0m");

    /* Row 1: bold header */
    char hdr[512];
    snprintf(hdr, sizeof(hdr), "wifi-tui  iface=%s  aktif=%s  ip=%s",
             iface, (cur_ssid && cur_ssid[0]) ? cur_ssid : "-", (ip && ip[0]) ? ip : "-");
    sb_append(&sb, "\033[1m");
    sb_append_clipped(&sb, hdr, w);
    sb_append(&sb, "\033[0m\033[K\n");

    /* Row 2: rule */
    if (rows > 1) {
        for (int i = 0; i < w; i++) sb_append_n(&sb, "-", 1);
        sb_append(&sb, "\033[K\n");
    }

    /* Rows 3..rows-2: network list */
    int list_h = rows > 4 ? rows - 4 : 1;
    if (nets->len > 0) {
        if (idx < 0) idx = 0;
        if (idx >= (int)nets->len) idx = (int)nets->len - 1;
        if (idx < *scroll) *scroll = idx;
        if (idx >= *scroll + list_h) *scroll = idx - list_h + 1;
        for (int r = 0; r < list_h; r++) {
            int i = *scroll + r;
            if (i < (int)nets->len) {
                const WifiNet *n = &nets->items[i];
                bool is_cur = (cur_ssid && cur_ssid[0] && strcmp(n->ssid, cur_ssid) == 0);
                bool is_sav = (wpaconf_find_saved(cfg, n->ssid) >= 0);
                char mark = is_cur ? '*' : (is_sav ? 'S' : ' ');
                char line[512];
                snprintf(line, sizeof(line), "[%c] %4d dBm  %-6s  %s",
                         mark, (int)n->signal, n->sec, n->ssid);
                if (i == idx) sb_append(&sb, "\033[7m");
                else if (is_cur) sb_append(&sb, "\033[32m");
                sb_append_clipped(&sb, line, w);
                if (i == idx) {
                    int printed = (int)strlen(line);
                    for (int p = printed; p < w; p++) sb_append_n(&sb, " ", 1);
                }
                sb_append(&sb, "\033[0m\033[K\n");
            } else {
                sb_append(&sb, "\033[K\n");
            }
        }
    } else {
        sb_append_clipped(&sb, "(Tidak ada jaringan — tekan 'r' untuk scan ulang atau 'h' untuk hidden SSID)", w);
        sb_append(&sb, "\033[K\n");
        for (int r = 1; r < list_h; r++) sb_append(&sb, "\033[K\n");
    }

    /* Bottom rule + status */
    if (rows >= 2) {
        sb_appendf(&sb, "\033[%d;1H", rows - 1);
        for (int i = 0; i < w; i++) sb_append_n(&sb, "-", 1);
        sb_append(&sb, "\033[K");
        sb_appendf(&sb, "\033[%d;1H", rows);
        sb_append_clipped(&sb, status, w);
        sb_append(&sb, "\033[K");
    }

    if (sb.data) (void)write_all_fd(STDOUT_FILENO, sb.data, sb.len);
    sb_free(&sb);
}

static int run_status_cli(void) {
    char iface[64] = "", ssid[256] = "", ip[64] = "";
    bool has_if = find_iface(iface, sizeof(iface));
    const char *rf = detect_rfkill_state();
    if (has_if) {
        (void)current_ssid(iface, ssid, sizeof(ssid));
        (void)current_ip(iface, ip, sizeof(ip));
    }
    printf("wifi-tui (pure-C11) status:\n");
    printf("  iface    : %s\n", has_if ? iface : "(none)");
    printf("  rfkill   : %s\n", rf);
    printf("  ssid     : %s\n", ssid[0] ? ssid : "-");
    printf("  ip       : %s\n", ip[0] ? ip : "-");
    printf("  wpa_ctrl : %s\n", (has_if && wpa_ctrl_available(iface)) ? "available" : "unavailable");
    return has_if ? 0 : 1;
}

#ifdef WIFI_TUI_TEST_MODE
static int run_self_tests(void) {
    int fails = 0;
    /* 1. unescape_wpa_ssid UTF-8 + escapes + control char sanitize */
    char dec[128];
    unescape_wpa_ssid("Caf\\xc3\\xa9 \\\"Net\\\" \\x01OK\\\\1", dec, sizeof(dec));
    if (strcmp(dec, "Caf\xc3\xa9 \"Net\"  OK\\1") != 0) {
        fprintf(stderr, "FAIL unescape_wpa_ssid: got '%s'\n", dec);
        fails++;
    }
    /* 2. wpa_supplicant.conf parse + preserve global + opaque + active priority + clear disabled */
    char err[256];
    WpaConfig cfg;
    if (!read_wpa_config(&cfg, err, sizeof(err))) {
        fprintf(stderr, "FAIL read_wpa_config: %s\n", err);
        fails++;
    } else {
        if (cfg.nsaved != 2 || cfg.nopaque != 1) {
            fprintf(stderr, "FAIL counts: saved=%zu opaque=%zu\n", cfg.nsaved, cfg.nopaque);
            fails++;
        }
        if (!write_saved_blocks(&cfg, "wlp1s0", "HomeWiFi", err, sizeof(err))) {
            fprintf(stderr, "FAIL write_saved_blocks: %s\n", err);
            fails++;
        }
        wpaconf_free(&cfg);
    }
    /* 3. Re-read and verify HomeWiFi has priority=5, no disabled=1, Guest has priority=1, opaque kept */
    if (!read_wpa_config(&cfg, err, sizeof(err))) {
        fprintf(stderr, "FAIL re-read: %s\n", err);
        fails++;
    } else {
        int hi = wpaconf_find_saved(&cfg, "HomeWiFi");
        int gi = wpaconf_find_saved(&cfg, "Guest");
        if (hi < 0 || strstr(cfg.saved[hi].block, "priority=5") == NULL ||
            strstr(cfg.saved[hi].block, "disabled=") != NULL) {
            fprintf(stderr, "FAIL HomeWiFi flags: %s\n", hi >= 0 ? cfg.saved[hi].block : "(missing)");
            fails++;
        }
        if (gi < 0 || strstr(cfg.saved[gi].block, "priority=1") == NULL) {
            fprintf(stderr, "FAIL Guest flags: %s\n", gi >= 0 ? cfg.saved[gi].block : "(missing)");
            fails++;
        }
        if (cfg.nopaque != 1 || !wpaconf_has_global_key(&cfg, "country")) {
            fprintf(stderr, "FAIL preserve opaque/country\n");
            fails++;
        }
        wpaconf_free(&cfg);
    }
    /* 4. parse_wpa_scan_results dedup & descending sort */
    NetList nl;
    memset(&nl, 0, sizeof(nl));
    const char *sample_sr =
        "bssid / frequency / signal level / flags / ssid\n"
        "aa:bb:cc:dd:ee:01\t2412\t-70\t[WPA2-PSK-CCMP][ESS]\tWeakNet\n"
        "aa:bb:cc:dd:ee:02\t5180\t-42\t[WPA2-PSK+SAE-CCMP][ESS]\tStrongNet\n"
        "aa:bb:cc:dd:ee:03\t2437\t-60\t[WPA2-PSK-CCMP][ESS]\tWeakNet\n"
        "aa:bb:cc:dd:ee:04\t2462\t-50\t[ESS]\t\\x00\\x00\n";
    parse_wpa_scan_results(sample_sr, &nl);
    if (nl.len != 2 || strcmp(nl.items[0].ssid, "StrongNet") != 0 ||
        strcmp(nl.items[0].sec, "WPA2/3") != 0 || (int)nl.items[1].signal != -60) {
        fprintf(stderr, "FAIL scan_results: len=%zu\n", nl.len);
        fails++;
    }
    netlist_free(&nl);
    /* 5. open & WPA make_network_block (invoking real wpa_passphrase) */
    char *ob = make_network_block("Cafe \"Free\"", "", true, err, sizeof(err));
    if (!ob || strstr(ob, "ssid=\"Cafe \\\"Free\\\"\"") == NULL || strstr(ob, "scan_ssid=1") == NULL) {
        fprintf(stderr, "FAIL open block: %s\n", ob ? ob : err);
        fails++;
    }
    free(ob);
    char *wb = make_network_block("TestNet", "secret1234", true, err, sizeof(err));
    if (!wb || strstr(wb, "psk=") == NULL || strstr(wb, "#psk=") != NULL || strstr(wb, "scan_ssid=1") == NULL) {
        fprintf(stderr, "FAIL wpa block: %s\n", wb ? wb : err);
        fails++;
    }
    free(wb);
    printf("wifi-tui self-tests: %s (fails=%d)\n", fails == 0 ? "PASS" : "FAIL", fails);
    return fails == 0 ? 0 : 1;
}
#endif

int main(int argc, char **argv) {
#ifdef WIFI_TUI_TEST_MODE
    const char *tr = getenv("WIFI_TUI_TEST_ROOT");
    if (tr && tr[0]) g_test_root = tr;
    if (argc == 2 && strcmp(argv[1], "--self-test") == 0)
        return run_self_tests();
#endif
    if (argc == 2 && (strcmp(argv[1], "--status") == 0 || strcmp(argv[1], "-s") == 0))
        return run_status_cli();
    if (argc == 2 && (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        fprintf(stderr, "usage: doas wifi-tui [--status]\n");
        return 0;
    }

    if (geteuid() != 0) {
        fprintf(stderr, "Jalankan dengan root: doas wifi-tui\n");
        return 1;
    }
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fprintf(stderr, "wifi-tui: memerlukan terminal interaktif (TTY)\n");
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);
    {
        struct sigaction sa;
        memset(&sa, 0, sizeof(sa));
        sa.sa_handler = on_winch;
        sigaction(SIGWINCH, &sa, NULL);
        sa.sa_handler = on_quit_sig;
        sigaction(SIGINT, &sa, NULL);
        sigaction(SIGTERM, &sa, NULL);
    }

    if (!term_enter_raw()) {
        fprintf(stderr, "wifi-tui: gagal inisialisasi terminal raw mode\n");
        return 1;
    }

    char iface[64] = "";
    if (!find_iface(iface, sizeof(iface))) {
        const char *m = "Tidak ada interface WiFi ditemukan. Tekan tombol apa saja untuk keluar.";
        (void)write_all_fd(STDOUT_FILENO, m, strlen(m));
        (void)read_key_timeout(60000, NULL, 0);
        term_restore();
        return 0;
    }

    {
        char sm[128];
        snprintf(sm, sizeof(sm), "Scanning %s...", iface);
        (void)write_all_fd(STDOUT_FILENO, sm, strlen(sm));
    }

    NetList nets;
    char scan_err[256] = "";
    bool scan_ok = scan_networks(iface, &nets, scan_err, sizeof(scan_err));

    WpaConfig cfg;
    char cfg_err[256] = "";
    bool cfg_ok = read_wpa_config(&cfg, cfg_err, sizeof(cfg_err));
    if (!cfg_ok) {
        memset(&cfg, 0, sizeof(cfg));
        (void)wpaconf_push_str(&cfg.global_lines, &cfg.nglobal, "ctrl_interface=/run/wpa_supplicant", false);
        (void)wpaconf_push_str(&cfg.global_lines, &cfg.nglobal, "update_config=1", false);
    }

    char status[600] = "";
    if (!scan_ok && scan_err[0])
        snprintf(status, sizeof(status), "Scan error: %s (tekan 'r' untuk ulang)", scan_err);
    else if (!cfg_ok && cfg_err[0])
        snprintf(status, sizeof(status), "Peringatan config: %s", cfg_err);
    else
        snprintf(status, sizeof(status),
                 "%zu jaringan ditemukan. (Enter=konek, p=ganti pass, h=hidden, r=scan, x=lupa, d=stop, q=keluar)",
                 nets.len);

    char cur_ssid[256] = "", ip[64] = "";
    (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
    (void)current_ip(iface, ip, sizeof(ip));
    int64_t last_status_ms = mono_ms();
    int idx = 0, scroll = 0;

    for (;;) {
        int64_t now = mono_ms();
        if (now - last_status_ms >= STATUS_REFRESH_MS) {
            (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
            (void)current_ip(iface, ip, sizeof(ip));
            last_status_ms = now;
        }

        render_ui(iface, cur_ssid, ip, &nets, &cfg, idx, &scroll, status);

        int64_t rem = STATUS_REFRESH_MS - (mono_ms() - last_status_ms);
        if (rem < 50) rem = 50;
        if (rem > 1000) rem = 1000;
        int k = read_key_timeout((int)rem, NULL, 0);
        if (k == KEY_TIMEOUT || k == KEY_RESIZE_EV || k == KEY_NONE)
            continue;
        if (k == KEY_CTRL_C || k == 'q' || k == 'Q')
            break;

        if (k == KEY_UP || k == 'k') {
            if (idx > 0) idx--;
        } else if (k == KEY_DOWN || k == 'j') {
            if (nets.len > 0 && idx + 1 < (int)nets.len) idx++;
        } else if (k == 'r' || k == 'R') {
            int rows = 24, cols = 80;
            term_size(&rows, &cols);
            draw_status_bar_now(rows, cols, "Scanning...");
            NetList new_nets;
            char serr[256] = "";
            bool sok = scan_networks(iface, &new_nets, serr, sizeof(serr));
            if (new_nets.len > 0 || sok) {
                netlist_free(&nets);
                nets = new_nets;
            } else {
                netlist_free(&new_nets);
            }
            wpaconf_free(&cfg);
            if (!read_wpa_config(&cfg, cfg_err, sizeof(cfg_err))) {
                memset(&cfg, 0, sizeof(cfg));
                (void)wpaconf_push_str(&cfg.global_lines, &cfg.nglobal, "ctrl_interface=/run/wpa_supplicant", false);
                (void)wpaconf_push_str(&cfg.global_lines, &cfg.nglobal, "update_config=1", false);
            }
            (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
            (void)current_ip(iface, ip, sizeof(ip));
            last_status_ms = mono_ms();
            if (!sok && serr[0]) snprintf(status, sizeof(status), "Scan error: %s", serr);
            else snprintf(status, sizeof(status), "%zu jaringan ditemukan.", nets.len);
        } else if ((k == KEY_ENTER || k == 'p' || k == 'P') && nets.len > 0) {
            bool force_ask = (k == 'p' || k == 'P');
            if (idx >= 0 && idx < (int)nets.len) {
                connect_flow(iface, nets.items[idx].ssid, nets.items[idx].sec,
                             &cfg, force_ask, false, status, sizeof(status));
                wpaconf_free(&cfg);
                (void)read_wpa_config(&cfg, cfg_err, sizeof(cfg_err));
                (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
                (void)current_ip(iface, ip, sizeof(ip));
                last_status_ms = mono_ms();
            }
        } else if (k == 'h' || k == 'H') {
            char hssid[256] = "";
            if (prompt_line("Hidden SSID (ESC batal): ", false, hssid, sizeof(hssid)) && hssid[0]) {
                connect_flow(iface, hssid, "WPA2/3", &cfg, true, true, status, sizeof(status));
                wpaconf_free(&cfg);
                (void)read_wpa_config(&cfg, cfg_err, sizeof(cfg_err));
                (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
                (void)current_ip(iface, ip, sizeof(ip));
                last_status_ms = mono_ms();
            }
        } else if ((k == 'x' || k == 'X') && nets.len > 0 && idx >= 0 && idx < (int)nets.len) {
            const char *ssid = nets.items[idx].ssid;
            if (wpaconf_find_saved(&cfg, ssid) >= 0) {
                char err[256] = "";
                int lfd = acquire_op_lock(4000, err, sizeof(err));
                if (lfd < 0) {
                    snprintf(status, sizeof(status), "Gagal menghapus '%s': %s", ssid, err);
                } else {
                    WpaConfig cur_cfg;
                    if (!read_wpa_config(&cur_cfg, err, sizeof(err))) {
                        snprintf(status, sizeof(status), "Gagal menghapus '%s': %s", ssid, err);
                    } else {
                        if (wpaconf_find_saved(&cur_cfg, ssid) >= 0) {
                            wpaconf_del_saved(&cur_cfg, ssid);
                            if (write_saved_blocks(&cur_cfg, iface, NULL, err, sizeof(err))) {
                                if (wpa_ctrl_available(iface)) {
                                    CmdRes rc = wpa_cli_1(iface, "reconfigure", 5000);
                                    cmdres_free(&rc);
                                }
                                snprintf(status, sizeof(status), "'%s' dihapus dari daftar tersimpan.", ssid);
                            } else {
                                snprintf(status, sizeof(status), "Gagal menghapus '%s': %s", ssid, err);
                            }
                        } else {
                            snprintf(status, sizeof(status), "'%s' dihapus dari daftar tersimpan.", ssid);
                        }
                        wpaconf_free(&cfg);
                        cfg = cur_cfg;
                    }
                    release_op_lock(lfd);
                }
            } else {
                snprintf(status, sizeof(status), "'%s' belum tersimpan.", ssid);
            }
        } else if (k == 'd' || k == 'D') {
            if (wpa_ctrl_available(iface)) {
                CmdRes r = wpa_cli_1(iface, "disconnect", 4000);
                cmdres_free(&r);
                snprintf(status, sizeof(status), "Wi-Fi diputus (wpa_supplicant tetap siap).");
            } else {
                char rcs[PATH_MAX];
                bin_path("rc-service", "/sbin/rc-service", rcs, sizeof(rcs));
                char *da[] = { rcs, "wpa_supplicant", "stop", NULL };
                CmdRes r = run_cmd(da, NULL, 15000);
                cmdres_free(&r);
                snprintf(status, sizeof(status), "wpa_supplicant dihentikan.");
            }
            (void)current_ssid(iface, cur_ssid, sizeof(cur_ssid));
            (void)current_ip(iface, ip, sizeof(ip));
            last_status_ms = mono_ms();
        }
    }

    wpaconf_free(&cfg);
    netlist_free(&nets);
    term_restore();
    return 0;
}

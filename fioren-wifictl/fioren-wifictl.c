#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <resolv.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_NETS 128
#define MAX_SAVED 64
#define MAX_META 64
#define RUN_DIR "/run/fioren-wifictl"
#define META_PATH "/etc/fioren-wifictl.conf"
#define STATE_PATH RUN_DIR "/state"
#define LOCK_PATH RUN_DIR "/op.lock"
#define DNS_BAK_PATH RUN_DIR "/resolv.bak"
#define CA_BUNDLE "/etc/ssl/certs/ca-certificates.crt"

static void wipe_secret(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static bool ensure_run_dir(void) {
    if (mkdir(RUN_DIR, 0700) != 0 && errno != EEXIST)
        return false;
    struct stat st;
    if (lstat(RUN_DIR, &st) != 0 || !S_ISDIR(st.st_mode) || st.st_uid != geteuid())
        return false;
    chmod(RUN_DIR, 0700);
    return true;
}

static FILE *open_atomic_tmp(const char *base_path, char *tmp_out, size_t tcap, mode_t mode) {
    snprintf(tmp_out, tcap, "%s.tmp.%ld", base_path, (long)getpid());
    unlink(tmp_out);
    int fd = open(tmp_out, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, mode);
    if (fd < 0) return NULL;
    fchmod(fd, mode);
    FILE *f = fdopen(fd, "w");
    if (!f) {
        close(fd);
        unlink(tmp_out);
        return NULL;
    }
    return f;
}

static bool close_and_rename_tmp(FILE *f, const char *tmp_path, const char *dst_path) {
    bool ok = (fflush(f) == 0 && !ferror(f));
    if (ok) (void)fsync(fileno(f));
    if (fclose(f) != 0) ok = false;
    if (ok && rename(tmp_path, dst_path) == 0)
        return true;
    unlink(tmp_path);
    return false;
}

static volatile sig_atomic_t g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    g_stop = 1;
}

/* Detect when an unprivileged caller (e.g. fioren-bar) closes our stdout pipe
 * to cancel a job; privileged helpers cannot be killed with SIGTERM by UID 1000. */
static bool caller_pipe_closed(void) {
    if (g_stop) return true;
    struct stat st;
    if (fstat(STDOUT_FILENO, &st) == 0 && S_ISFIFO(st.st_mode)) {
        struct pollfd pfd = { .fd = STDOUT_FILENO, .events = 0 };
        if (poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLERR | POLLHUP | POLLNVAL))) {
            g_stop = 1;
            return true;
        }
    }
    return false;
}

/* Serialize mutating Wi-Fi operations across concurrent bar / CLI invocations. */
static int acquire_op_lock(int timeout_ms) {
    if (!ensure_run_dir()) return -1;
    int fd = open(LOCK_PATH, O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    for (;;) {
        if (flock(fd, LOCK_EX | LOCK_NB) == 0) return fd;
        if (errno != EWOULDBLOCK && errno != EINTR) {
            close(fd);
            return -1;
        }
        if (caller_pipe_closed()) {
            close(fd);
            return -1;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long el = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (el >= timeout_ms) {
            close(fd);
            return -1;
        }
        struct timespec ts = { 0, 50000000 }; /* 50 ms */
        nanosleep(&ts, NULL);
    }
}

static void release_op_lock(int fd) {
    if (fd >= 0) {
        (void)flock(fd, LOCK_UN);
        close(fd);
    }
}

/* RFC 1320 MD4 for MSCHAPv2 NT-hash (avoids OpenSSL legacy provider dependency). */
static uint32_t md4_rotl(uint32_t x, int n) {
    return (x << n) | (x >> (32 - n));
}

static void md4_block(uint32_t st[4], const uint8_t blk[64]) {
    uint32_t x[16];
    for (int i = 0; i < 16; i++) {
        x[i] = (uint32_t)blk[i * 4]
             | ((uint32_t)blk[i * 4 + 1] << 8)
             | ((uint32_t)blk[i * 4 + 2] << 16)
             | ((uint32_t)blk[i * 4 + 3] << 24);
    }
    uint32_t a = st[0], b = st[1], c = st[2], d = st[3];
    static const int r1[4] = { 3, 7, 11, 19 };
    for (int i = 0; i < 16; i++) {
        uint32_t f = (b & c) | ((~b) & d);
        uint32_t t = a + f + x[i];
        t = md4_rotl(t, r1[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    static const int r2[4] = { 3, 5, 9, 13 };
    static const int k2[16] = { 0,4,8,12, 1,5,9,13, 2,6,10,14, 3,7,11,15 };
    for (int i = 0; i < 16; i++) {
        uint32_t f = (b & c) | (b & d) | (c & d);
        uint32_t t = a + f + x[k2[i]] + 0x5a827999U;
        t = md4_rotl(t, r2[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    static const int r3[4] = { 3, 9, 11, 15 };
    static const int k3[16] = { 0,8,4,12, 2,10,6,14, 1,9,5,13, 3,11,7,15 };
    for (int i = 0; i < 16; i++) {
        uint32_t f = b ^ c ^ d;
        uint32_t t = a + f + x[k3[i]] + 0x6ed9eba1U;
        t = md4_rotl(t, r3[i & 3]);
        a = d; d = c; c = b; b = t;
    }
    st[0] += a; st[1] += b; st[2] += c; st[3] += d;
}

static void nt_hash_hex(const char *pw, char out[33]) {
    uint8_t utf16[512];
    size_t ulen = 0;
    const unsigned char *p = (const unsigned char *)pw;
    while (*p && ulen + 2 <= sizeof(utf16)) {
        uint32_t cp = 0;
        if (*p < 0x80) {
            cp = *p++;
        } else if ((*p & 0xe0) == 0xc0 && (p[1] & 0xc0) == 0x80) {
            cp = ((uint32_t)(p[0] & 0x1f) << 6) | (p[1] & 0x3f);
            p += 2;
        } else if ((*p & 0xf0) == 0xe0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80) {
            cp = ((uint32_t)(p[0] & 0x0f) << 12) | ((uint32_t)(p[1] & 0x3f) << 6) | (p[2] & 0x3f);
            p += 3;
        } else if ((*p & 0xf8) == 0xf0 && (p[1] & 0xc0) == 0x80 && (p[2] & 0xc0) == 0x80 && (p[3] & 0xc0) == 0x80) {
            cp = ((uint32_t)(p[0] & 0x07) << 18) | ((uint32_t)(p[1] & 0x3f) << 12)
               | ((uint32_t)(p[2] & 0x3f) << 6) | (p[3] & 0x3f);
            p += 4;
        } else {
            p++;
            continue;
        }
        if (cp <= 0xffff) {
            utf16[ulen++] = (uint8_t)(cp & 0xff);
            utf16[ulen++] = (uint8_t)((cp >> 8) & 0xff);
        } else if (ulen + 4 <= sizeof(utf16)) {
            cp -= 0x10000;
            uint32_t hi = 0xd800 | (cp >> 10);
            uint32_t lo = 0xdc00 | (cp & 0x3ff);
            utf16[ulen++] = (uint8_t)(hi & 0xff);
            utf16[ulen++] = (uint8_t)((hi >> 8) & 0xff);
            utf16[ulen++] = (uint8_t)(lo & 0xff);
            utf16[ulen++] = (uint8_t)((lo >> 8) & 0xff);
        }
    }

    uint32_t st[4] = { 0x67452301U, 0xefcdab89U, 0x98badcfeU, 0x10325476U };
    uint8_t buf[64];
    size_t off = 0;
    while (off + 64 <= ulen) {
        md4_block(st, utf16 + off);
        off += 64;
    }
    memset(buf, 0, sizeof(buf));
    size_t rem = ulen - off;
    if (rem > 0) memcpy(buf, utf16 + off, rem);
    buf[rem++] = 0x80;
    if (rem > 56) {
        md4_block(st, buf);
        memset(buf, 0, sizeof(buf));
    }
    uint64_t bits = (uint64_t)ulen * 8ULL;
    for (int i = 0; i < 8; i++)
        buf[56 + i] = (uint8_t)((bits >> (i * 8)) & 0xff);
    md4_block(st, buf);

    static const char hx[] = "0123456789abcdef";
    uint8_t dig[16];
    for (int i = 0; i < 4; i++) {
        dig[i * 4]     = (uint8_t)(st[i] & 0xff);
        dig[i * 4 + 1] = (uint8_t)((st[i] >> 8) & 0xff);
        dig[i * 4 + 2] = (uint8_t)((st[i] >> 16) & 0xff);
        dig[i * 4 + 3] = (uint8_t)((st[i] >> 24) & 0xff);
    }
    for (int i = 0; i < 16; i++) {
        out[i * 2]     = hx[(dig[i] >> 4) & 0xf];
        out[i * 2 + 1] = hx[dig[i] & 0xf];
    }
    out[32] = 0;
    wipe_secret(utf16, sizeof(utf16));
    wipe_secret(buf, sizeof(buf));
    wipe_secret(dig, sizeof(dig));
    wipe_secret(st, sizeof(st));
}

static bool read_line_trimmed(const char *path, char *out, size_t cap) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool ok = (fgets(out, (int)cap, f) != NULL);
    fclose(f);
    if (!ok) return false;
    size_t n = strlen(out);
    while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' || out[n - 1] == ' ' || out[n - 1] == '\t'))
        out[--n] = 0;
    return n > 0;
}

static void clean_field(char *s) {
    for (; *s; s++) {
        if (*s == '\t' || *s == '\n' || *s == '\r') *s = ' ';
    }
}

static void strip_hex_prefix(char *s) {
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        memmove(s, s + 2, strlen(s + 2) + 1);
    for (char *p = s; *p; p++) *p = (char)tolower((unsigned char)*p);
}

static void hex_encode(const char *in, char *out, size_t cap) {
    static const char hx[] = "0123456789abcdef";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && o + 3 <= cap; p++) {
        out[o++] = hx[(*p >> 4) & 0xf];
        out[o++] = hx[*p & 0xf];
    }
    out[o] = 0;
}

static int hex_val(int c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void unescape_wpa(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (size_t i = 0; in[i] && o + 1 < cap; i++) {
        if (in[i] == '\\' && in[i + 1] == 'x' && hex_val(in[i + 2]) >= 0 && hex_val(in[i + 3]) >= 0) {
            unsigned char b = (unsigned char)((hex_val(in[i + 2]) << 4) | hex_val(in[i + 3]));
            out[o++] = (b == '\t' || b == '\n' || b == '\r' || b == 0) ? ' ' : (char)b;
            i += 3;
        } else if (in[i] == '\\' && in[i + 1]) {
            out[o++] = in[++i];
        } else {
            out[o++] = in[i];
        }
    }
    out[o] = 0;
}

static bool sanitize_wpa_str(const char *in, char *out, size_t cap) {
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p; p++) {
        if (*p < 0x20 || *p == 0x7f) return false;
        if (*p == '"' || *p == '\\') {
            if (o + 3 >= cap) return false;
            out[o++] = '\\';
            out[o++] = (char)*p;
        } else {
            if (o + 2 >= cap) return false;
            out[o++] = (char)*p;
        }
    }
    out[o] = 0;
    return true;
}

static bool valid_ipv4(const char *s) {
    if (!s || !s[0]) return false;
    struct in_addr a;
    return inet_pton(AF_INET, s, &a) == 1;
}

static bool valid_ipv4_cidr(const char *s) {
    if (!s || !s[0]) return false;
    char ip[32];
    const char *sl = strchr(s, '/');
    if (!sl) return valid_ipv4(s);
    size_t len = (size_t)(sl - s);
    if (len == 0 || len >= sizeof(ip)) return false;
    memcpy(ip, s, len);
    ip[len] = 0;
    if (!valid_ipv4(ip)) return false;
    char *end = NULL;
    long pfx = strtol(sl + 1, &end, 10);
    return end != sl + 1 && *end == '\0' && pfx >= 1 && pfx <= 32;
}

static bool valid_eap_method(const char *s) {
    return s && (!strcasecmp(s, "PEAP") || !strcasecmp(s, "TTLS") ||
                 !strcasecmp(s, "TLS") || !strcasecmp(s, "PWD"));
}

static bool valid_ca_cert_path(const char *p, char *resolved_out, size_t out_cap) {
    if (resolved_out && out_cap > 0) resolved_out[0] = 0;
    if (!p || p[0] != '/') return false;
    if (strstr(p, "..") != NULL) return false;
    for (const unsigned char *c = (const unsigned char *)p; *c; c++) {
        if (*c < 0x20 || *c == 0x7f) return false;
    }
    /* Resolve symlinks first AND return the canonical path so callers pass the
     * resolved trusted path (eliminating TOCTOU symlink swaps to /etc/shadow). */
    char resolved[PATH_MAX];
    if (!realpath(p, resolved)) return false;
    bool good_dir = (!strncmp(resolved, "/etc/ssl/certs/", 15) ||
                     !strncmp(resolved, "/usr/share/ca-certificates/", 27) ||
                     !strncmp(resolved, "/etc/ca-certificates/", 21));
    if (!good_dir) return false;
    struct stat st;
    if (lstat(resolved, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    if (resolved_out && out_cap > 0) {
        if (strlen(resolved) >= out_cap) return false;
        snprintf(resolved_out, out_cap, "%s", resolved);
    }
    return true;
}

static void sanitize_portal_url(const char *raw, char *out, size_t cap) {
    if (!out || cap == 0) return;
    out[0] = 0;
    if (!raw || !raw[0]) return;
    if (strncasecmp(raw, "http://", 7) != 0 && strncasecmp(raw, "https://", 8) != 0)
        return;
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)raw; *p && n + 1 < cap; p++) {
        if (*p <= 0x20 || *p >= 0x7f || *p == '\'' || *p == '"' || *p == '`' || *p == '\\')
            return;
        out[n++] = (char)*p;
    }
    out[n] = 0;
}

static void exec_sys_bin(char *const argv[]) {
    if (argv[0][0] == '/') {
        execv(argv[0], argv);
        _exit(127);
    }
    static const char *const dirs[] = { "/usr/sbin", "/sbin", "/usr/bin", "/bin", NULL };
    for (int i = 0; dirs[i]; i++) {
        char path[256];
        int n = snprintf(path, sizeof(path), "%s/%s", dirs[i], argv[0]);
        if (n > 0 && n < (int)sizeof(path))
            execv(path, argv);
    }
    _exit(127);
}

static int run_argv(char *const argv[], char *out, size_t cap, int timeout_ms) {
    int pf[2];
    if (pipe2(pf, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pf[0]);
        close(pf[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) {
                dup2(devnull, STDIN_FILENO);
                if (devnull > 2) close(devnull);
            }
        }
        close(pf[0]);
        if (pf[1] == STDOUT_FILENO) {
            fcntl(STDOUT_FILENO, F_SETFD, 0);
        } else {
            dup2(pf[1], STDOUT_FILENO);
        }
        if (pf[1] == STDERR_FILENO) {
            fcntl(STDERR_FILENO, F_SETFD, 0);
        } else {
            dup2(pf[1], STDERR_FILENO);
        }
        if (pf[1] > 2) close(pf[1]);
        signal(SIGPIPE, SIG_DFL);
        exec_sys_bin(argv);
    }
    close(pf[1]);
    size_t total = 0;
    if (out && cap > 0) out[0] = 0;
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int flags = fcntl(pf[0], F_GETFL, 0);
    fcntl(pf[0], F_SETFL, flags | O_NONBLOCK);
    bool eof = false;
    while (!eof) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long elapsed = (now.tv_sec - start.tv_sec) * 1000L + (now.tv_nsec - start.tv_nsec) / 1000000L;
        int rem = timeout_ms - (int)elapsed;
        if (rem <= 0) {
            kill(pid, SIGKILL);
            break;
        }
        struct pollfd pfd = { .fd = pf[0], .events = POLLIN };
        int pr = poll(&pfd, 1, rem);
        if (pr <= 0) {
            if (pr < 0 && errno == EINTR) continue;
            kill(pid, SIGKILL);
            break;
        }
        char buf[512];
        ssize_t r = read(pf[0], buf, sizeof(buf));
        if (r > 0) {
            if (out && cap > 1 && total + 1 < cap) {
                size_t copy = (size_t)r;
                if (total + copy >= cap) copy = cap - 1 - total;
                memcpy(out + total, buf, copy);
                total += copy;
                out[total] = 0;
            }
        } else if (r == 0) {
            eof = true;
        } else if (errno != EAGAIN && errno != EINTR) {
            eof = true;
        }
    }
    close(pf[0]);
    int st = 0;
    pid_t wr;
    do {
        wr = waitpid(pid, &st, 0);
    } while (wr < 0 && errno == EINTR);
    if (wr != pid) return -1;
    return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

static void detect_ifaces(char *wifi_if, size_t wcap, char *eth_if, size_t ecap, bool *eth_up) {
    wifi_if[0] = 0;
    eth_if[0] = 0;
    *eth_up = false;
    DIR *d = opendir("/sys/class/net");
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.' || !strcmp(de->d_name, "lo")) continue;
        char p[320];
        snprintf(p, sizeof(p), "/sys/class/net/%s/wireless", de->d_name);
        if (access(p, F_OK) == 0) {
            if (!wifi_if[0]) snprintf(wifi_if, wcap, "%.31s", de->d_name);
            continue;
        }
        if (!strncmp(de->d_name, "en", 2) || !strncmp(de->d_name, "eth", 3)) {
            char st[32] = "";
            snprintf(p, sizeof(p), "/sys/class/net/%s/operstate", de->d_name);
            read_line_trimmed(p, st, sizeof(st));
            bool up = (!strcmp(st, "up"));
            if (!eth_if[0] || (up && !*eth_up)) {
                snprintf(eth_if, ecap, "%.31s", de->d_name);
                *eth_up = up;
            }
        }
    }
    closedir(d);
}

static void detect_wifi_label(const char *iface, char *out, size_t cap) {
    if (!iface || !iface[0]) {
        snprintf(out, cap, "No Wi-Fi adapter");
        return;
    }
    char p[256], ven[32] = "", dev[32] = "", sven[32] = "", sdev[32] = "", drv[64] = "";
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/vendor", iface);
    bool has_pci = read_line_trimmed(p, ven, sizeof(ven));
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/device", iface);
    has_pci = has_pci && read_line_trimmed(p, dev, sizeof(dev));

    if (!has_pci) {
        char prod[96] = "";
        snprintf(p, sizeof(p), "/sys/class/net/%s/device/../product", iface);
        if (read_line_trimmed(p, prod, sizeof(prod))) {
            clean_field(prod);
            snprintf(out, cap, "%s \u00b7 %s", iface, prod);
            return;
        }
        snprintf(out, cap, "%s", iface);
        return;
    }

    strip_hex_prefix(ven);
    strip_hex_prefix(dev);
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/subsystem_vendor", iface);
    if (read_line_trimmed(p, sven, sizeof(sven))) strip_hex_prefix(sven);
    snprintf(p, sizeof(p), "/sys/class/net/%s/device/subsystem_device", iface);
    if (read_line_trimmed(p, sdev, sizeof(sdev))) strip_hex_prefix(sdev);

    char cache_path[160] = "";
    char hw_sig[160] = "";
    snprintf(hw_sig, sizeof(hw_sig), "%s:%s:%s:%s", ven, dev, sven, sdev);
    if (ensure_run_dir()) {
        snprintf(cache_path, sizeof(cache_path), RUN_DIR "/hwlabel.%.31s", iface);
        int cfd = open(cache_path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
        if (cfd >= 0) {
            struct stat st;
            if (fstat(cfd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid()) {
                FILE *cf = fdopen(cfd, "r");
                if (cf) {
                    char sig_line[160] = "", lbl_line[256] = "";
                    bool ok = (fgets(sig_line, sizeof(sig_line), cf) != NULL &&
                               fgets(lbl_line, sizeof(lbl_line), cf) != NULL);
                    fclose(cf);
                    if (ok) {
                        size_t sn = strlen(sig_line);
                        while (sn > 0 && (sig_line[sn - 1] == '\n' || sig_line[sn - 1] == '\r')) sig_line[--sn] = 0;
                        size_t ln = strlen(lbl_line);
                        while (ln > 0 && (lbl_line[ln - 1] == '\n' || lbl_line[ln - 1] == '\r')) lbl_line[--ln] = 0;
                        if (strcmp(sig_line, hw_sig) == 0 && lbl_line[0]) {
                            snprintf(out, cap, "%s", lbl_line);
                            return;
                        }
                    }
                } else {
                    close(cfd);
                }
            } else {
                close(cfd);
            }
        }
    }

    char model[160] = "", sub_model[160] = "";
    FILE *pf = fopen("/usr/share/hwdata/pci.ids", "r");
    if (pf) {
        char line[512];
        bool in_ven = false, in_dev = false;
        size_t vlen = strlen(ven), dlen = strlen(dev);
        while (fgets(line, sizeof(line), pf)) {
            if (line[0] == '#' || line[0] == '\n') continue;
            if (line[0] == 'C' && line[1] == ' ') break;
            if (line[0] != '\t') {
                if (in_dev) break;
                in_ven = (vlen > 0 && strncmp(line, ven, vlen) == 0 && line[vlen] == ' ');
                in_dev = false;
            } else if (in_ven && line[1] != '\t') {
                char *q = line + 1;
                if (in_dev) break;
                if (dlen > 0 && strncmp(q, dev, dlen) == 0 && q[dlen] == ' ') {
                    q += dlen;
                    while (*q == ' ' || *q == '\t') q++;
                    size_t n = strlen(q);
                    while (n > 0 && (q[n - 1] == '\n' || q[n - 1] == '\r')) q[--n] = 0;
                    snprintf(model, sizeof(model), "%.159s", q);
                    in_dev = true;
                }
            } else if (in_dev && line[1] == '\t' && sven[0] && sdev[0]) {
                char *q = line + 2;
                char pair[68];
                snprintf(pair, sizeof(pair), "%.31s %.31s", sven, sdev);
                size_t plen = strlen(pair);
                if (strncmp(q, pair, plen) == 0 && q[plen] == ' ') {
                    q += plen;
                    while (*q == ' ' || *q == '\t') q++;
                    size_t n = strlen(q);
                    while (n > 0 && (q[n - 1] == '\n' || q[n - 1] == '\r')) q[--n] = 0;
                    snprintf(sub_model, sizeof(sub_model), "%.159s", q);
                    break;
                }
            }
        }
        fclose(pf);
    }

    const char *best = sub_model[0] ? sub_model : model;
    if (best[0]) {
        snprintf(out, cap, "%s \u00b7 %s", iface, best);
    } else {
        snprintf(p, sizeof(p), "/sys/class/net/%s/device/uevent", iface);
        FILE *uf = fopen(p, "r");
        if (uf) {
            char line[256];
            while (fgets(line, sizeof(line), uf)) {
                if (strncmp(line, "DRIVER=", 7) == 0) {
                    snprintf(drv, sizeof(drv), "%.63s", line + 7);
                    size_t n = strlen(drv);
                    while (n > 0 && (drv[n - 1] == '\n' || drv[n - 1] == '\r')) drv[--n] = 0;
                    break;
                }
            }
            fclose(uf);
        }
        if (drv[0]) snprintf(out, cap, "%s \u00b7 %s", iface, drv);
        else snprintf(out, cap, "%s", iface);
    }
    if (cache_path[0] && out[0]) {
        char tmp[192];
        FILE *cf = open_atomic_tmp(cache_path, tmp, sizeof(tmp), 0600);
        if (cf) {
            fprintf(cf, "%s\n%s\n", hw_sig, out);
            close_and_rename_tmp(cf, tmp, cache_path);
        }
    }
}

static const char *detect_rfkill(const char *iface) {
    DIR *d = opendir("/sys/class/rfkill");
    if (!d) return "none";
    bool found = false, hard = false, soft = false;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char p[320], tp[32] = "", s[16] = "", h[16] = "";
        snprintf(p, sizeof(p), "/sys/class/rfkill/%s/type", de->d_name);
        if (!read_line_trimmed(p, tp, sizeof(tp)) || strcmp(tp, "wlan") != 0) continue;
        found = true;
        snprintf(p, sizeof(p), "/sys/class/rfkill/%s/hard", de->d_name);
        read_line_trimmed(p, h, sizeof(h));
        snprintf(p, sizeof(p), "/sys/class/rfkill/%s/soft", de->d_name);
        read_line_trimmed(p, s, sizeof(s));
        if (h[0] == '1') hard = true;
        if (s[0] == '1') soft = true;
    }
    closedir(d);
    (void)iface;
    if (!found) return "none";
    if (hard) return "hard";
    if (soft) return "soft";
    return "on";
}

static int freq_to_ch(int freq) {
    if (freq == 2484) return 14;
    if (freq >= 2412 && freq <= 2472) return (freq - 2407) / 5;
    if (freq >= 5180 && freq <= 5885) return (freq - 5000) / 5;
    if (freq >= 5955 && freq <= 7115) return (freq - 5950) / 5;
    return 0;
}

static int freq_to_band_bit(int freq) {
    if (freq >= 5925) return 4;
    if (freq >= 5000) return 2;
    if (freq >= 2400) return 1;
    return 0;
}

static const char *band_bit_str(int m) {
    if ((m & 4) && (m & 2) && (m & 1)) return "6G\u00b75G\u00b72.4G";
    if ((m & 4) && (m & 2)) return "6G\u00b75G";
    if ((m & 2) && (m & 1)) return "5G\u00b72.4G";
    if (m & 4) return "6G";
    if (m & 2) return "5G";
    if (m & 1) return "2.4G";
    return "";
}

static void get_iface_ip_mac(const char *iface, char *ip4, size_t icap, char *mac, size_t mcap) {
    ip4[0] = 0;
    mac[0] = 0;
    if (!iface || !iface[0]) return;
    char p[256];
    snprintf(p, sizeof(p), "/sys/class/net/%s/address", iface);
    read_line_trimmed(p, mac, mcap);

    char out[2048];
    char *const argv[] = { "ip", "-4", "-o", "addr", "show", "dev", (char *)iface, NULL };
    if (run_argv(argv, out, sizeof(out), 1500) == 0) {
        char *inet = strstr(out, "inet ");
        if (inet) {
            inet += 5;
            char *sp = strchr(inet, ' ');
            char *sl = strchr(inet, '/');
            char *end = (sl && (!sp || sl < sp)) ? sl : sp;
            size_t len = end ? (size_t)(end - inet) : strlen(inet);
            if (len >= icap) len = icap - 1;
            memcpy(ip4, inet, len);
            ip4[len] = 0;
        }
    }
}

static void get_default_gw(const char *iface, char *gw, size_t cap) {
    gw[0] = 0;
    FILE *f = fopen("/proc/net/route", "r");
    if (!f) return;
    char line[256];
    if (fgets(line, sizeof(line), f)) {
        while (fgets(line, sizeof(line), f)) {
            char dev[64];
            unsigned long dest = 0, g = 0;
            if (sscanf(line, "%63s %lx %lx", dev, &dest, &g) == 3 && dest == 0) {
                if (!iface[0] || strcmp(dev, iface) == 0) {
                    struct in_addr addr;
                    addr.s_addr = (in_addr_t)g;
                    snprintf(gw, cap, "%s", inet_ntoa(addr));
                    break;
                }
            }
        }
    }
    fclose(f);
}

static void get_dns_list(char *out, size_t cap) {
    out[0] = 0;
    FILE *f = fopen("/etc/resolv.conf", "r");
    if (!f) return;
    char line[256];
    size_t o = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "nameserver", 10) != 0) continue;
        char *p = line + 10;
        while (*p == ' ' || *p == '\t') p++;
        char *e = p;
        while (*e && *e != ' ' && *e != '\t' && *e != '\n' && *e != '\r') e++;
        *e = 0;
        if (!*p) continue;
        if (o > 0 && o + 2 < cap) { out[o++] = ','; out[o++] = ' '; }
        size_t n = strlen(p);
        if (o + n >= cap) break;
        memcpy(out + o, p, n);
        o += n;
        out[o] = 0;
    }
    fclose(f);
}

static void get_iw_link_info(const char *iface, int *mbps, char *gen, size_t gcap, char *width, size_t wcap, int *rssi, int *freq) {
    *mbps = 0;
    gen[0] = 0;
    width[0] = 0;
    if (!iface || !iface[0]) return;
    char out[2048];
    char *const argv[] = { "iw", "dev", (char *)iface, "link", NULL };
    if (run_argv(argv, out, sizeof(out), 1500) != 0) return;

    char *p;
    if ((p = strstr(out, "freq: "))) {
        int fq = atoi(p + 6);
        if (fq > 0) *freq = fq;
    }
    if ((p = strstr(out, "signal: "))) {
        *rssi = atoi(p + 8);
    }
    if ((p = strstr(out, "rx bitrate: "))) {
        *mbps = (int)(atof(p + 12) + 0.5);
        if (strstr(p, "EHT-MCS")) snprintf(gen, gcap, "Wi-Fi 7");
        else if (strstr(p, "HE-MCS")) snprintf(gen, gcap, (*freq >= 5925) ? "Wi-Fi 6E" : "Wi-Fi 6");
        else if (strstr(p, "VHT-MCS")) snprintf(gen, gcap, "Wi-Fi 5");
        else if (strstr(p, "MCS ")) snprintf(gen, gcap, "Wi-Fi 4");
        char *mh;
        if ((mh = strstr(p, "320MHz"))) snprintf(width, wcap, "320 MHz");
        else if ((mh = strstr(p, "160MHz"))) snprintf(width, wcap, "160 MHz");
        else if ((mh = strstr(p, "80MHz"))) snprintf(width, wcap, "80 MHz");
        else if ((mh = strstr(p, "40MHz"))) snprintf(width, wcap, "40 MHz");
        else if ((mh = strstr(p, "20MHz"))) snprintf(width, wcap, "20 MHz");
    }
}

/* wpa_supplicant UNIX datagram control client. */
typedef struct {
    int fd;
    char local_path[108];
} WpaCtrl;

static bool wpa_open(WpaCtrl *wc, const char *iface) {
    wc->fd = -1;
    wc->local_path[0] = 0;
    if (!iface || !iface[0]) return false;

    char remote[108];
    if (snprintf(remote, sizeof(remote), "/run/wpa_supplicant/%s", iface) >= (int)sizeof(remote))
        return false;
    if (access(remote, F_OK) != 0) return false;

    if (!ensure_run_dir()) return false;

    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;

    struct sockaddr_un loc;
    memset(&loc, 0, sizeof(loc));
    loc.sun_family = AF_UNIX;
    /* Sweep stale ctrl.<pid>.sock left behind by crashed runs. */
    {
        DIR *cd = opendir(RUN_DIR);
        if (cd) {
            struct dirent *de;
            while ((de = readdir(cd))) {
                long old_pid = 0;
                char tail = 0;
                if (sscanf(de->d_name, "ctrl.%ld.sock%c", &old_pid, &tail) == 1 &&
                    old_pid > 1 && old_pid != (long)getpid()) {
                    if (kill((pid_t)old_pid, 0) < 0 && errno == ESRCH) {
                        char sp[320];
                        snprintf(sp, sizeof(sp), RUN_DIR "/%.255s", de->d_name);
                        unlink(sp);
                    }
                }
            }
            closedir(cd);
        }
    }
    snprintf(wc->local_path, sizeof(wc->local_path), RUN_DIR "/ctrl.%ld.sock", (long)getpid());
    snprintf(loc.sun_path, sizeof(loc.sun_path), "%s", wc->local_path);
    unlink(wc->local_path);
    if (bind(fd, (struct sockaddr *)&loc, sizeof(loc)) < 0) {
        close(fd);
        wc->local_path[0] = 0;
        return false;
    }
    chmod(wc->local_path, 0600);

    struct sockaddr_un rem;
    memset(&rem, 0, sizeof(rem));
    rem.sun_family = AF_UNIX;
    snprintf(rem.sun_path, sizeof(rem.sun_path), "%s", remote);
    if (connect(fd, (struct sockaddr *)&rem, sizeof(rem)) < 0) {
        close(fd);
        unlink(wc->local_path);
        wc->local_path[0] = 0;
        return false;
    }
    struct timeval tv = { .tv_sec = 2, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    wc->fd = fd;
    return true;
}

static bool wpa_open_retry(WpaCtrl *wc, const char *iface, int attempts) {
    if (attempts < 1) attempts = 1;
    for (int i = 0; i < attempts; i++) {
        if (wpa_open(wc, iface)) return true;
        if (i + 1 < attempts) {
            if (caller_pipe_closed()) return false;
            struct timespec ts = { 0, 150000000 }; /* 150 ms */
            nanosleep(&ts, NULL);
        }
    }
    return false;
}

static const char *diagnose_wifi_unavail(const char *iface) {
    if (!iface || !iface[0]) return "no_adapter";
    const char *rf = detect_rfkill(iface);
    if (!strcmp(rf, "hard")) return "rfkill_hard";
    if (!strcmp(rf, "soft")) return "rfkill_soft";
    return "wpa_socket_missing";
}

static void wpa_close(WpaCtrl *wc) {
    if (wc->fd >= 0) close(wc->fd);
    if (wc->local_path[0]) unlink(wc->local_path);
    wc->fd = -1;
    wc->local_path[0] = 0;
}

static int wpa_req_ev(WpaCtrl *wc, const char *cmd, char *reply, size_t rcap,
                      int timeout_ms, char *ev_out, size_t ev_cap) {
    if (wc->fd < 0) return -1;
    if (send(wc->fd, cmd, strlen(cmd), MSG_NOSIGNAL) < 0) return -1;
    char *buf = malloc(65536);
    if (!buf) return -1;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    int rc = -1;
    for (;;) {
        if (caller_pipe_closed()) break;
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long el = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        int rem = timeout_ms - (int)el;
        if (rem <= 0) break;
        int wait_ms = rem > 200 ? 200 : rem;
        struct pollfd pfd = { .fd = wc->fd, .events = POLLIN };
        int pr = poll(&pfd, 1, wait_ms);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) break;
        ssize_t r = recv(wc->fd, buf, 65535, 0);
        if (r <= 0) {
            if (r < 0 && errno == EINTR) continue;
            break;
        }
        buf[r] = 0;
        /* Preserve unsolicited events when requested so fast connects are never missed. */
        if (buf[0] == '<' && r > 2 && isdigit((unsigned char)buf[1]) && buf[2] == '>') {
            if (ev_out && ev_cap > 1) {
                size_t cur = strlen(ev_out);
                if (cur + (size_t)r + 2 >= ev_cap) {
                    /* Keep newest events instead of silently dropping once full. */
                    ev_out[0] = 0;
                    cur = 0;
                }
                if (cur + (size_t)r + 2 < ev_cap) {
                    memcpy(ev_out + cur, buf, (size_t)r);
                    ev_out[cur + (size_t)r] = '\n';
                    ev_out[cur + (size_t)r + 1] = 0;
                }
            }
            continue;
        }
        if (reply && rcap > 0) {
            size_t n = (size_t)r;
            if (n >= rcap) n = rcap - 1;
            memcpy(reply, buf, n);
            reply[n] = 0;
        }
        rc = 0;
        break;
    }
    free(buf);
    return rc;
}

static int wpa_req(WpaCtrl *wc, const char *cmd, char *reply, size_t rcap, int timeout_ms) {
    return wpa_req_ev(wc, cmd, reply, rcap, timeout_ms, NULL, 0);
}

static bool wpa_ok_reply(const char *r) {
    return r && strncmp(r, "OK", 2) == 0;
}

typedef struct {
    char ssid[65];
    int hidden;
    int autoconnect;
    char band_pref[12];
    char mac_mode[12];
    char ip_mode[12];
    char ip4[32];
    char gw[32];
    char dns[96];
    char ca_mode[16];
    char ca_path[256];
} NetMeta;

static NetMeta g_meta[MAX_META];
static int g_nmeta = 0;

static void meta_load(void) {
    g_nmeta = 0;
    FILE *f = fopen(META_PATH, "r");
    if (!f) return;
    char line[512];
    NetMeta *cur = NULL;
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (strncmp(line, "ssid=", 5) == 0) {
            if (g_nmeta >= MAX_META) { cur = NULL; continue; }
            cur = &g_meta[g_nmeta++];
            memset(cur, 0, sizeof(*cur));
            cur->autoconnect = 1;
            snprintf(cur->band_pref, sizeof(cur->band_pref), "auto");
            snprintf(cur->mac_mode, sizeof(cur->mac_mode), "rand");
            snprintf(cur->ip_mode, sizeof(cur->ip_mode), "dhcp");
            snprintf(cur->ca_mode, sizeof(cur->ca_mode), "system");
            snprintf(cur->ssid, sizeof(cur->ssid), "%.64s", line + 5);
        } else if (!cur) {
            continue;
        } else if (strncmp(line, "hidden=", 7) == 0) cur->hidden = atoi(line + 7);
        else if (strncmp(line, "autoconnect=", 12) == 0) cur->autoconnect = atoi(line + 12);
        else if (strncmp(line, "band_pref=", 10) == 0) snprintf(cur->band_pref, sizeof(cur->band_pref), "%.11s", line + 10);
        else if (strncmp(line, "mac_mode=", 9) == 0) snprintf(cur->mac_mode, sizeof(cur->mac_mode), "%.11s", line + 9);
        else if (strncmp(line, "ip_mode=", 8) == 0) snprintf(cur->ip_mode, sizeof(cur->ip_mode), "%.11s", line + 8);
        else if (strncmp(line, "ip4=", 4) == 0) snprintf(cur->ip4, sizeof(cur->ip4), "%.31s", line + 4);
        else if (strncmp(line, "gw=", 3) == 0) snprintf(cur->gw, sizeof(cur->gw), "%.31s", line + 3);
        else if (strncmp(line, "dns=", 4) == 0) snprintf(cur->dns, sizeof(cur->dns), "%.95s", line + 4);
        else if (strncmp(line, "ca_mode=", 8) == 0) snprintf(cur->ca_mode, sizeof(cur->ca_mode), "%.15s", line + 8);
        else if (strncmp(line, "ca_path=", 8) == 0) snprintf(cur->ca_path, sizeof(cur->ca_path), "%.255s", line + 8);
    }
    fclose(f);
}

static NetMeta *meta_find(const char *ssid, bool create) {
    for (int i = 0; i < g_nmeta; i++) {
        if (strcmp(g_meta[i].ssid, ssid) == 0) return &g_meta[i];
    }
    if (!create) return NULL;
    NetMeta *m = NULL;
    if (g_nmeta < MAX_META) {
        m = &g_meta[g_nmeta++];
    } else {
        /* Evict oldest entry instead of permanently saturating MAX_META=64 over months. */
        memmove(&g_meta[0], &g_meta[1], sizeof(g_meta[0]) * (MAX_META - 1));
        m = &g_meta[MAX_META - 1];
    }
    memset(m, 0, sizeof(*m));
    snprintf(m->ssid, sizeof(m->ssid), "%.64s", ssid);
    m->autoconnect = 1;
    snprintf(m->band_pref, sizeof(m->band_pref), "auto");
    snprintf(m->mac_mode, sizeof(m->mac_mode), "rand");
    snprintf(m->ip_mode, sizeof(m->ip_mode), "dhcp");
    snprintf(m->ca_mode, sizeof(m->ca_mode), "system");
    return m;
}

static void meta_save(void) {
    char tmp[160];
    FILE *f = open_atomic_tmp(META_PATH, tmp, sizeof(tmp), 0600);
    if (!f) return;
    for (int i = 0; i < g_nmeta; i++) {
        NetMeta *m = &g_meta[i];
        if (!m->ssid[0]) continue;
        fprintf(f, "ssid=%s\nhidden=%d\nautoconnect=%d\nband_pref=%s\nmac_mode=%s\nip_mode=%s\nip4=%s\ngw=%s\ndns=%s\nca_mode=%s\nca_path=%s\n\n",
                m->ssid, m->hidden, m->autoconnect, m->band_pref, m->mac_mode,
                m->ip_mode, m->ip4, m->gw, m->dns, m->ca_mode, m->ca_path);
    }
    close_and_rename_tmp(f, tmp, META_PATH);
}

typedef struct {
    char portal_state[24];
    char portal_url[256];
    char last_err[24];
    char last_err_detail[160];
    int dns_bypass;
    char custom_dns[96];
    char last_ssid[65];
} RuntimeState;

static void rt_load(RuntimeState *rs) {
    memset(rs, 0, sizeof(*rs));
    snprintf(rs->portal_state, sizeof(rs->portal_state), "unknown");
    snprintf(rs->last_err, sizeof(rs->last_err), "none");
    if (!ensure_run_dir()) return;
    int fd = open(STATE_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0) return;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(fd);
        return;
    }
    FILE *f = fdopen(fd, "r");
    if (!f) { close(fd); return; }
    char line[384];
    while (fgets(line, sizeof(line), f)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        if (strncmp(line, "portal_state=", 13) == 0) snprintf(rs->portal_state, sizeof(rs->portal_state), "%.23s", line + 13);
        else if (strncmp(line, "portal_url=", 11) == 0) snprintf(rs->portal_url, sizeof(rs->portal_url), "%.255s", line + 11);
        else if (strncmp(line, "last_err=", 9) == 0) snprintf(rs->last_err, sizeof(rs->last_err), "%.23s", line + 9);
        else if (strncmp(line, "last_err_detail=", 16) == 0) snprintf(rs->last_err_detail, sizeof(rs->last_err_detail), "%.159s", line + 16);
        else if (strncmp(line, "dns_bypass=", 11) == 0) rs->dns_bypass = atoi(line + 11);
        else if (strncmp(line, "custom_dns=", 11) == 0) snprintf(rs->custom_dns, sizeof(rs->custom_dns), "%.95s", line + 11);
        else if (strncmp(line, "last_ssid=", 10) == 0) snprintf(rs->last_ssid, sizeof(rs->last_ssid), "%.64s", line + 10);
    }
    fclose(f);
}

static void rt_save(const RuntimeState *rs) {
    if (!ensure_run_dir()) return;
    char tmp[160];
    FILE *f = open_atomic_tmp(STATE_PATH, tmp, sizeof(tmp), 0600);
    if (!f) return;
    fprintf(f, "portal_state=%s\nportal_url=%s\nlast_err=%s\nlast_err_detail=%s\ndns_bypass=%d\ncustom_dns=%s\nlast_ssid=%s\n",
            rs->portal_state, rs->portal_url, rs->last_err, rs->last_err_detail,
            rs->dns_bypass, rs->custom_dns, rs->last_ssid);
    close_and_rename_tmp(f, tmp, STATE_PATH);
}

static void write_resolv_dns(const char *dns_csv) {
    if (!dns_csv || !dns_csv[0]) return;
    char tmp[160];
    FILE *f = open_atomic_tmp("/etc/resolv.conf.fioren", tmp, sizeof(tmp), 0644);
    if (!f) return;
    char copy[128];
    snprintf(copy, sizeof(copy), "%s", dns_csv);
    char *tok = strtok(copy, ", ");
    int wrote = 0;
    while (tok) {
        struct in_addr a;
        if (inet_pton(AF_INET, tok, &a) == 1) {
            fprintf(f, "nameserver %s\n", tok);
            wrote++;
        }
        tok = strtok(NULL, ", ");
    }
    if (wrote > 0) close_and_rename_tmp(f, tmp, "/etc/resolv.conf");
    else { fclose(f); unlink(tmp); }
}

static void backup_resolv_once(void) {
    if (!ensure_run_dir()) return;
    struct stat st;
    if (lstat(DNS_BAK_PATH, &st) == 0) return;
    FILE *in = fopen("/etc/resolv.conf", "r");
    if (!in) return;
    char tmp[160];
    FILE *out = open_atomic_tmp(DNS_BAK_PATH, tmp, sizeof(tmp), 0600);
    if (!out) { fclose(in); return; }
    char buf[1024];
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, r, out);
    fclose(in);
    close_and_rename_tmp(out, tmp, DNS_BAK_PATH);
}

static void restore_resolv(void) {
    if (!ensure_run_dir()) return;
    int ifd = open(DNS_BAK_PATH, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
    if (ifd < 0) return;
    struct stat st;
    if (fstat(ifd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(ifd);
        return;
    }
    FILE *in = fdopen(ifd, "r");
    if (!in) { close(ifd); return; }
    char tmp[160];
    FILE *out = open_atomic_tmp("/etc/resolv.conf.fioren", tmp, sizeof(tmp), 0644);
    if (!out) { fclose(in); return; }
    char buf[1024];
    size_t r;
    while ((r = fread(buf, 1, sizeof(buf), in)) > 0) fwrite(buf, 1, r, out);
    fclose(in);
    if (close_and_rename_tmp(out, tmp, "/etc/resolv.conf"))
        unlink(DNS_BAK_PATH);
}

static void get_opt114_url(const char *iface, char *out, size_t cap) {
    out[0] = 0;
    if (!iface || !iface[0]) return;
    char buf[4096];
    char *const argv[] = { "dhcpcd", "-U", (char *)iface, NULL };
    if (run_argv(argv, buf, sizeof(buf), 1200) != 0) return;
    char *p = strstr(buf, "captive_portal_uri='");
    if (!p) p = strstr(buf, "captive_portal_uri=");
    if (!p) return;
    p = strchr(p, '=');
    if (!p) return;
    p++;
    if (*p == '\'') p++;
    size_t o = 0;
    while (*p && *p != '\'' && *p != '\n' && *p != '\r' && o + 1 < cap)
        out[o++] = *p++;
    out[o] = 0;
}

static bool has_ipv6_default_route(const char *iface) {
    FILE *f = fopen("/proc/net/ipv6_route", "r");
    if (!f) return false;
    char line[384];
    bool found = false;
    while (fgets(line, sizeof(line), f)) {
        char dst[40], dev[64];
        unsigned int pfx = 0, flags = 0;
        if (sscanf(line, "%39s %x %*s %*x %*s %*x %*x %*x %x %63s", dst, &pfx, &flags, dev) == 4) {
            if (pfx == 0 && (flags & 1U) && (!iface || !iface[0] || strcmp(dev, iface) == 0)) {
                found = true;
                break;
            }
        }
    }
    fclose(f);
    return found;
}

/* Single HTTP/1.0 no-redirect captive portal probe using pure POSIX TCP.
 * Executed in a short-lived child so blocked DNS (getaddrinfo) has a hard deadline
 * and can be cancelled immediately if the parent pipe closes. */
static int http_probe_host_sync(const char *host, const char *path, char *redir_url, size_t rcap) {
    redir_url[0] = 0;
    /* Reload /etc/resolv.conf after AP switches so glibc never caches stale DNS. */
    res_init();
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "80", &hints, &res) != 0 || !res) return -1;

    int fd = -1;
    for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int cr = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (cr < 0 && errno != EINPROGRESS) {
            close(fd);
            fd = -1;
            continue;
        }
        struct pollfd pfd = { .fd = fd, .events = POLLOUT };
        if (poll(&pfd, 1, 1200) <= 0) {
            close(fd);
            fd = -1;
            continue;
        }
        int so_err = 0;
        socklen_t slen = sizeof(so_err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) < 0 || so_err != 0) {
            close(fd);
            fd = -1;
            continue;
        }
        break;
    }
    freeaddrinfo(res);
    if (fd < 0) return -1;

    char req[512];
    int rn = snprintf(req, sizeof(req),
                      "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: fioren-wifictl\r\nConnection: close\r\n\r\n",
                      path, host);
    if (send(fd, req, (size_t)rn, MSG_NOSIGNAL) < 0) {
        close(fd);
        return -1;
    }

    char resp[4096];
    size_t got = 0;
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    while (got + 1 < sizeof(resp)) {
        if (poll(&pfd, 1, 1200) <= 0) break;
        ssize_t r = recv(fd, resp + got, sizeof(resp) - 1 - got, 0);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);
    resp[got] = 0;
    if (got < 12) return -1;

    int code = 0;
    sscanf(resp, "HTTP/%*d.%*d %d", &code);
    if (code == 204) return 0; /* online */
    if (code >= 300 && code < 400) {
        char *hdr = resp;
        while ((hdr = strchr(hdr, '\n'))) {
            hdr++;
            if (strncasecmp(hdr, "Location:", 9) == 0) {
                char *v = hdr + 9;
                while (*v == ' ' || *v == '\t') v++;
                char *e = v;
                while (*e && *e != '\r' && *e != '\n') e++;
                char raw_loc[256];
                size_t len = (size_t)(e - v);
                if (len >= sizeof(raw_loc)) len = sizeof(raw_loc) - 1;
                memcpy(raw_loc, v, len);
                raw_loc[len] = 0;
                sanitize_portal_url(raw_loc, redir_url, rcap);
                break;
            }
        }
        return 1; /* portal */
    }
    if (code == 200) {
        if (strstr(resp, "NetworkManager is online") || strstr(resp, "\r\n\r\nSuccess") ||
            strstr(resp, "\r\n\r\nsuccess"))
            return 0;
        char *lc = strdup(resp);
        if (lc) {
            for (char *p = lc; *p; p++) *p = (char)tolower((unsigned char)*p);
            bool looks_portal = (strstr(lc, "http-equiv=\"refresh\"") ||
                                 strstr(lc, "http-equiv='refresh'") ||
                                 strstr(lc, "location.href") ||
                                 strstr(lc, "window.location") ||
                                 strstr(lc, "<form"));
            free(lc);
            if (looks_portal) {
                snprintf(redir_url, rcap, "http://%s%s", host, path);
                return 1;
            }
        }
        return 0;
    }
    return -1;
}

typedef struct {
    int rc;
    char url[256];
} ProbeWire;

static int http_probe_host(const char *host, const char *path, char *redir_url,
                           size_t rcap, int timeout_ms, bool *timed_out) {
    redir_url[0] = 0;
    if (timed_out) *timed_out = false;
    if (caller_pipe_closed()) return -1;

    int pf[2];
    if (pipe2(pf, O_CLOEXEC) < 0) return -1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pf[0]);
        close(pf[1]);
        return -1;
    }
    if (pid == 0) {
        close(pf[0]);
        signal(SIGINT, SIG_DFL);
        signal(SIGTERM, SIG_DFL);
        ProbeWire pw;
        memset(&pw, 0, sizeof(pw));
        pw.rc = http_probe_host_sync(host, path, pw.url, sizeof(pw.url));
        ssize_t wr = write(pf[1], &pw, sizeof(pw));
        (void)wr;
        close(pf[1]);
        _exit(0);
    }
    close(pf[1]);

    ProbeWire pw;
    memset(&pw, 0, sizeof(pw));
    pw.rc = -1;
    size_t got = 0;
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    bool killed = false;

    while (got < sizeof(pw)) {
        if (caller_pipe_closed()) {
            kill(pid, SIGKILL);
            killed = true;
            break;
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long el = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        int rem = timeout_ms - (int)el;
        if (rem <= 0) {
            kill(pid, SIGKILL);
            killed = true;
            if (timed_out) *timed_out = true;
            break;
        }
        int step = rem > 150 ? 150 : rem;
        struct pollfd pfd = { .fd = pf[0], .events = POLLIN };
        int pr = poll(&pfd, 1, step);
        if (pr < 0) {
            if (errno == EINTR) continue;
            kill(pid, SIGKILL);
            killed = true;
            break;
        }
        if (pr == 0) continue;
        ssize_t r = read(pf[0], ((char *)&pw) + got, sizeof(pw) - got);
        if (r > 0) got += (size_t)r;
        else if (r == 0) break;
        else if (errno != EINTR && errno != EAGAIN) break;
    }
    close(pf[0]);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (killed || got != sizeof(pw)) return -1;
    snprintf(redir_url, rcap, "%s", pw.url);
    return pw.rc;
}

static void do_probe_internal(const char *iface, const char *active_ssid, RuntimeState *rs) {
    if (active_ssid && active_ssid[0])
        snprintf(rs->last_ssid, sizeof(rs->last_ssid), "%.64s", active_ssid);

    char opt114[256] = "";
    get_opt114_url(iface, opt114, sizeof(opt114));

    char ip4[32] = "", mac[32] = "", gw[32] = "";
    get_iface_ip_mac(iface, ip4, sizeof(ip4), mac, sizeof(mac));
    get_default_gw(iface, gw, sizeof(gw));
    bool has_route = (gw[0] != 0) || has_ipv6_default_route(iface);

    int rc = -1;
    char url[256] = "";
    if ((ip4[0] || has_route) && !caller_pipe_closed()) {
        bool to1 = false, to2 = false;
        rc = http_probe_host("connectivitycheck.gstatic.com", "/generate_204", url, sizeof(url), 2500, &to1);
        if (rc < 0 && !caller_pipe_closed())
            rc = http_probe_host("nmcheck.gnome.org", "/check_network_status.txt", url, sizeof(url), to1 ? 1500 : 2200, &to2);
        /* Skip third host if both earlier probes hit hard timeout (DNS/WAN blackholed). */
        if (rc < 0 && !(to1 && to2) && !caller_pipe_closed())
            rc = http_probe_host("detectportal.firefox.com", "/success.txt", url, sizeof(url), 2000, NULL);
    }

    if (caller_pipe_closed()) return;

    if (rc == 0) {
        snprintf(rs->portal_state, sizeof(rs->portal_state), "online");
        rs->portal_url[0] = 0;
        if (rs->dns_bypass) {
            rs->dns_bypass = 0;
            if (rs->custom_dns[0]) write_resolv_dns(rs->custom_dns);
            else restore_resolv();
        }
    } else if (rc == 1) {
        char clean_opt114[256] = "";
        sanitize_portal_url(opt114, clean_opt114, sizeof(clean_opt114));
        snprintf(rs->portal_state, sizeof(rs->portal_state), "portal");
        if (clean_opt114[0]) snprintf(rs->portal_url, sizeof(rs->portal_url), "%.255s", clean_opt114);
        else if (url[0]) snprintf(rs->portal_url, sizeof(rs->portal_url), "%.255s", url);
        else snprintf(rs->portal_url, sizeof(rs->portal_url), "http://neverssl.com");

        /* Suspend custom DNS temporarily so captive portal hostnames resolve via gateway. */
        if (!rs->dns_bypass && gw[0] && active_ssid && active_ssid[0]) {
            meta_load();
            NetMeta *m = meta_find(active_ssid, false);
            if (m && m->dns[0]) {
                backup_resolv_once();
                snprintf(rs->custom_dns, sizeof(rs->custom_dns), "%.95s", m->dns);
                write_resolv_dns(gw);
                rs->dns_bypass = 1;
            }
        }
    } else if (opt114[0]) {
        char clean_opt114[256] = "";
        sanitize_portal_url(opt114, clean_opt114, sizeof(clean_opt114));
        snprintf(rs->portal_state, sizeof(rs->portal_state), "portal");
        snprintf(rs->portal_url, sizeof(rs->portal_url), "%.255s",
                 clean_opt114[0] ? clean_opt114 : "http://neverssl.com");
    } else {
        snprintf(rs->portal_state, sizeof(rs->portal_state), "no_internet");
        rs->portal_url[0] = 0;
    }
    rt_save(rs);
}

static void parse_wpa_kv(const char *buf, const char *key, char *out, size_t cap) {
    out[0] = 0;
    size_t klen = strlen(key);
    const char *p = buf;
    while (*p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            const char *v = p + klen + 1;
            const char *e = strchr(v, '\n');
            size_t len = e ? (size_t)(e - v) : strlen(v);
            if (len >= cap) len = cap - 1;
            memcpy(out, v, len);
            out[len] = 0;
            clean_field(out);
            return;
        }
        const char *nl = strchr(p, '\n');
        if (!nl) break;
        p = nl + 1;
    }
}

static const char *sec_from_flags(const char *flags) {
    if (strstr(flags, "EAP")) return "802.1X";
    bool sae = (strstr(flags, "SAE") != NULL);
    bool psk = (strstr(flags, "PSK") != NULL);
    if (sae && psk) return "WPA2/3";
    if (sae) return "WPA3";
    if (psk) return "WPA2";
    if (strstr(flags, "OWE")) return "OWE";
    if (strstr(flags, "WEP")) return "WEP";
    return "Open";
}

static const char *sec_from_key_mgmt(const char *km) {
    if (strstr(km, "EAP") && !strstr(km, "PSK") && !strstr(km, "SAE")) return "802.1X";
    if (strstr(km, "SAE") && strstr(km, "PSK")) return "WPA2/3";
    if (strstr(km, "SAE")) return "WPA3";
    if (strstr(km, "PSK")) return "WPA2";
    if (strstr(km, "OWE")) return "OWE";
    if (strstr(km, "NONE")) return "Open";
    if (strstr(km, "EAP")) return "802.1X";
    return "WPA2";
}

static const char *sec_from_saved(const char *km, const char *eap) {
    if (eap && eap[0] && strcasecmp(eap, "FAIL") != 0 && strcasecmp(eap, "NONE") != 0)
        return "802.1X";
    return sec_from_key_mgmt(km);
}

static int find_saved_id(WpaCtrl *wc, const char *ssid) {
    char rep[16384];
    if (wpa_req(wc, "LIST_NETWORKS", rep, sizeof(rep), 2000) != 0) return -1;
    char *line = rep;
    bool first = true;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!first && *line) {
            char *t1 = strchr(line, '\t');
            if (t1) {
                *t1++ = 0;
                char *t2 = strchr(t1, '\t');
                if (t2) *t2 = 0;
                char dec[128];
                unescape_wpa(t1, dec, sizeof(dec));
                if (strcmp(dec, ssid) == 0) return atoi(line);
            }
        }
        first = false;
        if (!nl) break;
        line = nl + 1;
    }
    return -1;
}

static void wpa_get_unquoted(WpaCtrl *wc, int id, const char *field, char *out, size_t cap) {
    out[0] = 0;
    char cmd[128], rep[512];
    snprintf(cmd, sizeof(cmd), "GET_NETWORK %d %s", id, field);
    if (wpa_req(wc, cmd, rep, sizeof(rep), 1200) != 0) return;
    if (strncmp(rep, "FAIL", 4) == 0) return;
    size_t n = strlen(rep);
    while (n > 0 && (rep[n - 1] == '\n' || rep[n - 1] == '\r')) rep[--n] = 0;
    if (n >= 2 && rep[0] == '"' && rep[n - 1] == '"') {
        rep[n - 1] = 0;
        unescape_wpa(rep + 1, out, cap);
    } else {
        snprintf(out, cap, "%s", rep);
    }
    clean_field(out);
}

static int cmd_detect(void) {
    char wif[32], eif[32], lbl[192], eip[32], emac[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    detect_wifi_label(wif, lbl, sizeof(lbl));
    get_iface_ip_mac(eif, eip, sizeof(eip), emac, sizeof(emac));
    WpaCtrl wc;
    bool wpa_ok = wpa_open(&wc, wif);
    if (wpa_ok) wpa_close(&wc);
    printf("iface=%s\nlabel=%s\nrfkill=%s\neth_iface=%s\neth_up=%d\neth_ip=%s\nwpa_ok=%d\n",
           wif, lbl, detect_rfkill(wif), eif, eup ? 1 : 0, eip, wpa_ok ? 1 : 0);
    return 0;
}

static int cmd_status(void) {
    char wif[32], eif[32], lbl[192], eip[32], emac[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    detect_wifi_label(wif, lbl, sizeof(lbl));
    get_iface_ip_mac(eif, eip, sizeof(eip), emac, sizeof(emac));
    const char *rf = detect_rfkill(wif);

    char ip4[32] = "", mac[32] = "", gw[32] = "", dns[128] = "", opt114[256] = "";
    char state[32] = "DISCONNECTED", ssid[128] = "", bssid[32] = "", km[64] = "", net_id[16] = "";
    int freq = 0, rssi = 0, mbps = 0;
    char gen[24] = "", width[24] = "";

    WpaCtrl wc;
    bool wpa_ok = wpa_open(&wc, wif);
    if (wpa_ok) {
        char rep[4096];
        if (wpa_req(&wc, "STATUS", rep, sizeof(rep), 1500) == 0) {
            parse_wpa_kv(rep, "wpa_state", state, sizeof(state));
            char raw_ssid[128];
            parse_wpa_kv(rep, "ssid", raw_ssid, sizeof(raw_ssid));
            unescape_wpa(raw_ssid, ssid, sizeof(ssid));
            parse_wpa_kv(rep, "bssid", bssid, sizeof(bssid));
            parse_wpa_kv(rep, "key_mgmt", km, sizeof(km));
            parse_wpa_kv(rep, "id", net_id, sizeof(net_id));
            char fq[16];
            parse_wpa_kv(rep, "freq", fq, sizeof(fq));
            freq = atoi(fq);
        }
        wpa_close(&wc);
    }

    get_iface_ip_mac(wif, ip4, sizeof(ip4), mac, sizeof(mac));
    get_default_gw(wif, gw, sizeof(gw));
    get_dns_list(dns, sizeof(dns));
    if (strcmp(state, "COMPLETED") == 0) {
        get_iw_link_info(wif, &mbps, gen, sizeof(gen), width, sizeof(width), &rssi, &freq);
        get_opt114_url(wif, opt114, sizeof(opt114));
    }

    meta_load();
    NetMeta *m = ssid[0] ? meta_find(ssid, false) : NULL;
    RuntimeState rs;
    rt_load(&rs);
    bool rs_dirty = false;
    if (strcmp(state, "COMPLETED") != 0 || !ssid[0]) {
        /* Clear stale portal_state & dns_bypass once disconnected so reconnects/resume stay clean. */
        if (rs.dns_bypass) {
            int lfd = acquire_op_lock(300);
            if (lfd >= 0) {
                restore_resolv();
                rs.dns_bypass = 0;
                rs.custom_dns[0] = 0;
                rs_dirty = true;
                release_op_lock(lfd);
            }
        }
        if (strcmp(rs.portal_state, "unknown") != 0 || rs.portal_url[0] || rs.last_ssid[0]) {
            snprintf(rs.portal_state, sizeof(rs.portal_state), "unknown");
            rs.portal_url[0] = 0;
            rs.last_ssid[0] = 0;
            rs_dirty = true;
        }
    } else {
        /* Reset cached portal/error/dns_bypass state whenever the active SSID changed externally (e.g. wifi-tui, roam, or resume). */
        if (strcmp(rs.last_ssid, ssid) != 0) {
            if (rs.dns_bypass) {
                int lfd = acquire_op_lock(300);
                if (lfd >= 0) {
                    restore_resolv();
                    rs.dns_bypass = 0;
                    rs.custom_dns[0] = 0;
                    release_op_lock(lfd);
                }
            }
            snprintf(rs.last_ssid, sizeof(rs.last_ssid), "%.64s", ssid);
            snprintf(rs.portal_state, sizeof(rs.portal_state), "unknown");
            rs.portal_url[0] = 0;
            snprintf(rs.last_err, sizeof(rs.last_err), "none");
            rs.last_err_detail[0] = 0;
            rs_dirty = true;
        } else if (strcmp(rs.last_err, "none") != 0 &&
                   (!strcmp(rs.last_err, "timeout") || !strcmp(rs.last_err, "assoc_reject") ||
                    !strcmp(rs.last_err, "not_found") || !strcmp(rs.last_err, "wpa_err") ||
                    !strcmp(rs.last_err, "dhcp_timeout"))) {
            snprintf(rs.last_err, sizeof(rs.last_err), "none");
            rs.last_err_detail[0] = 0;
            rs_dirty = true;
        }
    }
    if (rs_dirty) rt_save(&rs);

    int ch = freq_to_ch(freq);
    const char *band = band_bit_str(freq_to_band_bit(freq));
    const char *sec = sec_from_key_mgmt(km);

    printf("iface=%s\nlabel=%s\nrfkill=%s\nwpa_ok=%d\n"
           "eth_iface=%s\neth_up=%d\neth_ip=%s\n"
           "state=%s\nssid=%s\nbssid=%s\nfreq=%d\nchannel=%d\nband=%s\nwidth=%s\n"
           "rssi=%d\nlink_mbps=%d\nwifi_gen=%s\nsecurity=%s\n"
           "ip4=%s\ngw=%s\ndns=%s\nmac=%s\nmac_mode=%s\nnet_id=%s\n"
           "portal_state=%s\nportal_url=%s\nopt114_url=%s\n"
           "last_err=%s\nlast_err_detail=%s\n",
           wif, lbl, rf, wpa_ok ? 1 : 0,
           eif, eup ? 1 : 0, eip,
           state, ssid, bssid, freq, ch, band, width,
           rssi, mbps, gen, sec,
           ip4, gw, dns, mac, m ? m->mac_mode : "rand", net_id,
           rs.portal_state, rs.portal_url, opt114,
           rs.last_err, rs.last_err_detail);
    return 0;
}

typedef struct {
    char ssid[65];
    char bssid[24];
    int freq;
    int rssi;
    int bands;
    char sec[16];
    int saved_id;
    int connected;
    int autoconnect;
} ScanEntry;

static int cmp_scan(const void *a, const void *b) {
    const ScanEntry *x = (const ScanEntry *)a;
    const ScanEntry *y = (const ScanEntry *)b;
    if (x->connected != y->connected) return y->connected - x->connected;
    if ((x->saved_id >= 0) != (y->saved_id >= 0)) return (y->saved_id >= 0) - (x->saved_id >= 0);
    return y->rssi - x->rssi;
}

static int cmd_scan(void) {
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }
    char rep[256] = "";
    int rc = wpa_req(&wc, "SCAN", rep, sizeof(rep), 1500);
    wpa_close(&wc);
    if (rc != 0) {
        printf("ERR\tscan_failed\twpa_supplicant timeout\n");
        return 1;
    }
    if (strstr(rep, "FAIL-BUSY")) {
        /* A scan is already running; report OK so callers read fresh results instead of erroring. */
        printf("OK\tbusy\n");
        return 0;
    }
    if (!wpa_ok_reply(rep)) {
        clean_field(rep);
        printf("ERR\tscan_failed\t%s\n", rep[0] ? rep : "scan rejected");
        return 1;
    }
    printf("OK\n");
    return 0;
}

static int cmd_list(void) {
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }
    meta_load();

    char cur_ssid[128] = "", st[32] = "";
    char srep[4096];
    if (wpa_req(&wc, "STATUS", srep, sizeof(srep), 1500) == 0) {
        parse_wpa_kv(srep, "wpa_state", st, sizeof(st));
        if (strcmp(st, "COMPLETED") == 0) {
            char raw[128];
            parse_wpa_kv(srep, "ssid", raw, sizeof(raw));
            unescape_wpa(raw, cur_ssid, sizeof(cur_ssid));
        }
    }

    typedef struct {
        int id;
        char ssid[65];
        char flags[64];
        int disabled;
    } SavedRow;
    SavedRow saved[MAX_SAVED];
    int nsaved = 0;

    char lrep[16384];
    if (wpa_req(&wc, "LIST_NETWORKS", lrep, sizeof(lrep), 2000) == 0) {
        char *line = lrep;
        bool first = true;
        while (*line && nsaved < MAX_SAVED) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (!first && *line) {
                char *t1 = strchr(line, '\t');
                if (t1) {
                    *t1++ = 0;
                    char *t2 = strchr(t1, '\t');
                    if (t2) {
                        *t2++ = 0;
                        /* LIST_NETWORKS format: <id>\t<ssid>\t<bssid>\t<flags> (3 tabs, 4 columns). */
                        char *t3 = strchr(t2, '\t');
                        SavedRow *sr = &saved[nsaved++];
                        memset(sr, 0, sizeof(*sr));
                        sr->id = atoi(line);
                        unescape_wpa(t1, sr->ssid, sizeof(sr->ssid));
                        if (t3) {
                            snprintf(sr->flags, sizeof(sr->flags), "%.63s", t3 + 1);
                            if (strstr(sr->flags, "DISABLED")) sr->disabled = 1;
                        }
                    }
                }
            }
            first = false;
            if (!nl) break;
            line = nl + 1;
        }
    }

    ScanEntry ents[MAX_NETS];
    int nent = 0;
    char rrep[65535];
    if (wpa_req(&wc, "SCAN_RESULTS", rrep, sizeof(rrep), 2500) == 0) {
        char *line = rrep;
        bool first = true;
        while (*line) {
            char *nl = strchr(line, '\n');
            if (nl) *nl = 0;
            if (!first && *line) {
                char *cols[5] = {0};
                cols[0] = line;
                int ci = 1;
                for (char *p = line; *p && ci < 5; p++) {
                    if (*p == '\t') { *p = 0; cols[ci++] = p + 1; }
                }
                if (ci == 5) {
                    char ssid[65];
                    unescape_wpa(cols[4], ssid, sizeof(ssid));
                    if (ssid[0]) {
                        int freq = atoi(cols[1]);
                        int rssi = atoi(cols[2]);
                        int bbit = freq_to_band_bit(freq);
                        const char *sec = sec_from_flags(cols[3]);

                        int idx = -1;
                        for (int i = 0; i < nent; i++) {
                            if (strcmp(ents[i].ssid, ssid) == 0) { idx = i; break; }
                        }
                        if (idx < 0) {
                            if (nent >= MAX_NETS) goto next_line;
                            idx = nent++;
                            memset(&ents[idx], 0, sizeof(ents[idx]));
                            snprintf(ents[idx].ssid, sizeof(ents[idx].ssid), "%s", ssid);
                            snprintf(ents[idx].bssid, sizeof(ents[idx].bssid), "%.23s", cols[0]);
                            ents[idx].freq = freq;
                            ents[idx].rssi = rssi;
                            ents[idx].bands = bbit;
                            snprintf(ents[idx].sec, sizeof(ents[idx].sec), "%s", sec);
                            ents[idx].saved_id = -1;
                            ents[idx].autoconnect = 1;
                            if (cur_ssid[0] && strcmp(cur_ssid, ssid) == 0) ents[idx].connected = 1;
                            for (int j = 0; j < nsaved; j++) {
                                if (strcmp(saved[j].ssid, ssid) == 0) {
                                    ents[idx].saved_id = saved[j].id;
                                    break;
                                }
                            }
                            NetMeta *m = meta_find(ssid, false);
                            if (m) ents[idx].autoconnect = m->autoconnect;
                        } else {
                            ents[idx].bands |= bbit;
                            if (rssi > ents[idx].rssi) {
                                ents[idx].rssi = rssi;
                                ents[idx].freq = freq;
                                snprintf(ents[idx].bssid, sizeof(ents[idx].bssid), "%.23s", cols[0]);
                                snprintf(ents[idx].sec, sizeof(ents[idx].sec), "%s", sec);
                            }
                        }
                    }
                }
            }
        next_line:
            first = false;
            if (!nl) break;
            line = nl + 1;
        }
    }

    qsort(ents, (size_t)nent, sizeof(ents[0]), cmp_scan);
    for (int i = 0; i < nent; i++) {
        ScanEntry *e = &ents[i];
        printf("NET\t%s\t%s\t%d\t%d\t%d\t%s\t%s\t%d\t%d\t%d\n",
               e->ssid, e->bssid, e->rssi, e->freq, freq_to_ch(e->freq),
               band_bit_str(e->bands), e->sec, e->saved_id, e->connected, e->autoconnect);
    }

    for (int i = 0; i < nsaved; i++) {
        SavedRow *sr = &saved[i];
        char km[64], eap[32], ph2[48], ident[96], anon[96], dom[96], ca[256], scan_s[16];
        wpa_get_unquoted(&wc, sr->id, "key_mgmt", km, sizeof(km));
        wpa_get_unquoted(&wc, sr->id, "eap", eap, sizeof(eap));
        wpa_get_unquoted(&wc, sr->id, "phase2", ph2, sizeof(ph2));
        wpa_get_unquoted(&wc, sr->id, "identity", ident, sizeof(ident));
        wpa_get_unquoted(&wc, sr->id, "anonymous_identity", anon, sizeof(anon));
        wpa_get_unquoted(&wc, sr->id, "domain_suffix_match", dom, sizeof(dom));
        wpa_get_unquoted(&wc, sr->id, "ca_cert", ca, sizeof(ca));
        wpa_get_unquoted(&wc, sr->id, "scan_ssid", scan_s, sizeof(scan_s));
        NetMeta *m = meta_find(sr->ssid, false);
        int hidden = (scan_s[0] == '1') || (m && m->hidden);
        printf("SAVED\t%d\t%s\t%s\t%d\t%d\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n",
               sr->id, sr->ssid, sec_from_saved(km, eap), sr->disabled,
               m ? m->autoconnect : (sr->disabled ? 0 : 1),
               m ? m->mac_mode : "rand",
               m ? m->ip_mode : "dhcp",
               m ? m->ip4 : "",
               m ? m->gw : "",
               m ? m->dns : "",
               m ? m->band_pref : "auto",
               hidden ? "1" : "0",
               eap, ph2, ident, anon, dom,
               m ? m->ca_mode : (ca[0] ? "file" : "system"),
               m ? m->ca_path : ca);
    }

    wpa_close(&wc);
    return 0;
}

typedef struct {
    char ssid[65];
    int id;
    char sec[16];
    char psk[128];
    int hidden;
    int autoconnect;
    char eap[16];
    char phase2[16];
    char identity[128];
    char password[128];
    char anon_id[128];
    char domain_match[128];
    char ca_mode[16];
    char ca_path[256];
    int use_nthash;
    char mac_mode[12];
    char band_pref[12];
    char ip_mode[12];
    char ip4[32];
    char gw[32];
    char dns[96];
    char subject[160];
    bool has_hidden;
    bool has_autoconnect;
    bool has_eap;
    bool has_phase2;
    bool has_ca_mode;
    bool has_mac_mode;
    bool has_band_pref;
    bool has_ip_mode;
} KvReq;

static void read_stdin_kv(KvReq *q) {
    memset(q, 0, sizeof(*q));
    q->id = -1;
    q->autoconnect = 1;
    q->use_nthash = 1;
    snprintf(q->sec, sizeof(q->sec), "wpa2");
    snprintf(q->eap, sizeof(q->eap), "PEAP");
    snprintf(q->phase2, sizeof(q->phase2), "MSCHAPV2");
    snprintf(q->ca_mode, sizeof(q->ca_mode), "system");
    snprintf(q->mac_mode, sizeof(q->mac_mode), "rand");
    snprintf(q->band_pref, sizeof(q->band_pref), "auto");
    snprintf(q->ip_mode, sizeof(q->ip_mode), "dhcp");

    char line[512];
    while (fgets(line, sizeof(line), stdin)) {
        size_t n = strlen(line);
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(line, "ssid")) snprintf(q->ssid, sizeof(q->ssid), "%.64s", eq);
        else if (!strcmp(line, "id")) q->id = atoi(eq);
        else if (!strcmp(line, "sec")) snprintf(q->sec, sizeof(q->sec), "%.15s", eq);
        else if (!strcmp(line, "psk")) snprintf(q->psk, sizeof(q->psk), "%.127s", eq);
        else if (!strcmp(line, "hidden")) { q->hidden = atoi(eq); q->has_hidden = true; }
        else if (!strcmp(line, "autoconnect")) { q->autoconnect = atoi(eq); q->has_autoconnect = true; }
        else if (!strcmp(line, "eap")) { snprintf(q->eap, sizeof(q->eap), "%.15s", eq); q->has_eap = true; }
        else if (!strcmp(line, "phase2")) { snprintf(q->phase2, sizeof(q->phase2), "%.15s", eq); q->has_phase2 = true; }
        else if (!strcmp(line, "identity")) snprintf(q->identity, sizeof(q->identity), "%.127s", eq);
        else if (!strcmp(line, "password")) snprintf(q->password, sizeof(q->password), "%.127s", eq);
        else if (!strcmp(line, "anon_id")) snprintf(q->anon_id, sizeof(q->anon_id), "%.127s", eq);
        else if (!strcmp(line, "domain_match")) snprintf(q->domain_match, sizeof(q->domain_match), "%.127s", eq);
        else if (!strcmp(line, "ca_mode")) { snprintf(q->ca_mode, sizeof(q->ca_mode), "%.15s", eq); q->has_ca_mode = true; }
        else if (!strcmp(line, "ca_path")) snprintf(q->ca_path, sizeof(q->ca_path), "%.255s", eq);
        else if (!strcmp(line, "use_nthash")) q->use_nthash = atoi(eq);
        else if (!strcmp(line, "mac_mode")) { snprintf(q->mac_mode, sizeof(q->mac_mode), "%.11s", eq); q->has_mac_mode = true; }
        else if (!strcmp(line, "band_pref")) { snprintf(q->band_pref, sizeof(q->band_pref), "%.11s", eq); q->has_band_pref = true; }
        else if (!strcmp(line, "ip_mode")) { snprintf(q->ip_mode, sizeof(q->ip_mode), "%.11s", eq); q->has_ip_mode = true; }
        else if (!strcmp(line, "ip4")) snprintf(q->ip4, sizeof(q->ip4), "%.31s", eq);
        else if (!strcmp(line, "gw")) snprintf(q->gw, sizeof(q->gw), "%.31s", eq);
        else if (!strcmp(line, "dns")) snprintf(q->dns, sizeof(q->dns), "%.95s", eq);
        else if (!strcmp(line, "subject")) snprintf(q->subject, sizeof(q->subject), "%.159s", eq);
    }
    wipe_secret(line, sizeof(line));
    clean_field(q->ssid);
    clean_field(q->sec);
    clean_field(q->eap);
    clean_field(q->phase2);
    clean_field(q->ca_mode);
    clean_field(q->ca_path);
    clean_field(q->mac_mode);
    clean_field(q->band_pref);
    clean_field(q->ip_mode);
    clean_field(q->ip4);
    clean_field(q->gw);
    clean_field(q->dns);
    clean_field(q->subject);
}

static bool wpa_set(WpaCtrl *wc, int id, const char *key, const char *val) {
    char cmd[640], rep[256];
    if (snprintf(cmd, sizeof(cmd), "SET_NETWORK %d %s %s", id, key, val) >= (int)sizeof(cmd)) {
        wipe_secret(cmd, sizeof(cmd));
        return false;
    }
    bool ok = (wpa_req(wc, cmd, rep, sizeof(rep), 1500) == 0 && wpa_ok_reply(rep));
    wipe_secret(cmd, sizeof(cmd));
    return ok;
}

static bool wpa_set_quoted(WpaCtrl *wc, int id, const char *key, const char *raw) {
    char esc[512], val[520];
    if (!sanitize_wpa_str(raw, esc, sizeof(esc))) {
        wipe_secret(esc, sizeof(esc));
        return false;
    }
    snprintf(val, sizeof(val), "\"%s\"", esc);
    bool ok = wpa_set(wc, id, key, val);
    wipe_secret(esc, sizeof(esc));
    wipe_secret(val, sizeof(val));
    return ok;
}

static void apply_band_pref(WpaCtrl *wc, int id, const char *bp) {
    if (!strcmp(bp, "5g")) {
        wpa_set(wc, id, "freq_list",
                "5180 5200 5220 5240 5260 5280 5300 5320 5500 5520 5540 5560 5580 5600 5620 5640 5660 5680 5700 5745 5765 5785 5805 5825");
    } else if (!strcmp(bp, "2g")) {
        wpa_set(wc, id, "freq_list",
                "2412 2417 2422 2427 2432 2437 2442 2447 2452 2457 2462 2467 2472");
    } else if (!strcmp(bp, "6g")) {
        wpa_set(wc, id, "freq_list",
                "5955 5975 5995 6015 6035 6055 6075 6095 6115 6135 6155 6175 6195 6215 6235 6255");
    } else {
        wpa_set(wc, id, "freq_list", "NULL");
    }
}

static void apply_ip_settings(const char *iface, const NetMeta *m) {
    if (!m || strcmp(m->ip_mode, "static") != 0 || !m->ip4[0]) {
        char *const argv[] = { "dhcpcd", "-n", (char *)iface, NULL };
        char out[256];
        run_argv(argv, out, sizeof(out), 3000);
        if (m && m->dns[0]) write_resolv_dns(m->dns);
        return;
    }
    if (!valid_ipv4_cidr(m->ip4)) return;
    char cidr[40];
    if (strchr(m->ip4, '/')) snprintf(cidr, sizeof(cidr), "%s", m->ip4);
    else snprintf(cidr, sizeof(cidr), "%s/24", m->ip4);
    char out[256];
    char *const a1[] = { "ip", "addr", "flush", "dev", (char *)iface, NULL };
    char *const a2[] = { "ip", "addr", "add", cidr, "dev", (char *)iface, NULL };
    run_argv(a1, out, sizeof(out), 1500);
    run_argv(a2, out, sizeof(out), 1500);
    if (m->gw[0] && valid_ipv4(m->gw)) {
        char *const a3[] = { "ip", "route", "replace", "default", "via", (char *)m->gw, "dev", (char *)iface, NULL };
        run_argv(a3, out, sizeof(out), 1500);
    }
    if (m->dns[0]) write_resolv_dns(m->dns);
}

static void extract_cert_subject(const char *ev, char *out, size_t cap) {
    out[0] = 0;
    const char *s = strstr(ev, "subject='");
    if (!s) return;
    s += 9;
    const char *cn = strstr(s, "CN=");
    if (cn) {
        s = cn + 3;
        size_t o = 0;
        while (*s && *s != '\'' && *s != '/' && *s != ',' && o + 1 < cap)
            out[o++] = *s++;
        out[o] = 0;
    } else {
        size_t o = 0;
        while (*s && *s != '\'' && o + 1 < cap)
            out[o++] = *s++;
        out[o] = 0;
    }
}

static void reenable_autoconnect_networks(WpaCtrl *wc, int active_id) {
    /* SELECT_NETWORK marks all other saved profiles disabled=1 in memory.
     * Re-enable profiles with autoconnect=1 (at lower priority than active_id)
     * before SAVE_CONFIG so automatic roaming / resume-reconnect stays intact. */
    char cmd[64], rep[256], lrep[16384];
    if (active_id >= 0) {
        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d priority 5", active_id);
        wpa_req(wc, cmd, rep, sizeof(rep), 1000);
    }
    if (wpa_req(wc, "LIST_NETWORKS", lrep, sizeof(lrep), 1500) != 0) return;
    meta_load();
    char *line = lrep;
    bool first = true;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = 0;
        if (!first && *line) {
            char *t1 = strchr(line, '\t');
            if (t1) {
                *t1++ = 0;
                char *t2 = strchr(t1, '\t');
                if (t2) *t2 = 0;
                int nid = atoi(line);
                if (nid != active_id) {
                    char ssid[65];
                    unescape_wpa(t1, ssid, sizeof(ssid));
                    NetMeta *m = ssid[0] ? meta_find(ssid, false) : NULL;
                    if (!m || m->autoconnect != 0) {
                        snprintf(cmd, sizeof(cmd), "SET_NETWORK %d priority 1", nid);
                        wpa_req(wc, cmd, rep, sizeof(rep), 800);
                        snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d", nid);
                        wpa_req(wc, cmd, rep, sizeof(rep), 800);
                    }
                }
            }
        }
        first = false;
        if (!nl) break;
        line = nl + 1;
    }
}

static void handle_connect_events(const char *ev, RuntimeState *rs, bool *connected, bool *failed) {
    if (!ev || !ev[0] || *connected || *failed) return;
    if (strstr(ev, "CTRL-EVENT-CONNECTED")) {
        *connected = true;
        return;
    }
    if (strstr(ev, "CTRL-EVENT-EAP-TLS-CERT-ERROR")) {
        char subj[160];
        extract_cert_subject(ev, subj, sizeof(subj));
        snprintf(rs->last_err, sizeof(rs->last_err), "cert_err");
        snprintf(rs->last_err_detail, sizeof(rs->last_err_detail), "%s", subj);
        rt_save(rs);
        printf("EVENT\tcert_err\t%s\n", subj);
        fflush(stdout);
        *failed = true;
    } else if (strstr(ev, "CTRL-EVENT-SSID-TEMP-DISABLED") && strstr(ev, "WRONG_KEY")) {
        snprintf(rs->last_err, sizeof(rs->last_err), "wrong_key");
        rs->last_err_detail[0] = 0;
        rt_save(rs);
        printf("EVENT\twrong_key\t\n");
        fflush(stdout);
        *failed = true;
    } else if (strstr(ev, "CTRL-EVENT-EAP-FAILURE")) {
        snprintf(rs->last_err, sizeof(rs->last_err), "eap_fail");
        rs->last_err_detail[0] = 0;
        rt_save(rs);
        printf("EVENT\teap_fail\t\n");
        fflush(stdout);
        *failed = true;
    } else if (strstr(ev, "CTRL-EVENT-PASSWORD-CHANGED")) {
        snprintf(rs->last_err, sizeof(rs->last_err), "pwd_expired");
        rt_save(rs);
    } else if (strstr(ev, "CTRL-EVENT-NETWORK-NOT-FOUND")) {
        snprintf(rs->last_err, sizeof(rs->last_err), "not_found");
        rt_save(rs);
        printf("EVENT\tnot_found\t\n");
        fflush(stdout);
        *failed = true;
    }
}

static int cmd_connect(void) {
    KvReq q;
    read_stdin_kv(&q);
    int lock_fd = acquire_op_lock(5000);
    if (lock_fd < 0) {
        wipe_secret(q.psk, sizeof(q.psk));
        wipe_secret(q.password, sizeof(q.password));
        printf("EVENT\twpa_busy\tAnother Wi-Fi action is in progress\n");
        fflush(stdout);
        return 1;
    }

    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 3)) {
        release_op_lock(lock_fd);
        wipe_secret(q.psk, sizeof(q.psk));
        wipe_secret(q.password, sizeof(q.password));
        printf("EVENT\t%s\t\n", diagnose_wifi_unavail(wif));
        fflush(stdout);
        return 1;
    }

    int id = q.id;
    if (id < 0 && q.ssid[0]) id = find_saved_id(&wc, q.ssid);

    bool is_new = (id < 0);
    if (is_new) {
        if (!q.ssid[0]) {
            wpa_close(&wc);
            release_op_lock(lock_fd);
            wipe_secret(q.psk, sizeof(q.psk));
            wipe_secret(q.password, sizeof(q.password));
            printf("EVENT\tinvalid_ssid\t\n");
            fflush(stdout);
            return 1;
        }
        char rep[128];
        if (wpa_req(&wc, "ADD_NETWORK", rep, sizeof(rep), 1500) != 0 || !isdigit((unsigned char)rep[0])) {
            wpa_close(&wc);
            release_op_lock(lock_fd);
            wipe_secret(q.psk, sizeof(q.psk));
            wipe_secret(q.password, sizeof(q.password));
            printf("EVENT\tadd_failed\t\n");
            fflush(stdout);
            return 1;
        }
        id = atoi(rep);
        char hx[132];
        hex_encode(q.ssid, hx, sizeof(hx));
        if (!wpa_set(&wc, id, "ssid", hx)) {
            char rm[64], rr[64];
            snprintf(rm, sizeof(rm), "REMOVE_NETWORK %d", id);
            wpa_req(&wc, rm, rr, sizeof(rr), 1000);
            wpa_close(&wc);
            release_op_lock(lock_fd);
            wipe_secret(q.psk, sizeof(q.psk));
            wipe_secret(q.password, sizeof(q.password));
            printf("EVENT\tinvalid_ssid\t\n");
            fflush(stdout);
            return 1;
        }
    }

    if (is_new || q.has_hidden) wpa_set(&wc, id, "scan_ssid", q.hidden ? "1" : "0");

    /* Apply credentials only when new or explicitly supplied on stdin (never clobber saved networks). */
    if (!strcasecmp(q.sec, "open")) {
        if (is_new) wpa_set(&wc, id, "key_mgmt", "NONE");
    } else if (!strcasecmp(q.sec, "owe")) {
        if (is_new) {
            wpa_set(&wc, id, "key_mgmt", "OWE");
            wpa_set(&wc, id, "ieee80211w", "2");
        }
    } else if (!strcasecmp(q.sec, "eap") || !strcasecmp(q.sec, "802.1X")) {
        bool eap_explicit = (q.identity[0] || q.password[0] || q.has_eap || q.has_phase2 ||
                             q.has_ca_mode || q.ca_path[0] || q.domain_match[0] || q.anon_id[0]);
        if (is_new || eap_explicit) {
            if (is_new) {
                wpa_set(&wc, id, "key_mgmt", "WPA-EAP WPA-EAP-SHA256");
                wpa_set(&wc, id, "ieee80211w", "1");
            }
            if ((is_new || q.has_eap) && valid_eap_method(q.eap))
                wpa_set(&wc, id, "eap", q.eap);
            if (q.identity[0]) wpa_set_quoted(&wc, id, "identity", q.identity);
            if (q.anon_id[0]) wpa_set_quoted(&wc, id, "anonymous_identity", q.anon_id);
            else if (is_new && strcasecmp(q.ssid, "eduroam") == 0 && strchr(q.identity, '@')) {
                char anon[140];
                snprintf(anon, sizeof(anon), "anonymous@%s", strchr(q.identity, '@') + 1);
                wpa_set_quoted(&wc, id, "anonymous_identity", anon);
            }
            if (is_new || q.has_eap || q.has_phase2) {
                if (!strcasecmp(q.eap, "PEAP")) {
                    if (!strcasecmp(q.phase2, "GTC")) wpa_set_quoted(&wc, id, "phase2", "auth=GTC");
                    else wpa_set_quoted(&wc, id, "phase2", "auth=MSCHAPV2");
                } else if (!strcasecmp(q.eap, "TTLS")) {
                    if (!strcasecmp(q.phase2, "PAP")) wpa_set_quoted(&wc, id, "phase2", "auth=PAP");
                    else if (!strcasecmp(q.phase2, "GTC")) wpa_set_quoted(&wc, id, "phase2", "auth=GTC");
                    else wpa_set_quoted(&wc, id, "phase2", "auth=MSCHAPV2");
                }
            }
            if (q.password[0]) {
                if (q.use_nthash && !strcasecmp(q.phase2, "MSCHAPV2")) {
                    char nth[33], pval[48];
                    nt_hash_hex(q.password, nth);
                    snprintf(pval, sizeof(pval), "hash:%s", nth);
                    wpa_set(&wc, id, "password", pval);
                    wipe_secret(nth, sizeof(nth));
                    wipe_secret(pval, sizeof(pval));
                } else {
                    wpa_set_quoted(&wc, id, "password", q.password);
                }
            }
            if (is_new || q.has_ca_mode || q.ca_path[0]) {
                char resolved_ca[256] = "";
                if (!strcasecmp(q.ca_mode, "system")) {
                    if (access(CA_BUNDLE, R_OK) == 0)
                        wpa_set_quoted(&wc, id, "ca_cert", CA_BUNDLE);
                } else if (!strcasecmp(q.ca_mode, "file") &&
                           valid_ca_cert_path(q.ca_path, resolved_ca, sizeof(resolved_ca))) {
                    wpa_set_quoted(&wc, id, "ca_cert", resolved_ca);
                } else if (!strcasecmp(q.ca_mode, "trust_any")) {
                    wpa_set(&wc, id, "ca_cert", "NULL");
                }
            }
            if (q.domain_match[0]) {
                wpa_set_quoted(&wc, id, "domain_suffix_match", q.domain_match);
            } else if (is_new && strcasecmp(q.ssid, "eduroam") == 0 && strchr(q.identity, '@')) {
                wpa_set_quoted(&wc, id, "domain_suffix_match", strchr(q.identity, '@') + 1);
            }
        }
    } else {
        if (q.psk[0]) {
            if (!strcasecmp(q.sec, "wpa3")) {
                wpa_set(&wc, id, "key_mgmt", "SAE");
                wpa_set(&wc, id, "ieee80211w", "2");
                wpa_set(&wc, id, "sae_pwe", "2");
            } else if (!strcasecmp(q.sec, "wpa2/3")) {
                if (!wpa_set(&wc, id, "key_mgmt", "WPA-PSK SAE"))
                    wpa_set(&wc, id, "key_mgmt", "WPA-PSK");
                wpa_set(&wc, id, "ieee80211w", "1");
                wpa_set(&wc, id, "sae_pwe", "2");
            } else {
                /* Default WPA2-Personal: avoid forcing SAE/PMF flags that trip legacy APs & phone hotspots. */
                wpa_set(&wc, id, "key_mgmt", "WPA-PSK");
                wpa_set(&wc, id, "ieee80211w", "0");
            }
            if (!wpa_set_quoted(&wc, id, "psk", q.psk)) {
                if (is_new) {
                    char rm[64], rr[64];
                    snprintf(rm, sizeof(rm), "REMOVE_NETWORK %d", id);
                    wpa_req(&wc, rm, rr, sizeof(rr), 1000);
                }
                wpa_close(&wc);
                release_op_lock(lock_fd);
                wipe_secret(q.psk, sizeof(q.psk));
                wipe_secret(q.password, sizeof(q.password));
                printf("EVENT\twrong_key\tInvalid passphrase\n");
                fflush(stdout);
                return 1;
            }
        } else if (is_new) {
            char rm[64], rr[64];
            snprintf(rm, sizeof(rm), "REMOVE_NETWORK %d", id);
            wpa_req(&wc, rm, rr, sizeof(rr), 1000);
            wpa_close(&wc);
            release_op_lock(lock_fd);
            wipe_secret(q.psk, sizeof(q.psk));
            wipe_secret(q.password, sizeof(q.password));
            printf("EVENT\twrong_key\tPassword required\n");
            fflush(stdout);
            return 1;
        }
    }

    if (is_new) {
        const char *mac_v = !strcmp(q.mac_mode, "perm") ? "0" : "2";
        if (!wpa_set(&wc, id, "mac_addr", mac_v) && strcmp(mac_v, "0") != 0)
            wpa_set(&wc, id, "mac_addr", "0");
        if (q.band_pref[0]) apply_band_pref(&wc, id, q.band_pref);
    }

    RuntimeState rs;
    rt_load(&rs);
    /* Clear stale hotel captive-portal DNS bypass when switching networks or reconnecting. */
    if (rs.dns_bypass && (!rs.last_ssid[0] || strcmp(rs.last_ssid, q.ssid) != 0)) {
        rs.dns_bypass = 0;
        rs.custom_dns[0] = 0;
        restore_resolv();
    }
    snprintf(rs.last_err, sizeof(rs.last_err), "none");
    rs.last_err_detail[0] = 0;
    snprintf(rs.portal_state, sizeof(rs.portal_state), "unknown");
    rs.portal_url[0] = 0;
    snprintf(rs.last_ssid, sizeof(rs.last_ssid), "%.64s", q.ssid);
    rt_save(&rs);

    bool created_meta = false;
    if (q.ssid[0]) {
        meta_load();
        created_meta = (meta_find(q.ssid, false) == NULL);
        NetMeta *m = meta_find(q.ssid, true);
        if (m) {
            if (is_new || q.has_hidden) m->hidden = q.hidden;
            if (is_new || q.has_autoconnect) m->autoconnect = q.autoconnect;
            if (is_new || q.has_mac_mode) snprintf(m->mac_mode, sizeof(m->mac_mode), "%s", q.mac_mode);
            if (is_new || q.has_band_pref) snprintf(m->band_pref, sizeof(m->band_pref), "%s", q.band_pref);
            if (is_new || q.has_ip_mode) snprintf(m->ip_mode, sizeof(m->ip_mode), "%s", q.ip_mode);
            if (q.ip4[0] && valid_ipv4_cidr(q.ip4)) snprintf(m->ip4, sizeof(m->ip4), "%s", q.ip4);
            if (q.gw[0] && valid_ipv4(q.gw)) snprintf(m->gw, sizeof(m->gw), "%s", q.gw);
            if (q.dns[0]) snprintf(m->dns, sizeof(m->dns), "%s", q.dns);
            if (is_new || q.has_ca_mode) snprintf(m->ca_mode, sizeof(m->ca_mode), "%s", q.ca_mode);
            char resolved_ca[256] = "";
            if (q.ca_path[0] && valid_ca_cert_path(q.ca_path, resolved_ca, sizeof(resolved_ca)))
                snprintf(m->ca_path, sizeof(m->ca_path), "%s", resolved_ca);
            meta_save();
        }
    }

    /* Snapshot previous lease so DHCP wait does not accept the old AP's IP/GW. */
    char old_ip[32] = "", old_gw[32] = "", old_mac[32] = "";
    get_iface_ip_mac(wif, old_ip, sizeof(old_ip), old_mac, sizeof(old_mac));
    get_default_gw(wif, old_gw, sizeof(old_gw));

    /* Attach before selecting and capture events emitted during command replies. */
    char rep[256] = "", ev_buf[8192] = "";
    wpa_req_ev(&wc, "ATTACH", rep, sizeof(rep), 1000, ev_buf, sizeof(ev_buf));
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "ENABLE_NETWORK %d", id);
    wpa_req_ev(&wc, cmd, rep, sizeof(rep), 1500, ev_buf, sizeof(ev_buf));
    snprintf(cmd, sizeof(cmd), "SELECT_NETWORK %d", id);
    if (wpa_req_ev(&wc, cmd, rep, sizeof(rep), 1500, ev_buf, sizeof(ev_buf)) != 0 || !wpa_ok_reply(rep)) {
        wpa_req(&wc, "DETACH", rep, sizeof(rep), 500);
        wpa_close(&wc);
        release_op_lock(lock_fd);
        wipe_secret(q.psk, sizeof(q.psk));
        wipe_secret(q.password, sizeof(q.password));
        printf("EVENT\tselect_failed\tFailed to select network\n");
        fflush(stdout);
        return 1;
    }

    printf("EVENT\tconnecting\t%s\n", q.ssid);
    fflush(stdout);

    bool connected = false;
    bool failed = false;
    int retries = 0;
    struct timespec t0, last_chk;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    last_chk = t0;

    handle_connect_events(ev_buf, &rs, &connected, &failed);
    ev_buf[0] = 0;

    while (!caller_pipe_closed() && !connected && !failed) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long el = (now.tv_sec - t0.tv_sec) * 1000L + (now.tv_nsec - t0.tv_nsec) / 1000000L;
        if (el >= 15000) break;

        long chk_el = (now.tv_sec - last_chk.tv_sec) * 1000L + (now.tv_nsec - last_chk.tv_nsec) / 1000000L;
        if (chk_el >= 600) {
            last_chk = now;
            char srep[4096], st[32], sid_s[16];
            ev_buf[0] = 0;
            if (wpa_req_ev(&wc, "STATUS", srep, sizeof(srep), 600, ev_buf, sizeof(ev_buf)) == 0) {
                parse_wpa_kv(srep, "wpa_state", st, sizeof(st));
                parse_wpa_kv(srep, "id", sid_s, sizeof(sid_s));
                if (!strcmp(st, "COMPLETED") && sid_s[0] && atoi(sid_s) == id) {
                    connected = true;
                    break;
                }
            }
            handle_connect_events(ev_buf, &rs, &connected, &failed);
            ev_buf[0] = 0;
            if (connected || failed) break;
        }

        struct pollfd pfd = { .fd = wc.fd, .events = POLLIN };
        int pr = poll(&pfd, 1, 200);
        if (pr < 0) {
            if (errno == EINTR) continue;
            snprintf(rs.last_err, sizeof(rs.last_err), "wpa_err");
            snprintf(rs.last_err_detail, sizeof(rs.last_err_detail), "Control socket poll error");
            rt_save(&rs);
            printf("EVENT\twpa_disconnected\tControl socket poll error\n");
            fflush(stdout);
            failed = true;
            break;
        }
        if (pr == 0) continue;
        if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
            snprintf(rs.last_err, sizeof(rs.last_err), "wpa_err");
            snprintf(rs.last_err_detail, sizeof(rs.last_err_detail), "wpa_supplicant disconnected");
            rt_save(&rs);
            printf("EVENT\twpa_disconnected\twpa_supplicant disconnected\n");
            fflush(stdout);
            failed = true;
            break;
        }

        char ev[2048];
        ssize_t r = recv(wc.fd, ev, sizeof(ev) - 1, 0);
        if (r <= 0) {
            if (r < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            snprintf(rs.last_err, sizeof(rs.last_err), "wpa_err");
            snprintf(rs.last_err_detail, sizeof(rs.last_err_detail), "Control socket closed");
            rt_save(&rs);
            printf("EVENT\twpa_disconnected\tControl socket closed\n");
            fflush(stdout);
            failed = true;
            break;
        }
        ev[r] = 0;

        if (strstr(ev, "CTRL-EVENT-ASSOC-REJECT")) {
            if (retries < 1) {
                retries++;
                snprintf(cmd, sizeof(cmd), "SELECT_NETWORK %d", id);
                /* Consume the OK reply and inspect any buffered failure/connect events immediately. */
                ev_buf[0] = 0;
                wpa_req_ev(&wc, cmd, rep, sizeof(rep), 1200, ev_buf, sizeof(ev_buf));
                handle_connect_events(ev_buf, &rs, &connected, &failed);
                ev_buf[0] = 0;
            } else {
                snprintf(rs.last_err, sizeof(rs.last_err), "assoc_reject");
                rt_save(&rs);
                printf("EVENT\tassoc_reject\t\n");
                fflush(stdout);
                failed = true;
            }
        } else {
            handle_connect_events(ev, &rs, &connected, &failed);
        }
    }

    /* Persist config only once connected (or for cert_err so user can trust-cert),
     * re-enabling other autoconnect profiles so SELECT_NETWORK doesn't leave them disabled=1.
     * Remove failed brand-new profiles with wrong_key so broken profiles don't pile up. */
    if (connected) {
        reenable_autoconnect_networks(&wc, id);
        wpa_req_ev(&wc, "SAVE_CONFIG", rep, sizeof(rep), 1500, ev_buf, sizeof(ev_buf));
    } else if (failed && strcmp(rs.last_err, "cert_err") == 0) {
        reenable_autoconnect_networks(&wc, -1);
        wpa_req_ev(&wc, "SAVE_CONFIG", rep, sizeof(rep), 1500, ev_buf, sizeof(ev_buf));
    } else {
        /* Always re-enable saved autoconnect networks after ANY failed/timed-out SELECT_NETWORK
         * so post-suspend / roaming auto-reconnect is never left disabled=1 in wpa_supplicant. */
        if (is_new && failed && strcmp(rs.last_err, "wrong_key") == 0) {
            snprintf(cmd, sizeof(cmd), "REMOVE_NETWORK %d", id);
            wpa_req_ev(&wc, cmd, rep, sizeof(rep), 1000, ev_buf, sizeof(ev_buf));
            if (created_meta && q.ssid[0]) {
                meta_load();
                for (int mi = 0; mi < g_nmeta; mi++) {
                    if (strcmp(g_meta[mi].ssid, q.ssid) == 0) { g_meta[mi].ssid[0] = 0; break; }
                }
                meta_save();
            }
        }
        reenable_autoconnect_networks(&wc, -1);
    }

    wpa_req(&wc, "DETACH", rep, sizeof(rep), 500);
    wpa_close(&wc);

    wipe_secret(q.psk, sizeof(q.psk));
    wipe_secret(q.password, sizeof(q.password));

    if (caller_pipe_closed()) {
        release_op_lock(lock_fd);
        return 1;
    }

    if (!connected && !failed) {
        snprintf(rs.last_err, sizeof(rs.last_err), "timeout");
        rt_save(&rs);
        printf("EVENT\ttimeout\t\n");
        fflush(stdout);
        release_op_lock(lock_fd);
        return 1;
    }
    if (failed) {
        release_op_lock(lock_fd);
        return 1;
    }

    printf("EVENT\tconnected\t%s\n", q.ssid);
    fflush(stdout);

    meta_load();
    NetMeta *m = q.ssid[0] ? meta_find(q.ssid, false) : NULL;
    bool is_static = (m && strcmp(m->ip_mode, "static") == 0 && m->ip4[0] != 0);
    if (is_static) apply_ip_settings(wif, m);

    /* Let dhcpcd finish its own carrier-up lease acquisition first before forcing
     * dhcpcd -n, preventing mid-handshake route deletion races. */
    char ip4[32] = "", gw[32] = "", mac[32] = "";
    bool lease_ok = false;
    bool nudged_dhcp = false;
    for (int i = 0; i < 30 && !caller_pipe_closed(); i++) {
        get_iface_ip_mac(wif, ip4, sizeof(ip4), mac, sizeof(mac));
        get_default_gw(wif, gw, sizeof(gw));
        if (ip4[0] && gw[0]) {
            if (is_static || !old_ip[0] || strcmp(ip4, old_ip) != 0 || strcmp(gw, old_gw) != 0) {
                lease_ok = true;
                break;
            }
            if (i >= 10) {
                /* Same AP / same subnet IP reused cleanly by DHCP. */
                lease_ok = true;
                break;
            }
        }
        if (!is_static && !nudged_dhcp && i == 10) {
            nudged_dhcp = true;
            char out[256];
            char *const dargv[] = { "dhcpcd", "-n", wif, NULL };
            run_argv(dargv, out, sizeof(out), 2500);
        }
        struct timespec ts = { 0, 250000000 }; /* 250 ms */
        nanosleep(&ts, NULL);
    }

    if (!is_static && m && m->dns[0]) write_resolv_dns(m->dns);
    /* Release operation lock before WAN probe so user isn't blocked from switching networks. */
    release_op_lock(lock_fd);

    if (caller_pipe_closed()) return 0;

    if (!lease_ok && !has_ipv6_default_route(wif)) {
        snprintf(rs.last_err, sizeof(rs.last_err), "dhcp_timeout");
        snprintf(rs.last_err_detail, sizeof(rs.last_err_detail), "No IP address assigned");
        snprintf(rs.portal_state, sizeof(rs.portal_state), "no_internet");
        rs.portal_url[0] = 0;
        rt_save(&rs);
        printf("EVENT\tdhcp_timeout\tNo IP address assigned\n");
        fflush(stdout);
        return 0;
    }

    do_probe_internal(wif, q.ssid, &rs);
    if (!strcmp(rs.portal_state, "no_internet") && !caller_pipe_closed()) {
        struct timespec ts = { 0, 800000000 }; /* 800 ms */
        nanosleep(&ts, NULL);
        if (!caller_pipe_closed())
            do_probe_internal(wif, q.ssid, &rs);
    }
    if (!caller_pipe_closed()) {
        printf("EVENT\t%s\t%s\n", rs.portal_state, rs.portal_url);
        fflush(stdout);
    }
    return 0;
}

static int cmd_disconnect(void) {
    int lock_fd = acquire_op_lock(4000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        release_op_lock(lock_fd);
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }
    char rep[128];
    wpa_req(&wc, "DISCONNECT", rep, sizeof(rep), 1500);
    wpa_close(&wc);
    RuntimeState rs;
    rt_load(&rs);
    snprintf(rs.portal_state, sizeof(rs.portal_state), "unknown");
    rs.portal_url[0] = 0;
    rs.last_ssid[0] = 0;
    if (rs.dns_bypass) { rs.dns_bypass = 0; restore_resolv(); }
    rt_save(&rs);
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

static int cmd_forget(void) {
    KvReq q;
    read_stdin_kv(&q);
    int lock_fd = acquire_op_lock(4000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        release_op_lock(lock_fd);
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }
    int id = q.id;
    if (id < 0 && q.ssid[0]) id = find_saved_id(&wc, q.ssid);
    if (id >= 0) {
        char cmd[64], rep[128];
        snprintf(cmd, sizeof(cmd), "REMOVE_NETWORK %d", id);
        wpa_req(&wc, cmd, rep, sizeof(rep), 1500);
        wpa_req(&wc, "SAVE_CONFIG", rep, sizeof(rep), 1500);
    }
    wpa_close(&wc);
    if (q.ssid[0]) {
        meta_load();
        for (int i = 0; i < g_nmeta; i++) {
            if (strcmp(g_meta[i].ssid, q.ssid) == 0) {
                g_meta[i].ssid[0] = 0;
                break;
            }
        }
        meta_save();
    }
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

static int cmd_save_details(void) {
    KvReq q;
    read_stdin_kv(&q);
    if (!q.ssid[0] && q.id < 0) {
        printf("ERR\tinvalid_ssid\n");
        return 1;
    }
    int lock_fd = acquire_op_lock(4000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        release_op_lock(lock_fd);
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }

    int id = q.id;
    if (id < 0) id = find_saved_id(&wc, q.ssid);
    if (id >= 0) {
        char cmd[64], rep[128];
        wpa_set(&wc, id, "scan_ssid", q.hidden ? "1" : "0");
        const char *mac_v = !strcmp(q.mac_mode, "perm") ? "0" : "2";
        if (!wpa_set(&wc, id, "mac_addr", mac_v) && strcmp(mac_v, "0") != 0)
            wpa_set(&wc, id, "mac_addr", "0");
        apply_band_pref(&wc, id, q.band_pref);
        snprintf(cmd, sizeof(cmd), "%s %d", q.autoconnect ? "ENABLE_NETWORK" : "DISABLE_NETWORK", id);
        wpa_req(&wc, cmd, rep, sizeof(rep), 1200);
        wpa_req(&wc, "SAVE_CONFIG", rep, sizeof(rep), 1200);
    }
    char cur_ssid[128] = "";
    char srep[4096];
    if (wpa_req(&wc, "STATUS", srep, sizeof(srep), 1200) == 0) {
        char raw[128];
        parse_wpa_kv(srep, "ssid", raw, sizeof(raw));
        unescape_wpa(raw, cur_ssid, sizeof(cur_ssid));
    }
    wpa_close(&wc);

    if (q.ssid[0]) {
        meta_load();
        NetMeta *m = meta_find(q.ssid, true);
        if (m) {
            m->hidden = q.hidden;
            m->autoconnect = q.autoconnect;
            snprintf(m->band_pref, sizeof(m->band_pref), "%s", q.band_pref);
            snprintf(m->mac_mode, sizeof(m->mac_mode), "%s", q.mac_mode);
            snprintf(m->ip_mode, sizeof(m->ip_mode), "%s", q.ip_mode);
            if (q.ip4[0] && valid_ipv4_cidr(q.ip4)) snprintf(m->ip4, sizeof(m->ip4), "%s", q.ip4);
            else if (!q.ip4[0]) m->ip4[0] = 0;
            if (q.gw[0] && valid_ipv4(q.gw)) snprintf(m->gw, sizeof(m->gw), "%s", q.gw);
            else if (!q.gw[0]) m->gw[0] = 0;
            snprintf(m->dns, sizeof(m->dns), "%s", q.dns);
            meta_save();
            if (cur_ssid[0] && strcmp(cur_ssid, q.ssid) == 0)
                apply_ip_settings(wif, m);
        }
    }
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

static int cmd_radio(const char *arg) {
    int lock_fd = acquire_op_lock(3000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char out[256];
    int ret = 1;
    if (arg && !strcmp(arg, "on")) {
        char *const argv[] = { "rfkill", "unblock", "wifi", NULL };
        int rc = run_argv(argv, out, sizeof(out), 2000);
        printf("%s\n", rc == 0 ? "OK" : "ERR\trfkill_failed");
        ret = (rc == 0) ? 0 : 1;
    } else if (arg && !strcmp(arg, "off")) {
        char *const argv[] = { "rfkill", "block", "wifi", NULL };
        int rc = run_argv(argv, out, sizeof(out), 2000);
        printf("%s\n", rc == 0 ? "OK" : "ERR\trfkill_failed");
        ret = (rc == 0) ? 0 : 1;
    }
    release_op_lock(lock_fd);
    return ret;
}

static int cmd_probe(void) {
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    char ssid[128] = "";
    WpaCtrl wc;
    if (wpa_open(&wc, wif)) {
        char rep[4096];
        if (wpa_req(&wc, "STATUS", rep, sizeof(rep), 1200) == 0) {
            char raw[128];
            parse_wpa_kv(rep, "ssid", raw, sizeof(raw));
            unescape_wpa(raw, ssid, sizeof(ssid));
        }
        wpa_close(&wc);
    }
    RuntimeState rs;
    rt_load(&rs);
    do_probe_internal(wif, ssid, &rs);
    if (!caller_pipe_closed())
        printf("STATE\t%s\t%s\n", rs.portal_state, rs.portal_url);
    return 0;
}

static int cmd_renew(void) {
    int lock_fd = acquire_op_lock(4000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    if (!wif[0]) {
        release_op_lock(lock_fd);
        printf("ERR\tno_adapter\n");
        return 1;
    }
    char out[256];
    char *const argv[] = { "dhcpcd", "-n", wif, NULL };
    run_argv(argv, out, sizeof(out), 4000);
    RuntimeState rs;
    rt_load(&rs);
    if (rs.dns_bypass) { rs.dns_bypass = 0; restore_resolv(); }
    rt_save(&rs);
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

static int cmd_use_dns(const char *ip) {
    if (!ip || !ip[0]) {
        printf("ERR\tinvalid_dns\n");
        return 1;
    }
    struct in_addr a;
    if (inet_pton(AF_INET, ip, &a) != 1) {
        printf("ERR\tinvalid_dns\n");
        return 1;
    }
    int lock_fd = acquire_op_lock(3000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    write_resolv_dns(ip);
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

static int cmd_trust_cert(void) {
    KvReq q;
    read_stdin_kv(&q);
    if (!q.ssid[0]) {
        printf("ERR\tinvalid_ssid\n");
        return 1;
    }
    int lock_fd = acquire_op_lock(4000);
    if (lock_fd < 0) {
        printf("ERR\twpa_busy\tAnother Wi-Fi action is in progress\n");
        return 1;
    }
    char wif[32], eif[32];
    bool eup = false;
    detect_ifaces(wif, sizeof(wif), eif, sizeof(eif), &eup);
    WpaCtrl wc;
    if (!wpa_open_retry(&wc, wif, 2)) {
        release_op_lock(lock_fd);
        printf("ERR\t%s\n", diagnose_wifi_unavail(wif));
        return 1;
    }
    int id = find_saved_id(&wc, q.ssid);
    if (id < 0) {
        wpa_close(&wc);
        release_op_lock(lock_fd);
        printf("ERR\tnot_found\n");
        return 1;
    }
    wpa_set(&wc, id, "ca_cert", "");
    if (q.subject[0]) wpa_set_quoted(&wc, id, "domain_suffix_match", q.subject);
    char cmd[64], rep[128];
    snprintf(cmd, sizeof(cmd), "SELECT_NETWORK %d", id);
    wpa_req(&wc, cmd, rep, sizeof(rep), 1200);
    reenable_autoconnect_networks(&wc, id);
    wpa_req(&wc, "SAVE_CONFIG", rep, sizeof(rep), 1200);
    wpa_close(&wc);
    meta_load();
    NetMeta *m = meta_find(q.ssid, true);
    if (m) {
        snprintf(m->ca_mode, sizeof(m->ca_mode), "trust_any");
        m->ca_path[0] = 0;
        meta_save();
    }
    RuntimeState rs;
    rt_load(&rs);
    snprintf(rs.last_err, sizeof(rs.last_err), "none");
    rs.last_err_detail[0] = 0;
    rt_save(&rs);
    release_op_lock(lock_fd);
    printf("OK\n");
    return 0;
}

int main(int argc, char **argv) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGPIPE, SIG_IGN);

    if (argc < 2) {
        fprintf(stderr, "usage: fioren-wifictl <detect|status|scan|list|connect|disconnect|forget|save-details|radio|probe|renew|use-dns|trust-cert>\n");
        return 2;
    }
    const char *cmd = argv[1];
    if (!strcmp(cmd, "detect")) return cmd_detect();
    if (!strcmp(cmd, "status")) return cmd_status();
    if (!strcmp(cmd, "scan")) return cmd_scan();
    if (!strcmp(cmd, "list")) return cmd_list();
    if (!strcmp(cmd, "connect")) return cmd_connect();
    if (!strcmp(cmd, "disconnect")) return cmd_disconnect();
    if (!strcmp(cmd, "forget")) return cmd_forget();
    if (!strcmp(cmd, "save-details")) return cmd_save_details();
    if (!strcmp(cmd, "radio")) return cmd_radio(argc > 2 ? argv[2] : "");
    if (!strcmp(cmd, "probe")) return cmd_probe();
    if (!strcmp(cmd, "renew")) return cmd_renew();
    if (!strcmp(cmd, "use-dns")) return cmd_use_dns(argc > 2 ? argv[2] : "");
    if (!strcmp(cmd, "trust-cert")) return cmd_trust_cert();
    return 2;
}

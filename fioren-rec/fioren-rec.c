#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/xattr.h>
#include <linux/capability.h>
#include <time.h>
#include <unistd.h>
#if defined(__SSE2__)
#include <immintrin.h>
#endif

#include <wayland-client.h>
#include "wlr-screencopy-unstable-v1-client-protocol.h"

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

static _Atomic int g_stop = 0;

static void on_sig(int sig) {
    (void)sig;
    atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
}

static void install_signals(void) {
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_sig;
    sigemptyset(&sa.sa_mask);
    /* Omit SA_RESTART so poll() wakes on signal instead of waiting for timeout. */
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static int64_t mono_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static void state_file_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0])
        snprintf(out, cap, "%s/fioren-rec.state", rt);
    else
        snprintf(out, cap, "/tmp/fioren-rec-%u.state", (unsigned)getuid());
}

static bool pid_is_fioren_rec(pid_t pid) {
    if (pid <= 1) return false;
    if (kill(pid, 0) != 0) return false;
    char p[64], comm[64] = "";
    snprintf(p, sizeof(p), "/proc/%d/comm", (int)pid);
    FILE *f = fopen(p, "r");
    if (!f) return false;
    bool ok = (fgets(comm, sizeof(comm), f) != NULL) && strncmp(comm, "fioren-rec", 10) == 0;
    fclose(f);
    return ok;
}

static bool read_active_rec(pid_t *out_pid, int64_t *out_start_ms, char *out_file, size_t fcap) {
    char sp[384];
    state_file_path(sp, sizeof(sp));
    FILE *f = fopen(sp, "r");
    if (!f) return false;
    char line[768];
    bool ok = false;
    if (fgets(line, sizeof(line), f)) {
        long pid = 0;
        long long st = 0;
        char fp[512] = "";
        if (sscanf(line, "%ld\t%lld\t%511[^\n]", &pid, &st, fp) >= 2 && pid_is_fioren_rec((pid_t)pid)) {
            if (out_pid) *out_pid = (pid_t)pid;
            if (out_start_ms) *out_start_ms = (int64_t)st;
            if (out_file && fcap > 0) snprintf(out_file, fcap, "%s", fp);
            ok = true;
        }
    }
    fclose(f);
    if (!ok) unlink(sp);
    return ok;
}

static void lock_file_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0] == '/')
        snprintf(out, cap, "%s/fioren-rec.lock", rt);
    else
        snprintf(out, cap, "/tmp/fioren-rec-%u.lock", (unsigned)getuid());
}

static void gsr_log_path(char *out, size_t cap) {
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0] == '/')
        snprintf(out, cap, "%s/fioren-rec-gsr.log", rt);
    else
        snprintf(out, cap, "/tmp/fioren-rec-gsr-%u.log", (unsigned)getuid());
}

static int acquire_rec_lock(void) {
    char lp[384];
    lock_file_path(lp, sizeof(lp));
    int fd = open(lp, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
        close(fd);
        return -1;
    }
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void write_state_file(pid_t pid, int64_t start_ms, const char *filepath) {
    char sp[384], tmp[416];
    state_file_path(sp, sizeof(sp));
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", sp, (int)pid);
    unlink(tmp);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return; }
    fprintf(f, "%d\t%lld\t%s\n", (int)pid, (long long)start_ms, filepath ? filepath : "");
    bool ok = (fflush(f) == 0 && !ferror(f));
    if (fclose(f) != 0) ok = false;
    if (ok) rename(tmp, sp);
    else unlink(tmp);
}

static void remove_state_file(void) {
    char sp[384];
    state_file_path(sp, sizeof(sp));
    unlink(sp);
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
    int sig = SIGRTMIN + 5;
    uid_t me = getuid();
    struct dirent *de;
    while ((de = readdir(d))) {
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

static bool resolve_notify_send(char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (home && home[0]) {
        snprintf(out, cap, "%s/.nix-profile/bin/notify-send", home);
        if (access(out, X_OK) == 0) return true;
        snprintf(out, cap, "%s/.local/bin/notify-send", home);
        if (access(out, X_OK) == 0) return true;
    }
    static const char *const cands[] = { "/usr/local/bin/notify-send", "/usr/bin/notify-send", "/bin/notify-send", NULL };
    for (int i = 0; cands[i]; i++) {
        if (access(cands[i], X_OK) == 0) {
            snprintf(out, cap, "%s", cands[i]);
            return true;
        }
    }
    return false;
}

/* Async-signal-safe multithreaded fork + double-fork reap so notify_user never deadlocks or leaks zombies. */
static void notify_user(bool critical, int timeout_ms, const char *summary, const char *body) {
    char bin[512];
    if (!resolve_notify_send(bin, sizeof(bin))) return;

    char tbuf[24];
    snprintf(tbuf, sizeof(tbuf), "%d", timeout_ms);
    const char *argv[14];
    int i = 0;
    argv[i++] = bin;
    argv[i++] = "-a";
    argv[i++] = "Screen Recorder";
    argv[i++] = "-i";
    argv[i++] = "camera-video";
    if (critical) {
        argv[i++] = "-u";
        argv[i++] = "critical";
    }
    argv[i++] = "-t";
    argv[i++] = tbuf;
    argv[i++] = summary ? summary : "";
    argv[i++] = body ? body : "";
    argv[i++] = NULL;

    pid_t p = fork();
    if (p < 0) return;
    if (p == 0) {
        /* Only async-signal-safe syscalls after fork() in a multithreaded process. */
        pid_t gp = fork();
        if (gp != 0) _exit(0);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        execv(bin, (char *const *)argv);
        _exit(127);
    }
    int st = 0;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) ;
}

static void fmt_dur(double sec, char *out, size_t cap) {
    if (sec < 0) sec = 0;
    int total = (int)llround(sec);
    int h = total / 3600;
    int m = (total % 3600) / 60;
    int s = total % 60;
    if (h > 0) snprintf(out, cap, "%d:%02d:%02d", h, m, s);
    else snprintf(out, cap, "%02d:%02d", m, s);
}

static void fmt_bytes(uint64_t b, char *out, size_t cap) {
    if (b >= 1024ULL * 1024ULL * 1024ULL)
        snprintf(out, cap, "%.2f GB", (double)b / (1024.0 * 1024.0 * 1024.0));
    else if (b >= 1024ULL * 1024ULL)
        snprintf(out, cap, "%.1f MB", (double)b / (1024.0 * 1024.0));
    else if (b >= 1024ULL)
        snprintf(out, cap, "%.0f KB", (double)b / 1024.0);
    else
        snprintf(out, cap, "%llu B", (unsigned long long)b);
}

typedef struct {
    struct wl_buffer *buf;
    uint8_t *data;
    size_t size;
    uint32_t fmt, w, h, stride;
    bool y_invert;
    int64_t pts_us;
} ShmSlot;

static void shm_slot_free(ShmSlot *s) {
    if (s->buf) { wl_buffer_destroy(s->buf); s->buf = NULL; }
    if (s->data && s->data != MAP_FAILED) { munmap(s->data, s->size); s->data = NULL; }
    s->size = 0;
    s->w = s->h = s->stride = s->fmt = 0;
}

static bool shm_slot_ensure(ShmSlot *s, struct wl_shm *shm, uint32_t fmt, uint32_t w, uint32_t h, uint32_t stride) {
    if (w == 0 || h == 0 || w > 16384 || h > 16384 || stride < w * 4)
        return false;
    if ((uint64_t)stride * (uint64_t)h > (uint64_t)INT32_MAX)
        return false;
    size_t need = (size_t)stride * (size_t)h;
    if (s->buf && s->fmt == fmt && s->w == w && s->h == h && s->stride == stride && s->size == need)
        return true;
    shm_slot_free(s);
    int fd = memfd_create("fioren-rec", MFD_CLOEXEC);
    if (fd < 0) return false;
    if (ftruncate(fd, (off_t)need) < 0) { close(fd); return false; }
    uint8_t *data = mmap(NULL, need, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)need);
    if (!pool) { close(fd); munmap(data, need); return false; }
    struct wl_buffer *buf = wl_shm_pool_create_buffer(pool, 0, (int32_t)w, (int32_t)h, (int32_t)stride, fmt);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!buf) { munmap(data, need); return false; }
    s->buf = buf;
    s->data = data;
    s->size = need;
    s->fmt = fmt;
    s->w = w;
    s->h = h;
    s->stride = stride;
    return true;
}

static bool wl_fmt_rgb_offsets(uint32_t fmt, int *ro, int *go, int *bo) {
    switch (fmt) {
        case WL_SHM_FORMAT_XRGB8888:
        case WL_SHM_FORMAT_ARGB8888:
            *bo = 0; *go = 1; *ro = 2; return true;
        case WL_SHM_FORMAT_XBGR8888:
        case WL_SHM_FORMAT_ABGR8888:
            *ro = 0; *go = 1; *bo = 2; return true;
        case WL_SHM_FORMAT_RGBX8888:
        case WL_SHM_FORMAT_RGBA8888:
            *bo = 1; *go = 2; *ro = 3; return true;
        case WL_SHM_FORMAT_BGRX8888:
        case WL_SHM_FORMAT_BGRA8888:
            *ro = 1; *go = 2; *bo = 3; return true;
        default:
            return false;
    }
}

static inline uint8_t clamp_u8(int v) {
    return (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static inline void rgbx_to_yuv420p_bt709_scalar_row(const uint8_t *p0, const uint8_t *p1,
                                                    int x_start, int enc_w, int ro, int go, int bo,
                                                    uint8_t *y0, uint8_t *y1, uint8_t *u0, uint8_t *v0) {
    for (int x = x_start; x < enc_w; x += 2) {
        int o0 = x * 4;
        int o1 = o0 + 4;
        int r00 = p0[o0 + ro], g00 = p0[o0 + go], b00 = p0[o0 + bo];
        int r01 = p0[o1 + ro], g01 = p0[o1 + go], b01 = p0[o1 + bo];
        int r10 = p1[o0 + ro], g10 = p1[o0 + go], b10 = p1[o0 + bo];
        int r11 = p1[o1 + ro], g11 = p1[o1 + go], b11 = p1[o1 + bo];

        y0[x]     = (uint8_t)(((2991 * r00 + 10064 * g00 + 1016 * b00 + 8192) >> 14) + 16);
        y0[x + 1] = (uint8_t)(((2991 * r01 + 10064 * g01 + 1016 * b01 + 8192) >> 14) + 16);
        y1[x]     = (uint8_t)(((2991 * r10 + 10064 * g10 + 1016 * b10 + 8192) >> 14) + 16);
        y1[x + 1] = (uint8_t)(((2991 * r11 + 10064 * g11 + 1016 * b11 + 8192) >> 14) + 16);

        int ra = (r00 + r01 + r10 + r11 + 2) >> 2;
        int ga = (g00 + g01 + g10 + g11 + 2) >> 2;
        int ba = (b00 + b01 + b10 + b11 + 2) >> 2;

        u0[x >> 1] = clamp_u8(((-1649 * ra - 5547 * ga + 7196 * ba + 8192) >> 14) + 128);
        v0[x >> 1] = clamp_u8((( 7196 * ra - 6536 * ga -  660 * ba + 8192) >> 14) + 128);
    }
}

/* Direct BT.709 limited-range RGBX->YUV420P; avoids slow/broken non-asm libswscale. */
static void rgbx_to_yuv420p_bt709(const uint8_t *src, uint32_t src_h, int stride, bool y_invert,
                                  int enc_w, int enc_h, int ro, int go, int bo,
                                  uint8_t *dst_y, int ys, uint8_t *dst_u, int us, uint8_t *dst_v, int vs) {
#if defined(__SSE2__)
    const bool simd_xrgb = (bo == 0 && go == 1 && ro == 2);
    const bool simd_xbgr = (ro == 0 && go == 1 && bo == 2);
    const __m128i mask_u8 = _mm_set1_epi32(0xFF);
    const __m128i c_yrg   = _mm_set1_epi32((10064 << 16) | 2991);
    const __m128i c_yb    = _mm_set1_epi32(1016);
    const __m128i c_urg   = _mm_set1_epi32((int32_t)(((uint32_t)(uint16_t)(-5547) << 16) | (uint16_t)(-1649)));
    const __m128i c_vrg   = _mm_set1_epi32((int32_t)(((uint32_t)(uint16_t)(-6536) << 16) | (uint16_t)7196));
    const __m128i c_ub    = _mm_set1_epi32(7196);
    const __m128i c_vb    = _mm_set1_epi32(-660);
    const __m128i c_round = _mm_set1_epi32(8192);
    const __m128i c_2     = _mm_set1_epi32(2);
    const __m128i c_one16 = _mm_set1_epi16(1);
    const __m128i c_yoff  = _mm_set1_epi16(16);
    const __m128i c_coff  = _mm_set1_epi16(128);
    const __m128i zero    = _mm_setzero_si128();
    const int r_shift = simd_xbgr ? 0 : 16;
    const int b_shift = simd_xbgr ? 16 : 0;
#endif
    for (int y = 0; y < enc_h; y += 2) {
        int sy0 = y_invert ? ((int)src_h - 1 - y) : y;
        int sy1 = y_invert ? ((int)src_h - 2 - y) : (y + 1);
        const uint8_t *p0 = src + (size_t)sy0 * (size_t)stride;
        const uint8_t *p1 = src + (size_t)sy1 * (size_t)stride;
        uint8_t *y0 = dst_y + (size_t)y * (size_t)ys;
        uint8_t *y1 = dst_y + (size_t)(y + 1) * (size_t)ys;
        uint8_t *u0 = dst_u + (size_t)(y >> 1) * (size_t)us;
        uint8_t *v0 = dst_v + (size_t)(y >> 1) * (size_t)vs;

        int x = 0;
#if defined(__SSE2__)
        if (simd_xrgb || simd_xbgr) {
            for (; x + 8 <= enc_w; x += 8) {
                __m128i a0 = _mm_loadu_si128((const __m128i *)(p0 + x * 4));
                __m128i a1 = _mm_loadu_si128((const __m128i *)(p0 + x * 4 + 16));
                __m128i b0 = _mm_loadu_si128((const __m128i *)(p1 + x * 4));
                __m128i b1 = _mm_loadu_si128((const __m128i *)(p1 + x * 4 + 16));

                __m128i r0 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(a0, r_shift), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(a1, r_shift), mask_u8));
                __m128i g0 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(a0, 8), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(a1, 8), mask_u8));
                __m128i bl0 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(a0, b_shift), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(a1, b_shift), mask_u8));

                __m128i r1 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(b0, r_shift), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(b1, r_shift), mask_u8));
                __m128i g1 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(b0, 8), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(b1, 8), mask_u8));
                __m128i bl1 = _mm_packs_epi32(
                    _mm_and_si128(_mm_srli_epi32(b0, b_shift), mask_u8),
                    _mm_and_si128(_mm_srli_epi32(b1, b_shift), mask_u8));

                __m128i y0_lo = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(_mm_unpacklo_epi16(r0, g0), c_yrg),
                    _mm_madd_epi16(_mm_unpacklo_epi16(bl0, zero), c_yb)), c_round), 14);
                __m128i y0_hi = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(_mm_unpackhi_epi16(r0, g0), c_yrg),
                    _mm_madd_epi16(_mm_unpackhi_epi16(bl0, zero), c_yb)), c_round), 14);
                _mm_storel_epi64((__m128i *)(y0 + x),
                    _mm_packus_epi16(_mm_add_epi16(_mm_packs_epi32(y0_lo, y0_hi), c_yoff), zero));

                __m128i y1_lo = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(_mm_unpacklo_epi16(r1, g1), c_yrg),
                    _mm_madd_epi16(_mm_unpacklo_epi16(bl1, zero), c_yb)), c_round), 14);
                __m128i y1_hi = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(_mm_unpackhi_epi16(r1, g1), c_yrg),
                    _mm_madd_epi16(_mm_unpackhi_epi16(bl1, zero), c_yb)), c_round), 14);
                _mm_storel_epi64((__m128i *)(y1 + x),
                    _mm_packus_epi16(_mm_add_epi16(_mm_packs_epi32(y1_lo, y1_hi), c_yoff), zero));

                __m128i ra = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_add_epi16(r0, r1), c_one16), c_2), 2);
                __m128i ga = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_add_epi16(g0, g1), c_one16), c_2), 2);
                __m128i ba = _mm_srai_epi32(_mm_add_epi32(_mm_madd_epi16(_mm_add_epi16(bl0, bl1), c_one16), c_2), 2);
                __m128i rga = _mm_unpacklo_epi16(_mm_packs_epi32(ra, zero), _mm_packs_epi32(ga, zero));
                __m128i bza = _mm_unpacklo_epi16(_mm_packs_epi32(ba, zero), zero);

                __m128i uv_u = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(rga, c_urg), _mm_madd_epi16(bza, c_ub)), c_round), 14);
                __m128i uv_v = _mm_srai_epi32(_mm_add_epi32(_mm_add_epi32(
                    _mm_madd_epi16(rga, c_vrg), _mm_madd_epi16(bza, c_vb)), c_round), 14);
                __m128i u8 = _mm_packus_epi16(_mm_add_epi16(_mm_packs_epi32(uv_u, zero), c_coff), zero);
                __m128i v8 = _mm_packus_epi16(_mm_add_epi16(_mm_packs_epi32(uv_v, zero), c_coff), zero);
                uint32_t u4 = (uint32_t)_mm_cvtsi128_si32(u8);
                uint32_t v4 = (uint32_t)_mm_cvtsi128_si32(v8);
                memcpy(u0 + (x >> 1), &u4, 4);
                memcpy(v0 + (x >> 1), &v4, 4);
            }
        }
#endif
        if (x < enc_w)
            rgbx_to_yuv420p_bt709_scalar_row(p0, p1, x, enc_w, ro, go, bo, y0, y1, u0, v0);
    }
}

#define SLOT_COUNT 6
#define AUDIO_RING_FRAMES (48000 * 2)

typedef struct {
    char out_path[512];
    int target_fps;
    int crf;
    bool want_audio;

    struct wl_display *dpy;
    struct wl_registry *reg;
    struct wl_shm *shm;
    struct wl_output *output;
    uint32_t output_name;
    struct zwlr_screencopy_manager_v1 *sc_mgr;
    uint32_t sc_ver;
    struct zwlr_screencopy_frame_v1 *cur_frame;
    bool frame_pending;
    bool frame_copy_sent;
    uint32_t cur_fmt, cur_w, cur_h, cur_stride;
    bool cur_y_invert;
    int sc_fail_streak;
    int64_t next_retry_us;

    ShmSlot slots[SLOT_COUNT];
    bool slot_busy[SLOT_COUNT];
    int slot_q[SLOT_COUNT];
    int q_head;
    int q_tail;
    int q_count;
    int cap_idx;
    bool first_frame_queued;
    pthread_mutex_t handoff_mtx;
    pthread_cond_t handoff_cv;
    bool enc_quit;
    bool enc_failed;
    pthread_t enc_thread;
    bool enc_started;

    int64_t wl_start_us;
    _Atomic int64_t mono_start_us;
    int64_t last_cap_pts_us;
    int64_t last_enc_pts_us;
    uint64_t frames_encoded;

    /* Owned by enc_thread so muxer writes stay serialized without extra locking. */
    AVFormatContext *fmt_ctx;
    AVStream *v_stream;
    AVCodecContext *v_ctx;
    AVFrame *v_frame;
    AVPacket *v_pkt;
    int enc_w, enc_h;
    bool header_written;

    /* PipeWire RT callback only copies floats into a_ring; enc_thread encodes AAC. */
    bool audio_active;
    AVStream *a_stream;
    AVCodecContext *a_ctx;
    AVFrame *a_frame;
    AVPacket *a_pkt;
    struct SwrContext *swr;
    pthread_mutex_t a_mtx;
    float *a_ring;
    int a_read_pos;
    int a_write_pos;
    int a_avail;
    int64_t a_samples_written;
    struct pw_thread_loop *pw_loop;
    struct pw_stream *pw_stream;
} Rec;

static bool write_packets(Rec *r, AVCodecContext *cctx, AVStream *st, AVPacket *pkt) {
    while (1) {
        int ret = avcodec_receive_packet(cctx, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return true;
        if (ret < 0) return false;
        av_packet_rescale_ts(pkt, cctx->time_base, st->time_base);
        pkt->stream_index = st->index;
        int wret = av_interleaved_write_frame(r->fmt_ctx, pkt);
        av_packet_unref(pkt);
        if (wret < 0) return false;
    }
}

static void pw_on_process(void *userdata) {
    Rec *r = userdata;
    struct pw_buffer *b = pw_stream_dequeue_buffer(r->pw_stream);
    if (!b) return;

    struct spa_buffer *sb = b->buffer;
    int64_t start_us = atomic_load_explicit(&r->mono_start_us, memory_order_acquire);
    if (sb && sb->n_datas > 0 && sb->datas[0].data && sb->datas[0].chunk &&
        r->audio_active && !atomic_load_explicit(&g_stop, memory_order_relaxed) && start_us > 0) {
        uint32_t off = sb->datas[0].chunk->offset;
        uint32_t sz = sb->datas[0].chunk->size;
        uint32_t maxsz = sb->datas[0].maxsize;
        if (off > maxsz || sz > maxsz - off) sz = 0;
        int n = (int)(sz / (sizeof(float) * 2));
        if (n > 0 && r->a_ring) {
            const float *in = (const float *)((const uint8_t *)sb->datas[0].data + off);
            pthread_mutex_lock(&r->a_mtx);
            int space = AUDIO_RING_FRAMES - r->a_avail;
            if (n > space) n = space;
            int first = AUDIO_RING_FRAMES - r->a_write_pos;
            if (first > n) first = n;
            if (first > 0) {
                memcpy(r->a_ring + (size_t)r->a_write_pos * 2, in, (size_t)first * 2 * sizeof(float));
                r->a_write_pos = (r->a_write_pos + first) % AUDIO_RING_FRAMES;
            }
            int second = n - first;
            if (second > 0) {
                memcpy(r->a_ring, in + (size_t)first * 2, (size_t)second * 2 * sizeof(float));
                r->a_write_pos = second;
            }
            r->a_avail += n;
            pthread_mutex_unlock(&r->a_mtx);
        }
    }
    pw_stream_queue_buffer(r->pw_stream, b);
}

static const struct pw_stream_events g_pw_stream_events = {
    PW_VERSION_STREAM_EVENTS,
    .process = pw_on_process,
};

static void audio_drain_encode(Rec *r) {
    if (!r->audio_active || !r->header_written || !r->a_ctx) return;
    int fsize = r->a_ctx->frame_size > 0 ? r->a_ctx->frame_size : 1024;
    float tmp[2048 * 2];
    if (fsize > 2048) fsize = 2048;

    while (1) {
        pthread_mutex_lock(&r->a_mtx);
        if (r->a_avail < fsize) {
            pthread_mutex_unlock(&r->a_mtx);
            break;
        }
        int first = AUDIO_RING_FRAMES - r->a_read_pos;
        if (first > fsize) first = fsize;
        memcpy(tmp, r->a_ring + (size_t)r->a_read_pos * 2, (size_t)first * 2 * sizeof(float));
        r->a_read_pos = (r->a_read_pos + first) % AUDIO_RING_FRAMES;
        int second = fsize - first;
        if (second > 0) {
            memcpy(tmp + (size_t)first * 2, r->a_ring, (size_t)second * 2 * sizeof(float));
            r->a_read_pos = second;
        }
        r->a_avail -= fsize;
        pthread_mutex_unlock(&r->a_mtx);

        if (av_frame_make_writable(r->a_frame) < 0) break;
        const uint8_t *src_planes[1] = { (const uint8_t *)tmp };
        int got = swr_convert(r->swr, r->a_frame->data, fsize, src_planes, fsize);
        if (got > 0) {
            r->a_frame->nb_samples = got;
            r->a_frame->pts = r->a_samples_written;
            r->a_samples_written += got;
            if (avcodec_send_frame(r->a_ctx, r->a_frame) >= 0)
                write_packets(r, r->a_ctx, r->a_stream, r->a_pkt);
        }
    }
}

static bool audio_init(Rec *r) {
    if (!r->want_audio) return false;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && rt[0]) {
        char sock[384];
        snprintf(sock, sizeof(sock), "%s/pipewire-0", rt);
        if (access(sock, R_OK | W_OK) != 0) return false;
    }

    const AVCodec *acodec = avcodec_find_encoder_by_name("aac");
    if (!acodec) acodec = avcodec_find_encoder(AV_CODEC_ID_AAC);
    if (!acodec) return false;

    AVCodecContext *actx = avcodec_alloc_context3(acodec);
    if (!actx) return false;
    actx->sample_rate = 48000;
    av_channel_layout_default(&actx->ch_layout, 2);
    actx->sample_fmt = AV_SAMPLE_FMT_FLTP;
    actx->bit_rate = 128000;
    actx->time_base = (AVRational){1, 48000};
    if (r->fmt_ctx->oformat->flags & AVFMT_GLOBALHEADER)
        actx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    if (avcodec_open2(actx, acodec, NULL) < 0) {
        avcodec_free_context(&actx);
        return false;
    }

    AVFrame *af = av_frame_alloc();
    AVPacket *ap = av_packet_alloc();
    if (!af || !ap) {
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }
    af->format = actx->sample_fmt;
    av_channel_layout_copy(&af->ch_layout, &actx->ch_layout);
    af->sample_rate = actx->sample_rate;
    af->nb_samples = actx->frame_size > 0 ? actx->frame_size : 1024;
    if (av_frame_get_buffer(af, 0) < 0) {
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }

    struct SwrContext *swr = NULL;
    AVChannelLayout in_layout;
    av_channel_layout_default(&in_layout, 2);
    if (swr_alloc_set_opts2(&swr, &actx->ch_layout, actx->sample_fmt, actx->sample_rate,
                            &in_layout, AV_SAMPLE_FMT_FLT, 48000, 0, NULL) < 0 ||
        swr_init(swr) < 0) {
        av_channel_layout_uninit(&in_layout);
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }
    av_channel_layout_uninit(&in_layout);

    float *ring = calloc((size_t)AUDIO_RING_FRAMES * 2, sizeof(float));
    if (!ring) {
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }

    pw_init(NULL, NULL);
    struct pw_thread_loop *loop = pw_thread_loop_new("fioren-rec-aud", NULL);
    if (!loop) {
        free(ring);
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }
    struct pw_properties *props = pw_properties_new(
        PW_KEY_MEDIA_TYPE, "Audio",
        PW_KEY_MEDIA_CATEGORY, "Capture",
        PW_KEY_MEDIA_ROLE, "Screen",
        PW_KEY_STREAM_CAPTURE_SINK, "true",
        PW_KEY_APP_NAME, "fioren-rec",
        PW_KEY_NODE_NAME, "fioren-rec",
        NULL);
    struct pw_stream *stream = pw_stream_new_simple(
        pw_thread_loop_get_loop(loop), "fioren-rec-aud", props, &g_pw_stream_events, r);
    if (!stream) {
        pw_thread_loop_destroy(loop);
        free(ring);
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }

    uint8_t pbuf[512];
    struct spa_pod_builder b = SPA_POD_BUILDER_INIT(pbuf, sizeof(pbuf));
    const struct spa_pod *params[1];
    struct spa_audio_info_raw info = SPA_AUDIO_INFO_RAW_INIT(
        .format = SPA_AUDIO_FORMAT_F32,
        .channels = 2,
        .rate = 48000);
    params[0] = spa_format_audio_raw_build(&b, SPA_PARAM_EnumFormat, &info);

    if (pw_stream_connect(stream, PW_DIRECTION_INPUT, PW_ID_ANY,
                          PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS | PW_STREAM_FLAG_RT_PROCESS,
                          params, 1) < 0) {
        pw_stream_destroy(stream);
        pw_thread_loop_destroy(loop);
        free(ring);
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }

    /* Defer adding the audio stream so a failed PipeWire init does not break the MP4 header. */
    AVStream *ast = avformat_new_stream(r->fmt_ctx, NULL);
    if (!ast || avcodec_parameters_from_context(ast->codecpar, actx) < 0) {
        pw_stream_disconnect(stream);
        pw_stream_destroy(stream);
        pw_thread_loop_destroy(loop);
        free(ring);
        swr_free(&swr);
        av_frame_free(&af);
        av_packet_free(&ap);
        avcodec_free_context(&actx);
        return false;
    }
    ast->time_base = actx->time_base;

    r->a_stream = ast;
    r->a_ctx = actx;
    r->a_frame = af;
    r->a_pkt = ap;
    r->swr = swr;
    r->a_ring = ring;
    r->pw_loop = loop;
    r->pw_stream = stream;
    r->audio_active = true;
    return true;
}

static void audio_stop_capture(Rec *r) {
    if (r->pw_loop) {
        pw_thread_loop_lock(r->pw_loop);
        if (r->pw_stream) {
            pw_stream_disconnect(r->pw_stream);
            pw_stream_destroy(r->pw_stream);
            r->pw_stream = NULL;
        }
        pw_thread_loop_unlock(r->pw_loop);
        pw_thread_loop_stop(r->pw_loop);
        pw_thread_loop_destroy(r->pw_loop);
        r->pw_loop = NULL;
    }
}

static bool muxer_init(Rec *r, int w, int h) {
    r->enc_w = w & ~1;
    r->enc_h = h & ~1;
    if (r->enc_w < 2 || r->enc_h < 2) return false;

    if (avformat_alloc_output_context2(&r->fmt_ctx, NULL, "mp4", r->out_path) < 0 || !r->fmt_ctx)
        return false;

    const AVCodec *vcodec = avcodec_find_encoder_by_name("libx264");
    if (!vcodec) vcodec = avcodec_find_encoder(AV_CODEC_ID_H264);
    if (!vcodec) return false;

    r->v_stream = avformat_new_stream(r->fmt_ctx, NULL);
    if (!r->v_stream) return false;

    r->v_ctx = avcodec_alloc_context3(vcodec);
    if (!r->v_ctx) return false;

    r->v_ctx->width = r->enc_w;
    r->v_ctx->height = r->enc_h;
    r->v_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    r->v_ctx->time_base = (AVRational){1, 1000000};
    r->v_ctx->framerate = (AVRational){r->target_fps, 1};
    r->v_ctx->gop_size = r->target_fps * 2;
    r->v_ctx->max_b_frames = 0;
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    r->v_ctx->thread_count = ncpu >= 8 ? 6 : (ncpu >= 4 ? 4 : 2);
    r->v_ctx->thread_type = FF_THREAD_FRAME;
    r->v_ctx->color_primaries = AVCOL_PRI_BT709;
    r->v_ctx->color_trc = AVCOL_TRC_BT709;
    r->v_ctx->colorspace = AVCOL_SPC_BT709;
    r->v_ctx->color_range = AVCOL_RANGE_MPEG;

    if (r->fmt_ctx->oformat->flags & AVFMT_GLOBALHEADER)
        r->v_ctx->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    char crf_s[16];
    snprintf(crf_s, sizeof(crf_s), "%d", r->crf);
    av_opt_set(r->v_ctx->priv_data, "preset", "ultrafast", 0);
    av_opt_set(r->v_ctx->priv_data, "crf", crf_s, 0);
    av_opt_set(r->v_ctx->priv_data, "x264-params", "rc-lookahead=0:sync-lookahead=0:bframes=0", 0);

    if (avcodec_open2(r->v_ctx, vcodec, NULL) < 0) return false;
    if (avcodec_parameters_from_context(r->v_stream->codecpar, r->v_ctx) < 0) return false;
    r->v_stream->time_base = (AVRational){1, 90000};
    r->v_stream->avg_frame_rate = (AVRational){r->target_fps, 1};

    r->v_frame = av_frame_alloc();
    if (!r->v_frame) return false;
    r->v_frame->format = r->v_ctx->pix_fmt;
    r->v_frame->width = r->enc_w;
    r->v_frame->height = r->enc_h;
    r->v_frame->color_primaries = AVCOL_PRI_BT709;
    r->v_frame->color_trc = AVCOL_TRC_BT709;
    r->v_frame->colorspace = AVCOL_SPC_BT709;
    r->v_frame->color_range = AVCOL_RANGE_MPEG;
    if (av_frame_get_buffer(r->v_frame, 32) < 0) return false;
    r->v_pkt = av_packet_alloc();
    if (!r->v_pkt) return false;

    audio_init(r);

    if (!(r->fmt_ctx->oformat->flags & AVFMT_NOFILE)) {
        if (avio_open(&r->fmt_ctx->pb, r->out_path, AVIO_FLAG_WRITE) < 0) return false;
    }

    AVDictionary *mux_opts = NULL;
    av_dict_set(&mux_opts, "movflags", "+faststart", 0);
    int hret = avformat_write_header(r->fmt_ctx, &mux_opts);
    av_dict_free(&mux_opts);
    if (hret < 0) return false;

    r->header_written = true;
    if (r->audio_active && r->pw_loop)
        pw_thread_loop_start(r->pw_loop);
    return true;
}

static bool encode_slot(Rec *r, const ShmSlot *s, int64_t pts_us) {
    int ro, go, bo;
    if (!wl_fmt_rgb_offsets(s->fmt, &ro, &go, &bo)) return false;
    if ((int)s->w < r->enc_w || (int)s->h < r->enc_h) return false;
    if (av_frame_make_writable(r->v_frame) < 0) return false;

    rgbx_to_yuv420p_bt709(s->data, s->h, (int)s->stride, s->y_invert,
                          r->enc_w, r->enc_h, ro, go, bo,
                          r->v_frame->data[0], r->v_frame->linesize[0],
                          r->v_frame->data[1], r->v_frame->linesize[1],
                          r->v_frame->data[2], r->v_frame->linesize[2]);

    if (pts_us <= r->last_enc_pts_us) pts_us = r->last_enc_pts_us + 1000;
    r->v_frame->pts = pts_us;
    r->last_enc_pts_us = pts_us;

    if (avcodec_send_frame(r->v_ctx, r->v_frame) < 0) return false;
    if (!write_packets(r, r->v_ctx, r->v_stream, r->v_pkt)) return false;
    r->frames_encoded++;
    return true;
}

static void *encoder_thread_main(void *arg) {
    Rec *r = arg;
    while (1) {
        pthread_mutex_lock(&r->handoff_mtx);
        while (r->q_count == 0 && !r->enc_quit) {
            /* Poll every 40ms on CLOCK_MONOTONIC so NTP steps never stall audio draining. */
            struct timespec ts;
            clock_gettime(CLOCK_MONOTONIC, &ts);
            ts.tv_nsec += 40000000L;
            if (ts.tv_nsec >= 1000000000L) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
            pthread_cond_timedwait(&r->handoff_cv, &r->handoff_mtx, &ts);
            if (r->q_count == 0 && !r->enc_quit) {
                pthread_mutex_unlock(&r->handoff_mtx);
                audio_drain_encode(r);
                pthread_mutex_lock(&r->handoff_mtx);
            }
        }
        if (r->q_count == 0 && r->enc_quit) {
            pthread_mutex_unlock(&r->handoff_mtx);
            break;
        }
        int idx = r->slot_q[r->q_head];
        r->q_head = (r->q_head + 1) % SLOT_COUNT;
        r->q_count--;
        int64_t pts = r->slots[idx].pts_us;
        pthread_mutex_unlock(&r->handoff_mtx);

        if (!r->header_written) {
            if (!muxer_init(r, (int)r->slots[idx].w, (int)r->slots[idx].h)) {
                r->enc_failed = true;
                atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
            }
        }
        if (r->header_written && !r->enc_failed) {
            if (!encode_slot(r, &r->slots[idx], pts)) {
                r->enc_failed = true;
                atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
            }
            audio_drain_encode(r);
        }

        pthread_mutex_lock(&r->handoff_mtx);
        r->slot_busy[idx] = false;
        pthread_cond_signal(&r->handoff_cv);
        pthread_mutex_unlock(&r->handoff_mtx);
    }

    audio_stop_capture(r);

    if (r->header_written && !r->enc_failed) {
        audio_drain_encode(r);
        int64_t start_us = atomic_load_explicit(&r->mono_start_us, memory_order_acquire);
        if (r->frames_encoded > 0 && start_us > 0) {
            int64_t end_pts = mono_us() - start_us;
            if (end_pts > r->last_enc_pts_us + 20000 && av_frame_make_writable(r->v_frame) >= 0) {
                r->v_frame->pts = end_pts;
                if (avcodec_send_frame(r->v_ctx, r->v_frame) >= 0)
                    write_packets(r, r->v_ctx, r->v_stream, r->v_pkt);
            }
        }
        if (r->audio_active && r->a_ctx) {
            avcodec_send_frame(r->a_ctx, NULL);
            write_packets(r, r->a_ctx, r->a_stream, r->a_pkt);
        }
        if (r->v_ctx) {
            avcodec_send_frame(r->v_ctx, NULL);
            write_packets(r, r->v_ctx, r->v_stream, r->v_pkt);
        }
        av_write_trailer(r->fmt_ctx);
    }
    return NULL;
}

static void request_next_frame(Rec *r);

static void sc_send_copy(Rec *r) {
    if (r->frame_copy_sent || !r->cur_frame) return;
    r->frame_copy_sent = true;

    int idx = -1;
    pthread_mutex_lock(&r->handoff_mtx);
    while (idx < 0 && !atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        for (int i = 0; i < SLOT_COUNT; i++) {
            int cand = (r->cap_idx + 1 + i) % SLOT_COUNT;
            if (!r->slot_busy[cand]) {
                idx = cand;
                break;
            }
        }
        if (idx < 0)
            pthread_cond_wait(&r->handoff_cv, &r->handoff_mtx);
    }
    if (idx >= 0) {
        r->slot_busy[idx] = true;
        r->cap_idx = idx;
    }
    pthread_mutex_unlock(&r->handoff_mtx);
    if (atomic_load_explicit(&g_stop, memory_order_relaxed) || idx < 0) return;

    if (!shm_slot_ensure(&r->slots[idx], r->shm, r->cur_fmt, r->cur_w, r->cur_h, r->cur_stride)) {
        pthread_mutex_lock(&r->handoff_mtx);
        r->slot_busy[idx] = false;
        pthread_mutex_unlock(&r->handoff_mtx);
        fprintf(stderr, "fioren-rec: failed to allocate SHM capture buffer\n");
        atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
        return;
    }

    if (r->sc_ver >= 2 && r->first_frame_queued)
        zwlr_screencopy_frame_v1_copy_with_damage(r->cur_frame, r->slots[idx].buf);
    else
        zwlr_screencopy_frame_v1_copy(r->cur_frame, r->slots[idx].buf);
}

static void sc_buffer(void *data, struct zwlr_screencopy_frame_v1 *frame,
                      uint32_t format, uint32_t width, uint32_t height, uint32_t stride) {
    (void)frame;
    Rec *r = data;
    int ro, go, bo;
    if (!wl_fmt_rgb_offsets(format, &ro, &go, &bo)) return;
    r->cur_fmt = format;
    r->cur_w = width;
    r->cur_h = height;
    r->cur_stride = stride;
    if (r->sc_ver < 3) sc_send_copy(r);
}

static void sc_flags(void *data, struct zwlr_screencopy_frame_v1 *frame, uint32_t flags) {
    (void)frame;
    Rec *r = data;
    r->cur_y_invert = (flags & ZWLR_SCREENCOPY_FRAME_V1_FLAGS_Y_INVERT) != 0;
}

static void sc_ready(void *data, struct zwlr_screencopy_frame_v1 *frame,
                     uint32_t tv_sec_hi, uint32_t tv_sec_lo, uint32_t tv_nsec) {
    Rec *r = data;
    zwlr_screencopy_frame_v1_destroy(frame);
    if (r->cur_frame == frame) r->cur_frame = NULL;
    r->frame_pending = false;

    int64_t wl_us = (((int64_t)tv_sec_hi << 32) | (int64_t)tv_sec_lo) * 1000000LL + (int64_t)tv_nsec / 1000LL;
    if (r->wl_start_us < 0) {
        r->wl_start_us = wl_us;
        atomic_store_explicit(&r->mono_start_us, mono_us(), memory_order_release);
    }
    int64_t pts_us = wl_us - r->wl_start_us;
    if (pts_us < 0) pts_us = mono_us() - atomic_load_explicit(&r->mono_start_us, memory_order_relaxed);
    r->sc_fail_streak = 0;
    r->next_retry_us = 0;

    int64_t min_step = (r->target_fps > 0) ? (1000000LL / r->target_fps - 2500LL) : 0;
    int idx = r->cap_idx;
    if (idx < 0 || idx >= SLOT_COUNT) {
        if (!atomic_load_explicit(&g_stop, memory_order_relaxed)) request_next_frame(r);
        return;
    }
    if (r->last_cap_pts_us < 0 || (pts_us - r->last_cap_pts_us) >= min_step) {
        r->last_cap_pts_us = pts_us;
        r->slots[idx].y_invert = r->cur_y_invert;
        r->slots[idx].pts_us = pts_us;
        r->first_frame_queued = true;

        pthread_mutex_lock(&r->handoff_mtx);
        r->slot_q[r->q_tail] = idx;
        r->q_tail = (r->q_tail + 1) % SLOT_COUNT;
        r->q_count++;
        pthread_cond_signal(&r->handoff_cv);
        pthread_mutex_unlock(&r->handoff_mtx);
    } else {
        pthread_mutex_lock(&r->handoff_mtx);
        r->slot_busy[idx] = false;
        pthread_mutex_unlock(&r->handoff_mtx);
    }

    if (!atomic_load_explicit(&g_stop, memory_order_relaxed)) request_next_frame(r);
}

static void sc_failed(void *data, struct zwlr_screencopy_frame_v1 *frame) {
    Rec *r = data;
    bool release_cap = r->frame_copy_sent;
    int idx = r->cap_idx;
    zwlr_screencopy_frame_v1_destroy(frame);
    if (r->cur_frame == frame) r->cur_frame = NULL;
    r->frame_pending = false;
    r->frame_copy_sent = false;
    if (release_cap && idx >= 0 && idx < SLOT_COUNT) {
        pthread_mutex_lock(&r->handoff_mtx);
        r->slot_busy[idx] = false;
        r->cap_idx = -1;
        pthread_mutex_unlock(&r->handoff_mtx);
    }
    /* Exponential backoff + cap so DPMS/lock/unplug never triggers a 100% CPU IPC storm. */
    r->sc_fail_streak++;
    if (r->sc_fail_streak >= 20) {
        fprintf(stderr, "fioren-rec: screencopy failed %d times consecutively, stopping\n", r->sc_fail_streak);
        atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
        return;
    }
    int64_t backoff_ms = 20LL << (r->sc_fail_streak > 5 ? 5 : r->sc_fail_streak - 1);
    if (backoff_ms > 500) backoff_ms = 500;
    r->next_retry_us = mono_us() + backoff_ms * 1000LL;
}

static void sc_damage(void *data, struct zwlr_screencopy_frame_v1 *frame,
                      uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    (void)data; (void)frame; (void)x; (void)y; (void)w; (void)h;
}

static void sc_dmabuf(void *data, struct zwlr_screencopy_frame_v1 *frame,
                      uint32_t fmt, uint32_t w, uint32_t h) {
    (void)data; (void)frame; (void)fmt; (void)w; (void)h;
}

static void sc_buffer_done(void *data, struct zwlr_screencopy_frame_v1 *frame) {
    Rec *r = data;
    if (r->cur_w > 0 && r->cur_h > 0) {
        sc_send_copy(r);
    } else {
        /* Compositor offered no supported SHM format; fail cleanly instead of hanging. */
        zwlr_screencopy_frame_v1_destroy(frame);
        if (r->cur_frame == frame) r->cur_frame = NULL;
        r->frame_pending = false;
        fprintf(stderr, "fioren-rec: compositor offered no supported SHM pixel format\n");
        atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
    }
}

static const struct zwlr_screencopy_frame_v1_listener g_sc_frame_listener = {
    .buffer = sc_buffer,
    .flags = sc_flags,
    .ready = sc_ready,
    .failed = sc_failed,
    .damage = sc_damage,
    .linux_dmabuf = sc_dmabuf,
    .buffer_done = sc_buffer_done,
};

static void request_next_frame(Rec *r) {
    if (r->frame_pending || !r->sc_mgr || !r->output) return;
    r->frame_pending = true;
    r->frame_copy_sent = false;
    r->cur_y_invert = false;
    r->cur_fmt = r->cur_w = r->cur_h = r->cur_stride = 0;
    r->cur_frame = zwlr_screencopy_manager_v1_capture_output(r->sc_mgr, 1, r->output);
    zwlr_screencopy_frame_v1_add_listener(r->cur_frame, &g_sc_frame_listener, r);
}

static void reg_global(void *data, struct wl_registry *reg, uint32_t name,
                       const char *iface, uint32_t version) {
    Rec *r = data;
    if (!strcmp(iface, wl_shm_interface.name)) {
        r->shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    } else if (!strcmp(iface, wl_output_interface.name) && !r->output) {
        r->output_name = name;
        r->output = wl_registry_bind(reg, name, &wl_output_interface, version < 3 ? version : 3);
    } else if (!strcmp(iface, zwlr_screencopy_manager_v1_interface.name)) {
        uint32_t v = version < 3 ? version : 3;
        r->sc_ver = v;
        r->sc_mgr = wl_registry_bind(reg, name, &zwlr_screencopy_manager_v1_interface, v);
    }
}

static void reg_remove(void *data, struct wl_registry *reg, uint32_t name) {
    (void)reg;
    Rec *r = data;
    if (r->output && name == r->output_name) {
        fprintf(stderr, "fioren-rec: captured output removed, stopping\n");
        atomic_store_explicit(&g_stop, 1, memory_order_relaxed);
    }
}

static const struct wl_registry_listener g_reg_listener = {
    .global = reg_global,
    .global_remove = reg_remove,
};

static bool find_bin(const char *name, char *out, size_t cap) {
    const char *home = getenv("HOME");
    if (home && home[0]) {
        char cand[512];
        snprintf(cand, sizeof(cand), "%s/.nix-profile/bin/%s", home, name);
        if (access(cand, X_OK) == 0) { snprintf(out, cap, "%s", cand); return true; }
    }
    char ulb[256];
    snprintf(ulb, sizeof(ulb), "/usr/local/bin/%s", name);
    if (access(ulb, X_OK) == 0) { snprintf(out, cap, "%s", ulb); return true; }
    const char *path = getenv("PATH");
    if (path && path[0]) {
        char buf[4096];
        snprintf(buf, sizeof(buf), "%s", path);
        char *save = NULL;
        for (char *d = strtok_r(buf, ":", &save); d; d = strtok_r(NULL, ":", &save)) {
            char cand[1024];
            snprintf(cand, sizeof(cand), "%s/%s", d, name);
            if (strlen(cand) < cap && access(cand, X_OK) == 0) { snprintf(out, cap, "%s", cand); return true; }
        }
    }
    return false;
}

static bool find_wf_recorder(char *out, size_t cap) {
    return find_bin("wf-recorder", out, cap);
}

static bool file_has_cap_sys_admin(const char *path) {
    if (geteuid() == 0) return true;
    struct vfs_ns_cap_data cap;
    memset(&cap, 0, sizeof(cap));
    ssize_t n = getxattr(path, "security.capability", &cap, sizeof(cap));
    if (n < (ssize_t)sizeof(struct vfs_cap_data)) return false;
    uint32_t rev = cap.magic_etc & VFS_CAP_REVISION_MASK;
    if (rev != VFS_CAP_REVISION_2 && rev != VFS_CAP_REVISION_3) return false;
    uint32_t perm = cap.data[CAP_TO_INDEX(CAP_SYS_ADMIN)].permitted;
    return (perm & CAP_TO_MASK(CAP_SYS_ADMIN)) != 0;
}

static bool find_gsr_kms_ready(char *out, size_t cap) {
    /* Prefer /usr/local/bin/gsr-kms-server because /nix/store is read-only and cannot hold setcap. */
    const char *cands[2] = { "/usr/local/bin/gsr-kms-server", "/usr/bin/gsr-kms-server" };
    for (int i = 0; i < 2; i++) {
        if (access(cands[i], X_OK) == 0 && file_has_cap_sys_admin(cands[i])) {
            snprintf(out, cap, "%s", cands[i]);
            return true;
        }
    }
    return false;
}

static bool check_vaapi_so_in_dir(const char *dir, const char *drv) {
    char cand[560];
    snprintf(cand, sizeof(cand), "%s/%s_drv_video.so", dir, drv);
    return access(cand, R_OK) == 0;
}

static void detect_preferred_vaapi_drivers(const char *cands[4], int *ncands) {
    *ncands = 0;
    const char *env = getenv("LIBVA_DRIVER_NAME");
    if (env && env[0]) {
        cands[(*ncands)++] = env;
        return;
    }
    glob_t g = {0};
    if (glob("/sys/class/drm/card*/device/vendor", 0, NULL, &g) == 0) {
        for (size_t i = 0; i < g.gl_pathc && *ncands < 3; i++) {
            FILE *f = fopen(g.gl_pathv[i], "r");
            if (!f) continue;
            char v[32] = "";
            if (fgets(v, sizeof(v), f)) {
                if (strncasecmp(v, "0x1002", 6) == 0) {
                    cands[(*ncands)++] = "radeonsi";
                } else if (strncasecmp(v, "0x8086", 6) == 0) {
                    cands[(*ncands)++] = "iHD";
                    if (*ncands < 4) cands[(*ncands)++] = "i965";
                }
            }
            fclose(f);
        }
    }
    globfree(&g);
    if (*ncands == 0) {
        cands[(*ncands)++] = "radeonsi";
        cands[(*ncands)++] = "iHD";
        cands[(*ncands)++] = "i965";
    }
}

static bool find_vaapi_dri_dir(char *out, size_t cap, char *drv_out, size_t drv_cap) {
    const char *drvs[4];
    int ndrvs = 0;
    detect_preferred_vaapi_drivers(drvs, &ndrvs);

    const char *env = getenv("LIBVA_DRIVERS_PATH");
    const char *home = getenv("HOME");
    char nix_dri[512] = "";
    if (home && home[0])
        snprintf(nix_dri, sizeof(nix_dri), "%s/.nix-profile/lib/dri", home);

    for (int d = 0; d < ndrvs; d++) {
        const char *drv = drvs[d];
        if (env && env[0] && check_vaapi_so_in_dir(env, drv)) {
            snprintf(out, cap, "%s", env);
            snprintf(drv_out, drv_cap, "%s", drv);
            return true;
        }
        if (nix_dri[0] && check_vaapi_so_in_dir(nix_dri, drv)) {
            snprintf(out, cap, "%s", nix_dri);
            snprintf(drv_out, drv_cap, "%s", drv);
            return true;
        }
        if (check_vaapi_so_in_dir("/usr/lib/dri", drv)) {
            snprintf(out, cap, "/usr/lib/dri");
            snprintf(drv_out, drv_cap, "%s", drv);
            return true;
        }
        char pat[256];
        snprintf(pat, sizeof(pat), "/nix/store/*/lib/dri/%s_drv_video.so", drv);
        glob_t g = {0};
        bool ok = false;
        if (glob(pat, 0, NULL, &g) == 0 && g.gl_pathc > 0) {
            snprintf(out, cap, "%s", g.gl_pathv[0]);
            char *sl = strrchr(out, '/');
            if (sl) {
                *sl = '\0';
                snprintf(drv_out, drv_cap, "%s", drv);
                ok = true;
            }
        }
        globfree(&g);
        if (ok) return true;
    }
    return false;
}

/* Shared zero-polling wait/teardown helper for external recorder backends (GSR & VA-API). */
static int wait_and_finish_child(pid_t child, const char *out_path, int target_fps,
                                 const char *backend_label, int64_t start_wall_ms,
                                 int64_t t_wall_start, bool send_notifs) {
    int st = 0;
    for (int i = 0; i < 8; i++) {
        usleep(30000);
        if (atomic_load_explicit(&g_stop, memory_order_relaxed)) break;
        pid_t wr = waitpid(child, &st, WNOHANG);
        if (wr == child) {
            unlink(out_path);
            return -1;
        }
    }

    write_state_file(getpid(), start_wall_ms, out_path);
    signal_fioren_bar();
    if (send_notifs && !atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        char body[128];
        snprintf(body, sizeof(body), "%d fps · %s · Press Super+R to stop", target_fps, backend_label);
        notify_user(false, 2200, "Recording started", body);
    }

    /* Non-blocking waitpid + 25ms nanosleep prevents the lost-signal race where SIGTERM
     * arrives between checking g_stop and entering a blocking waitpid(child, &st, 0). */
    bool child_exited = false;
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        pid_t wr = waitpid(child, &st, WNOHANG);
        if (wr == child) { child_exited = true; break; }
        if (wr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        struct timespec ts = { 0, 100000000 }; /* 100 ms; wakes immediately on SIGINT/SIGTERM EINTR */
        nanosleep(&ts, NULL);
    }

    if (!child_exited) {
        kill(child, SIGINT);
        for (int i = 0; i < 160; i++) {
            pid_t wr = waitpid(child, &st, WNOHANG);
            if (wr == child) { child_exited = true; break; }
            usleep(25000);
        }
        if (!child_exited) {
            kill(child, SIGKILL);
            while (waitpid(child, &st, 0) < 0 && errno == EINTR) ;
        }
    }

    remove_state_file();
    signal_fioren_bar();

    double elapsed = (double)(mono_us() - t_wall_start) / 1e6;
    struct stat fst;
    if (stat(out_path, &fst) == 0 && fst.st_size > 0) {
        const char *base = strrchr(out_path, '/');
        base = base ? base + 1 : out_path;
        char dbuf[24], sbuf[24], body[256];
        fmt_dur(elapsed, dbuf, sizeof(dbuf));
        fmt_bytes((uint64_t)fst.st_size, sbuf, sizeof(sbuf));
        snprintf(body, sizeof(body), "%.180s · %s · %s", base, dbuf, sbuf);
        if (send_notifs) notify_user(false, 4000, "Recording saved", body);
        return 0;
    }
    unlink(out_path);
    if (send_notifs) notify_user(true, 4000, "Recording failed", "No video frames were captured");
    return 1;
}

/* Preferred KMS/DRM direct-scanout path via gpu-screen-recorder; returns -1 to fall back to wf-recorder/SHM. */
static int run_record_gsr(const char *out_path, int fps, bool want_audio, bool send_notifs) {
    if (access("/dev/dri/card1", F_OK) != 0 && access("/dev/dri/card0", F_OK) != 0) return -1;
    char gsr_bin[512], kms_bin[512], dri_dir[512], va_drv[64] = "";
    if (!find_bin("gpu-screen-recorder", gsr_bin, sizeof(gsr_bin))) return -1;
    if (!find_gsr_kms_ready(kms_bin, sizeof(kms_bin))) return -1;
    bool have_dri = find_vaapi_dri_dir(dri_dir, sizeof(dri_dir), va_drv, sizeof(va_drv));

    int target_fps = fps > 0 ? fps : 60;
    char fps_s[16];
    snprintf(fps_s, sizeof(fps_s), "%d", target_fps);

    struct timespec rt_ts;
    clock_gettime(CLOCK_REALTIME, &rt_ts);
    int64_t start_wall_ms = (int64_t)rt_ts.tv_sec * 1000LL + rt_ts.tv_nsec / 1000000LL;
    int64_t t_wall_start = mono_us();

    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        char logp[384];
        gsr_log_path(logp, sizeof(logp));
        int logfd = open(logp, O_CREAT | O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (logfd >= 0) {
            dup2(logfd, STDERR_FILENO);
            if (logfd > 2) close(logfd);
        }
        /* Prepend kms_bin's directory (/usr/local/bin) so GSR picks up the setcap'd gsr-kms-server. */
        const char *old_path = getenv("PATH");
        char kms_dir[512];
        snprintf(kms_dir, sizeof(kms_dir), "%s", kms_bin);
        char *sl = strrchr(kms_dir, '/');
        if (sl) *sl = '\0';
        char new_path[4096];
        snprintf(new_path, sizeof(new_path), "%s:%s", kms_dir, old_path ? old_path : "/usr/bin:/bin");
        setenv("PATH", new_path, 1);

        /* progressive's own env omits Nix GLVND/DRI/GBM vars; set them so Nix GSR finds eglExportDMABUFImageQueryMESA. */
        const char *home = getenv("HOME");
        if (have_dri) {
            setenv("LIBVA_DRIVERS_PATH", dri_dir, 1);
            setenv("LIBGL_DRIVERS_PATH", dri_dir, 1);
            if (va_drv[0]) setenv("LIBVA_DRIVER_NAME", va_drv, 1);
        }
        if (home && home[0]) {
            char egl_dir[512], gbm_dir[512];
            snprintf(egl_dir, sizeof(egl_dir), "%s/.nix-profile/share/glvnd/egl_vendor.d", home);
            if (access(egl_dir, R_OK | X_OK) == 0) {
                setenv("__EGL_VENDOR_LIBRARY_DIRS", egl_dir, 1);
            } else {
                glob_t ge = {0};
                if (glob("/nix/store/*mesa*/share/glvnd/egl_vendor.d", 0, NULL, &ge) == 0 && ge.gl_pathc > 0)
                    setenv("__EGL_VENDOR_LIBRARY_DIRS", ge.gl_pathv[0], 1);
                globfree(&ge);
            }
            snprintf(gbm_dir, sizeof(gbm_dir), "%s/.nix-profile/lib/gbm", home);
            if (access(gbm_dir, R_OK | X_OK) == 0) {
                setenv("GBM_BACKENDS_PATH", gbm_dir, 1);
            } else {
                glob_t gg = {0};
                if (glob("/nix/store/*mesa*/lib/gbm", 0, NULL, &gg) == 0 && gg.gl_pathc > 0)
                    setenv("GBM_BACKENDS_PATH", gg.gl_pathv[0], 1);
                globfree(&gg);
            }
        }

        const char *argv[28];
        int i = 0;
        argv[i++] = gsr_bin;
        argv[i++] = "-w";
        argv[i++] = "screen";
        argv[i++] = "-f";
        argv[i++] = fps_s;
        argv[i++] = "-k";
        argv[i++] = "h264";
        argv[i++] = "-q";
        argv[i++] = "very_high";
        argv[i++] = "-encoder";
        argv[i++] = "gpu";
        argv[i++] = "-fallback-cpu-encoding";
        argv[i++] = "no";
        if (want_audio) {
            argv[i++] = "-a";
            argv[i++] = "default_output";
            argv[i++] = "-ac";
            argv[i++] = "aac";
        }
        argv[i++] = "-o";
        argv[i++] = out_path;
        argv[i++] = NULL;
        execv(gsr_bin, (char *const *)argv);
        _exit(127);
    }

    return wait_and_finish_child(child, out_path, target_fps, "GPU Screen Recorder", start_wall_ms, t_wall_start, send_notifs);
}

/* Preferred zero-copy DMA-BUF + hardware VA-API path via wf-recorder; returns -1 to fall back to SHM. */
static int run_record_vaapi(const char *out_path, int fps, int crf, bool want_audio, bool send_notifs) {
    if (access("/dev/dri/renderD128", R_OK | W_OK) != 0) return -1;
    char wf_bin[512], dri_dir[512], va_drv[64] = "";
    if (!find_wf_recorder(wf_bin, sizeof(wf_bin))) return -1;
    if (!find_vaapi_dri_dir(dri_dir, sizeof(dri_dir), va_drv, sizeof(va_drv))) return -1;

    int target_fps = fps > 0 ? fps : 60;
    int qp = (crf >= 10 && crf <= 35) ? (crf + 2) : 20;
    if (qp < 16) qp = 16;
    if (qp > 32) qp = 32;

    char fps_s[16], qp_s[24];
    snprintf(fps_s, sizeof(fps_s), "%d", target_fps);
    snprintf(qp_s, sizeof(qp_s), "qp=%d", qp);

    struct timespec rt_ts;
    clock_gettime(CLOCK_REALTIME, &rt_ts);
    int64_t start_wall_ms = (int64_t)rt_ts.tv_sec * 1000LL + rt_ts.tv_nsec / 1000000LL;
    int64_t t_wall_start = mono_us();

    pid_t child = fork();
    if (child < 0) return -1;
    if (child == 0) {
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        setenv("LIBVA_DRIVERS_PATH", dri_dir, 1);
        if (va_drv[0]) setenv("LIBVA_DRIVER_NAME", va_drv, 1);

        const char *argv[24];
        int i = 0;
        argv[i++] = wf_bin;
        argv[i++] = "-y";
        argv[i++] = "-d";
        argv[i++] = "/dev/dri/renderD128";
        argv[i++] = "-c";
        argv[i++] = "h264_vaapi";
        argv[i++] = "-F";
        argv[i++] = "scale_vaapi=format=nv12:out_color_matrix=bt709:out_range=tv";
        argv[i++] = "-p";
        argv[i++] = qp_s;
        argv[i++] = "-r";
        argv[i++] = fps_s;
        argv[i++] = "-D";
        if (want_audio) {
            argv[i++] = "-a";
            argv[i++] = "--audio-backend=pipewire";
            argv[i++] = "-C";
            argv[i++] = "aac";
        }
        argv[i++] = "-f";
        argv[i++] = out_path;
        argv[i++] = NULL;
        execv(wf_bin, (char *const *)argv);
        _exit(127);
    }

    return wait_and_finish_child(child, out_path, target_fps, "HW VA-API", start_wall_ms, t_wall_start, send_notifs);
}

static int run_record(const char *opt_out, int fps, int crf, bool want_audio, bool send_notifs) {
    install_signals();
    av_log_set_level(AV_LOG_ERROR);

    /* Serialize startup so rapid Super+R double-press cannot spawn overlapping recorders. */
    int lock_fd = acquire_rec_lock();
    if (lock_fd < 0)
        return 0;

    char out_path[512];
    if (opt_out && opt_out[0]) {
        snprintf(out_path, sizeof(out_path), "%s", opt_out);
    } else {
        const char *home = getenv("HOME");
        const char *vdir = getenv("XDG_VIDEOS_DIR");
        char dir[384];
        if (vdir && vdir[0]) snprintf(dir, sizeof(dir), "%s/Recordings", vdir);
        else snprintf(dir, sizeof(dir), "%s/Videos/Recordings", home ? home : "/tmp");
        char tmp[384];
        snprintf(tmp, sizeof(tmp), "%s", dir);
        for (char *p = tmp + 1; *p; p++) {
            if (*p == '/') { *p = '\0'; mkdir(tmp, 0755); *p = '/'; }
        }
        mkdir(tmp, 0755);
        time_t now = time(NULL);
        struct tm tm_buf;
        struct tm *tm = localtime_r(&now, &tm_buf);
        char stamp[32];
        if (tm) strftime(stamp, sizeof(stamp), "%Y-%m-%d_%H-%M-%S", tm);
        else snprintf(stamp, sizeof(stamp), "%ld", (long)now);
        snprintf(out_path, sizeof(out_path), "%s/rec_%s.mp4", dir, stamp);
    }

    if (getenv("FIOREN_REC_SHM") == NULL) {
        const char *backend = getenv("FIOREN_REC_BACKEND");
        if (!backend || strcmp(backend, "wf") != 0) {
            int gr = run_record_gsr(out_path, fps, want_audio, send_notifs);
            if (gr >= 0) { close(lock_fd); return gr; }
        }
        int vr = run_record_vaapi(out_path, fps, crf, want_audio, send_notifs);
        if (vr >= 0) { close(lock_fd); return vr; }
    }

    Rec r;
    memset(&r, 0, sizeof(r));
    snprintf(r.out_path, sizeof(r.out_path), "%s", out_path);
    r.target_fps = fps > 0 ? fps : 60;
    r.crf = (crf >= 10 && crf <= 35) ? crf : 18;
    r.want_audio = want_audio;
    r.cap_idx = -1;
    r.wl_start_us = -1;
    atomic_init(&r.mono_start_us, 0);
    r.last_cap_pts_us = -1;
    r.last_enc_pts_us = -1;
    pthread_mutex_init(&r.handoff_mtx, NULL);
    pthread_condattr_t cv_attr;
    pthread_condattr_init(&cv_attr);
    pthread_condattr_setclock(&cv_attr, CLOCK_MONOTONIC);
    pthread_cond_init(&r.handoff_cv, &cv_attr);
    pthread_condattr_destroy(&cv_attr);
    pthread_mutex_init(&r.a_mtx, NULL);

    r.dpy = wl_display_connect(NULL);
    if (!r.dpy) {
        fprintf(stderr, "fioren-rec: cannot connect to Wayland display\n");
        if (send_notifs) notify_user(true, 3500, "Recording failed", "Cannot connect to Wayland display");
        close(lock_fd);
        return 1;
    }
    r.reg = wl_display_get_registry(r.dpy);
    wl_registry_add_listener(r.reg, &g_reg_listener, &r);
    wl_display_roundtrip(r.dpy);

    if (!r.shm || !r.output || !r.sc_mgr) {
        fprintf(stderr, "fioren-rec: compositor missing wl_shm / wl_output / wlr-screencopy\n");
        if (send_notifs) notify_user(true, 3500, "Recording failed", "Compositor missing screencopy support");
        if (r.sc_mgr) zwlr_screencopy_manager_v1_destroy(r.sc_mgr);
        if (r.output) wl_output_destroy(r.output);
        if (r.shm) wl_shm_destroy(r.shm);
        if (r.reg) wl_registry_destroy(r.reg);
        wl_display_disconnect(r.dpy);
        close(lock_fd);
        return 1;
    }

    if (pthread_create(&r.enc_thread, NULL, encoder_thread_main, &r) != 0) {
        fprintf(stderr, "fioren-rec: failed to spawn encoder thread\n");
        if (send_notifs) notify_user(true, 3500, "Recording failed", "Encoder thread creation failed");
        zwlr_screencopy_manager_v1_destroy(r.sc_mgr);
        wl_output_destroy(r.output);
        wl_shm_destroy(r.shm);
        wl_registry_destroy(r.reg);
        wl_display_disconnect(r.dpy);
        close(lock_fd);
        return 1;
    }
    r.enc_started = true;

    struct timespec rt_ts;
    clock_gettime(CLOCK_REALTIME, &rt_ts);
    int64_t start_wall_ms = (int64_t)rt_ts.tv_sec * 1000LL + rt_ts.tv_nsec / 1000000LL;
    int64_t t_wall_start = mono_us();

    write_state_file(getpid(), start_wall_ms, r.out_path);
    signal_fioren_bar();

    request_next_frame(&r);
    wl_display_flush(r.dpy);

    if (send_notifs) {
        char body[128];
        snprintf(body, sizeof(body), "%d fps · Press Super+R to stop", r.target_fps);
        notify_user(false, 2200, "Recording started", body);
    }

    int wl_fd = wl_display_get_fd(r.dpy);
    while (!atomic_load_explicit(&g_stop, memory_order_relaxed)) {
        if (!r.frame_pending && r.next_retry_us > 0 && mono_us() >= r.next_retry_us) {
            r.next_retry_us = 0;
            request_next_frame(&r);
        }
        bool wl_fatal = false;
        while (wl_display_prepare_read(r.dpy) != 0) {
            if (wl_display_dispatch_pending(r.dpy) < 0) {
                wl_fatal = true;
                break;
            }
        }
        if (wl_fatal) break;
        if (wl_display_flush(r.dpy) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(r.dpy);
            break;
        }
        int poll_ms = 100;
        if (!r.frame_pending && r.next_retry_us > 0) {
            int64_t rem = (r.next_retry_us - mono_us()) / 1000LL + 2;
            if (rem < 5) rem = 5;
            if (rem < poll_ms) poll_ms = (int)rem;
        }
        struct pollfd pfd = { .fd = wl_fd, .events = POLLIN };
        int pr = poll(&pfd, 1, poll_ms);
        if (pr > 0) {
            if (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                wl_display_cancel_read(r.dpy);
                break;
            }
            if (pfd.revents & POLLIN) {
                if (wl_display_read_events(r.dpy) < 0) break;
                if (wl_display_dispatch_pending(r.dpy) < 0) break;
            } else {
                wl_display_cancel_read(r.dpy);
            }
        } else {
            wl_display_cancel_read(r.dpy);
            if (pr < 0 && errno != EINTR) break;
        }
    }

    remove_state_file();
    signal_fioren_bar();

    if (r.enc_started) {
        pthread_mutex_lock(&r.handoff_mtx);
        r.enc_quit = true;
        pthread_cond_broadcast(&r.handoff_cv);
        pthread_mutex_unlock(&r.handoff_mtx);
        pthread_join(r.enc_thread, NULL);
    }

    if (r.fmt_ctx) {
        if (!(r.fmt_ctx->oformat->flags & AVFMT_NOFILE) && r.fmt_ctx->pb)
            avio_closep(&r.fmt_ctx->pb);
        avformat_free_context(r.fmt_ctx);
    }
    if (r.v_ctx) avcodec_free_context(&r.v_ctx);
    if (r.v_frame) av_frame_free(&r.v_frame);
    if (r.v_pkt) av_packet_free(&r.v_pkt);
    if (r.a_ctx) avcodec_free_context(&r.a_ctx);
    if (r.a_frame) av_frame_free(&r.a_frame);
    if (r.a_pkt) av_packet_free(&r.a_pkt);
    if (r.swr) swr_free(&r.swr);
    free(r.a_ring);

    if (r.cur_frame) zwlr_screencopy_frame_v1_destroy(r.cur_frame);
    for (int i = 0; i < SLOT_COUNT; i++) shm_slot_free(&r.slots[i]);
    if (r.sc_mgr) zwlr_screencopy_manager_v1_destroy(r.sc_mgr);
    if (r.output) wl_output_destroy(r.output);
    if (r.shm) wl_shm_destroy(r.shm);
    if (r.reg) wl_registry_destroy(r.reg);
    if (r.dpy) wl_display_disconnect(r.dpy);
    close(lock_fd);

    double elapsed = (double)(mono_us() - t_wall_start) / 1e6;
    struct stat fst;
    /* Preserve finalized partial recordings when frames were written even if a late
     * error or resolution change stopped the encoder early. */
    bool saved_ok = (r.frames_encoded > 0 && stat(r.out_path, &fst) == 0 && fst.st_size > 0);
    if (saved_ok) {
        const char *base = strrchr(r.out_path, '/');
        base = base ? base + 1 : r.out_path;
        char dbuf[24], sbuf[24], body[256];
        fmt_dur(elapsed, dbuf, sizeof(dbuf));
        fmt_bytes((uint64_t)fst.st_size, sbuf, sizeof(sbuf));
        snprintf(body, sizeof(body), "%.180s · %s · %s", base, dbuf, sbuf);
        if (send_notifs) notify_user(false, 4000, "Recording saved", body);
        return 0;
    } else {
        unlink(r.out_path);
        if (send_notifs) notify_user(true, 4000, "Recording failed", "No video frames were captured");
        return 1;
    }
}

int main(int argc, char **argv) {
    const char *mode = "toggle";
    const char *opt_out = NULL;
    int fps = 60;
    int crf = 18;
    bool want_audio = true;
    bool send_notifs = true;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "toggle") || !strcmp(argv[i], "record") ||
            !strcmp(argv[i], "stop") || !strcmp(argv[i], "status")) {
            mode = argv[i];
        } else if (!strcmp(argv[i], "--no-audio")) {
            want_audio = false;
        } else if (!strcmp(argv[i], "--no-notify")) {
            send_notifs = false;
        } else if (!strcmp(argv[i], "--fps") && i + 1 < argc) {
            fps = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--crf") && i + 1 < argc) {
            crf = atoi(argv[++i]);
        } else if ((!strcmp(argv[i], "-o") || !strcmp(argv[i], "--output")) && i + 1 < argc) {
            opt_out = argv[++i];
        } else if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) {
            printf("Usage: fioren-rec [toggle|record|stop|status] [--fps 60] [--crf 18] [--no-audio] [-o file.mp4]\n");
            return 0;
        }
    }

    if (!strcmp(mode, "status")) {
        pid_t pid = 0;
        int64_t st_ms = 0;
        char fp[512] = "";
        if (read_active_rec(&pid, &st_ms, fp, sizeof(fp))) {
            printf("recording pid=%d file=%s\n", (int)pid, fp);
            return 0;
        }
        printf("idle\n");
        return 1;
    }

    if (!strcmp(mode, "stop")) {
        pid_t pid = 0;
        if (read_active_rec(&pid, NULL, NULL, 0)) {
            kill(pid, SIGTERM);
            for (int i = 0; i < 80 && pid_is_fioren_rec(pid); i++) usleep(50000);
        }
        return 0;
    }

    if (!strcmp(mode, "toggle")) {
        pid_t pid = 0;
        if (read_active_rec(&pid, NULL, NULL, 0)) {
            kill(pid, SIGTERM);
            for (int i = 0; i < 80 && pid_is_fioren_rec(pid); i++) usleep(50000);
            return 0;
        }
        pid_t child = fork();
        if (child < 0) return 1;
        if (child > 0) return 0;
        setsid();
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            dup2(dn, STDIN_FILENO);
            dup2(dn, STDOUT_FILENO);
            dup2(dn, STDERR_FILENO);
            if (dn > 2) close(dn);
        }
        return run_record(opt_out, fps, crf, want_audio, send_notifs);
    }

    return run_record(opt_out, fps, crf, want_audio, send_notifs);
}

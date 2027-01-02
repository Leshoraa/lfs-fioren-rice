/*
 * fioren-numpad — ultra-light pure-C ASUS NumberPad 2.0 daemon
 *
 * Replaces Python asus_touchpad.py (~18 MB RSS + i2ctransfer fork/exec) with
 * a single-threaded, poll()-driven C daemon (~0.2 MB RSS, 0% idle CPU).
 *
 * Hardware verified for Vivobook TN3402QA (ASUE140D:00 04F3:31BC, ux3402za):
 *   - LED transport primary:  /dev/hidraw* HIDIOCSFEATURE(5) report ID 0x0d
 *                             { 0x0d, 0x14, 0x03, bright, 0xad }
 *   - LED transport fallback: /dev/i2c-<bus> I2C_SLAVE_FORCE 0x15
 *                             13-byte I2C-HID SET_REPORT packet
 *   - Virtual keys:           /dev/uinput "Asus Touchpad/Numpad"
 *   - Control socket:         /run/fioren-numpad.sock (root:video 0660)
 *                             Commands: on | off | toggle | status | bright <0|1|2|cycle>
 *   - Signals:                SIGUSR1=off, SIGUSR2=on, SIGHUP=resync LED, SIGTERM/SIGINT=clean exit
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <linux/hidraw.h>
#include <linux/i2c-dev.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define SOCK_PATH           "/run/fioren-numpad.sock"
#define MAX_SLOTS           10
#define I2C_TOUCHPAD_ADDR   0x15
#define TOGGLE_DEBOUNCE_MS  350
#define TOP_OFFSET          0.3
#define CORNER_X_FRAC       0.94
#define CORNER_Y_FRAC       0.09
#define COLS                5
#define ROWS                4

/* Matches asus_touchpad.py: index 0=dim/brightest variant per model; ux3402za uses 0x01. */
static const uint8_t BRIGHT_VAL[3] = { 0x1f, 0x18, 0x01 };

/* Special marker encoded in keymap for '%' (Shift + KEY_5). */
#define KEY_FIOREN_PERCENT  (KEY_MAX + 1)

static const int UX3402ZA_KEYS[ROWS][COLS] = {
    { KEY_KP7, KEY_KP8,   KEY_KP9,     KEY_KPSLASH,    KEY_BACKSPACE },
    { KEY_KP4, KEY_KP5,   KEY_KP6,     KEY_KPASTERISK, KEY_BACKSPACE },
    { KEY_KP1, KEY_KP2,   KEY_KP3,     KEY_KPMINUS,    KEY_FIOREN_PERCENT },
    { KEY_KP0, KEY_KPDOT, KEY_KPENTER, KEY_KPPLUS,     KEY_KPEQUAL },
};

static volatile sig_atomic_t g_stop = 0;
#define SIG_FLAG_OFF    1u
#define SIG_FLAG_ON     2u
#define SIG_FLAG_RESYNC 4u
static _Atomic unsigned int g_sig_flags = 0;
static int g_sig_pipe[2] = { -1, -1 };

static bool g_start_on = false;
static bool g_raw_percent = false;
static bool g_verbose = false;
static int  g_bright_idx = 2; /* 0x01 — ux3402za default */

typedef struct {
    char event_path[64];
    char hidraw_path[264];
    int  i2c_bus;
    int  tp_fd;
    int  uinput_fd;
    int  sock_fd;
    int  minx, maxx;
    int  miny, maxy;
    bool grabbed;
    bool numlock;
    bool prev_numlock_valid;
    bool prev_numlock_state;
    bool ignore_until_lift;
    int  active_key;          /* 0 = none, else linux keycode or KEY_FIOREN_PERCENT */
    long long last_toggle_ms;
    /* Multitouch Type-B state (or single-touch fallback when !is_mt) */
    bool is_mt;
    int  cur_slot;
    int  slot_id[MAX_SLOTS];
    int  slot_x[MAX_SLOTS];
    int  slot_y[MAX_SLOTS];
    bool slot_new[MAX_SLOTS];
    bool had_multi;
    int  last_st_x, last_st_y;
    bool st_touch_down;
    bool st_touch_new;
} State;

static void on_signal(int sig) {
    int saved = errno;
    if (sig == SIGINT || sig == SIGTERM)
        g_stop = 1;
    else if (sig == SIGUSR1)
        atomic_fetch_or(&g_sig_flags, SIG_FLAG_OFF);
    else if (sig == SIGUSR2)
        atomic_fetch_or(&g_sig_flags, SIG_FLAG_ON);
    else if (sig == SIGHUP)
        atomic_fetch_or(&g_sig_flags, SIG_FLAG_RESYNC);
    if (g_sig_pipe[1] >= 0) {
        char b = 1;
        ssize_t w = write(g_sig_pipe[1], &b, 1);
        (void)w;
    }
    errno = saved;
}

static long long mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static void log_msg(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    va_end(ap);
}

static bool read_small_file(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0)
        return false;
    buf[n] = '\0';
    return true;
}

/* ==================== Device Discovery ==================== */

static void find_hidraw_for_i2c_bus(int bus, char *out, size_t cap) {
    out[0] = '\0';
    char needle[32];
    snprintf(needle, sizeof(needle), "/i2c-%d/i2c-", bus);
    DIR *d = opendir("/sys/class/hidraw");
    if (!d)
        return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "hidraw", 6) != 0)
            continue;
        char link_path[PATH_MAX], real_path[PATH_MAX];
        snprintf(link_path, sizeof(link_path), "/sys/class/hidraw/%s/device", de->d_name);
        if (!realpath(link_path, real_path))
            continue;
        if (strstr(real_path, needle) != NULL &&
            (strstr(real_path, "ASUE") != NULL || strstr(real_path, "ELAN") != NULL)) {
            int n = snprintf(out, cap, "/dev/%s", de->d_name);
            if (n >= 0 && (size_t)n < cap)
                break;
            out[0] = '\0';
        }
    }
    closedir(d);
}

static bool detect_touchpad(State *st) {
    FILE *fp = fopen("/proc/bus/input/devices", "r");
    if (!fp)
        return false;

    char line[512];
    bool in_tp = false;
    int bus = -1;
    int event_num = -1;
    bool found = false;

    while (fgets(line, sizeof(line), fp)) {
        if (line[0] == '\n') {
            if (in_tp && event_num >= 0 && bus >= 0) {
                found = true;
                break;
            }
            in_tp = false;
            bus = -1;
            event_num = -1;
            continue;
        }
        if (strncmp(line, "N: Name=", 8) == 0) {
            if ((strstr(line, "ASUE") || strstr(line, "ELAN")) && strstr(line, "Touchpad"))
                in_tp = true;
        } else if (in_tp && strncmp(line, "S: Sysfs=", 9) == 0) {
            const char *p = strstr(line, "/i2c-");
            if (p) {
                p += 5;
                if (isdigit((unsigned char)*p))
                    bus = (int)strtol(p, NULL, 10);
            }
        } else if (in_tp && strncmp(line, "H: Handlers=", 12) == 0) {
            const char *p = strstr(line, "event");
            if (p) {
                p += 5;
                if (isdigit((unsigned char)*p))
                    event_num = (int)strtol(p, NULL, 10);
            }
        }
    }
    fclose(fp);

    if (!found && in_tp && event_num >= 0 && bus >= 0)
        found = true;
    if (!found)
        return false;

    snprintf(st->event_path, sizeof(st->event_path), "/dev/input/event%d", event_num);
    st->i2c_bus = bus;
    find_hidraw_for_i2c_bus(bus, st->hidraw_path, sizeof(st->hidraw_path));
    return true;
}

/* ==================== LED Control (hidraw primary, i2c-dev fallback) ==================== */

static bool led_send_hidraw(const State *st, uint8_t val) {
    if (st->hidraw_path[0] == '\0')
        return false;
    int fd = open(st->hidraw_path, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    /* Matches ASUE140D report_descriptor ID 0x0d (4 payload bytes) */
    uint8_t buf[5] = { 0x0d, 0x14, 0x03, val, 0xad };
    int rc = ioctl(fd, HIDIOCSFEATURE(sizeof(buf)), buf);
    int saved = errno;
    close(fd);
    if (rc < 0) {
        if (g_verbose)
            log_msg("fioren-numpad: hidraw HIDIOCSFEATURE failed on %s: %s", st->hidraw_path, strerror(saved));
        return false;
    }
    return true;
}

static bool led_send_i2c(const State *st, uint8_t val) {
    if (st->i2c_bus < 0)
        return false;
    char dev[32];
    snprintf(dev, sizeof(dev), "/dev/i2c-%d", st->i2c_bus);
    int fd = open(dev, O_RDWR | O_CLOEXEC);
    if (fd < 0)
        return false;
    if (ioctl(fd, I2C_SLAVE_FORCE, I2C_TOUCHPAD_ADDR) < 0) {
        close(fd);
        return false;
    }
    uint8_t pkt[13] = {
        0x05, 0x00, 0x3d, 0x03, 0x06, 0x00, 0x07, 0x00,
        0x0d, 0x14, 0x03, val, 0xad
    };
    ssize_t n = write(fd, pkt, sizeof(pkt));
    int saved = errno;
    close(fd);
    if (n != (ssize_t)sizeof(pkt)) {
        if (g_verbose)
            log_msg("fioren-numpad: i2c write failed on %s: %s", dev, strerror(saved));
        return false;
    }
    return true;
}

static bool hidraw_matches_i2c_bus(const char *hidraw_path, int bus) {
    if (!hidraw_path || strncmp(hidraw_path, "/dev/hidraw", 11) != 0 || bus < 0)
        return false;
    char link_path[PATH_MAX], real_path[PATH_MAX], needle[32];
    snprintf(link_path, sizeof(link_path), "/sys/class/hidraw/%s/device", hidraw_path + 5);
    if (!realpath(link_path, real_path))
        return false;
    snprintf(needle, sizeof(needle), "/i2c-%d/i2c-", bus);
    return strstr(real_path, needle) != NULL &&
           (strstr(real_path, "ASUE") != NULL || strstr(real_path, "ELAN") != NULL);
}

static void set_numpad_led(State *st, bool on) {
    uint8_t val = on ? BRIGHT_VAL[g_bright_idx] : 0x00;
    /* Always verify hidraw identity so post-resume minor shifts never hit the wrong HID device. */
    if (!hidraw_matches_i2c_bus(st->hidraw_path, st->i2c_bus))
        find_hidraw_for_i2c_bus(st->i2c_bus, st->hidraw_path, sizeof(st->hidraw_path));
    if (led_send_hidraw(st, val))
        return;
    if (led_send_i2c(st, val))
        return;
    log_msg("fioren-numpad: warning: unable to set LED (hidraw=%s, i2c-%d)",
            st->hidraw_path[0] ? st->hidraw_path : "none", st->i2c_bus);
}

/* ==================== NumLock LED inspection & uinput ==================== */

static int read_system_numlock(void) {
    DIR *d = opendir("/sys/class/leds");
    if (!d)
        return -1;
    struct dirent *de;
    int res = -1;
    while ((de = readdir(d)) != NULL) {
        size_t len = strlen(de->d_name);
        if (len < 9 || strcmp(de->d_name + len - 9, "::numlock") != 0)
            continue;
        /* Prefer main i8042 keyboard LED if present. */
        char dev_link[PATH_MAX], real_dev[PATH_MAX];
        snprintf(dev_link, sizeof(dev_link), "/sys/class/leds/%s", de->d_name);
        bool is_i8042 = realpath(dev_link, real_dev) && strstr(real_dev, "i8042") != NULL;
        char br_path[PATH_MAX], buf[16];
        snprintf(br_path, sizeof(br_path), "/sys/class/leds/%s/brightness", de->d_name);
        if (read_small_file(br_path, buf, sizeof(buf))) {
            int v = atoi(buf) ? 1 : 0;
            res = v;
            if (is_i8042)
                break;
        }
    }
    closedir(d);
    return res;
}

static void emit(int fd, uint16_t type, uint16_t code, int32_t value) {
    struct input_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.type = type;
    ev.code = code;
    ev.value = value;
    for (int tries = 0; tries < 5; tries++) {
        ssize_t w = write(fd, &ev, sizeof(ev));
        if (w == (ssize_t)sizeof(ev)) return;
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            struct pollfd p = { .fd = fd, .events = POLLOUT };
            poll(&p, 1, 2);
            continue;
        }
        break;
    }
}

static void emit_key(int fd, int code, bool down) {
    if (fd < 0 || code <= 0)
        return;
    if (code == KEY_FIOREN_PERCENT && !g_raw_percent) {
        if (down) {
            emit(fd, EV_KEY, KEY_LEFTSHIFT, 1);
            emit(fd, EV_SYN, SYN_REPORT, 0);
            emit(fd, EV_KEY, KEY_5, 1);
            emit(fd, EV_SYN, SYN_REPORT, 0);
        } else {
            emit(fd, EV_KEY, KEY_5, 0);
            emit(fd, EV_SYN, SYN_REPORT, 0);
            emit(fd, EV_KEY, KEY_LEFTSHIFT, 0);
            emit(fd, EV_SYN, SYN_REPORT, 0);
        }
        return;
    }
    int k = (code == KEY_FIOREN_PERCENT) ? KEY_5 : code;
    emit(fd, EV_KEY, (uint16_t)k, down ? 1 : 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

static void tap_numlock(int fd) {
    emit(fd, EV_KEY, KEY_NUMLOCK, 1);
    emit(fd, EV_SYN, SYN_REPORT, 0);
    emit(fd, EV_KEY, KEY_NUMLOCK, 0);
    emit(fd, EV_SYN, SYN_REPORT, 0);
}

static int create_uinput(void) {
    int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        log_msg("fioren-numpad: cannot open /dev/uinput: %s (is uinput module loaded?)", strerror(errno));
        return -1;
    }
    ioctl(fd, UI_SET_EVBIT, EV_KEY);
    ioctl(fd, UI_SET_KEYBIT, KEY_LEFTSHIFT);
    ioctl(fd, UI_SET_KEYBIT, KEY_NUMLOCK);
    ioctl(fd, UI_SET_KEYBIT, KEY_CALC);
    ioctl(fd, UI_SET_KEYBIT, KEY_5);

    for (int r = 0; r < ROWS; r++) {
        for (int c = 0; c < COLS; c++) {
            int k = UX3402ZA_KEYS[r][c];
            if (k != KEY_FIOREN_PERCENT)
                ioctl(fd, UI_SET_KEYBIT, k);
        }
    }

    struct uinput_setup us;
    memset(&us, 0, sizeof(us));
    us.id.bustype = BUS_VIRTUAL;
    snprintf(us.name, sizeof(us.name), "Asus Touchpad/Numpad");
    if (ioctl(fd, UI_DEV_SETUP, &us) < 0 || ioctl(fd, UI_DEV_CREATE) < 0) {
        log_msg("fioren-numpad: uinput setup failed: %s", strerror(errno));
        close(fd);
        return -1;
    }
    return fd;
}

static void set_grab(State *st, bool grab) {
    if (st->tp_fd < 0 || st->grabbed == grab)
        return;
    if (ioctl(st->tp_fd, EVIOCGRAB, grab ? 1 : 0) == 0)
        st->grabbed = grab;
    else if (g_verbose)
        log_msg("fioren-numpad: EVIOCGRAB(%d) failed: %s", grab ? 1 : 0, strerror(errno));
}

static void release_active_key(State *st) {
    if (st->active_key) {
        emit_key(st->uinput_fd, st->active_key, false);
        st->active_key = 0;
    }
}

static void set_numpad_active(State *st, bool active, bool from_corner_tap) {
    if (st->numlock == active)
        return;
    st->numlock = active;
    st->last_toggle_ms = mono_ms();

    if (active) {
        int nl = read_system_numlock();
        if (nl >= 0) {
            st->prev_numlock_valid = true;
            st->prev_numlock_state = (nl == 1);
            if (!st->prev_numlock_state)
                tap_numlock(st->uinput_fd);
        } else {
            st->prev_numlock_valid = false;
            tap_numlock(st->uinput_fd);
        }
        set_grab(st, true);
        set_numpad_led(st, true);
        if (from_corner_tap)
            st->ignore_until_lift = true;
    } else {
        release_active_key(st);
        set_grab(st, false);
        set_numpad_led(st, false);
        if (st->prev_numlock_valid) {
            int nl = read_system_numlock();
            if (nl >= 0 && (nl == 1) != st->prev_numlock_state)
                tap_numlock(st->uinput_fd);
            st->prev_numlock_valid = false;
        } else {
            tap_numlock(st->uinput_fd);
        }
        if (from_corner_tap)
            st->ignore_until_lift = true;
    }
    if (g_verbose)
        log_msg("fioren-numpad: state -> %s", active ? "on" : "off");
}

/* ==================== Touchpad Open / Sync ==================== */

static void sync_mt_slot(State *st) {
    if (!st->is_mt || st->tp_fd < 0) {
        st->cur_slot = 0;
        return;
    }
    struct input_absinfo sinfo;
    if (ioctl(st->tp_fd, EVIOCGABS(ABS_MT_SLOT), &sinfo) == 0) {
        if (sinfo.value >= 0 && sinfo.value < MAX_SLOTS)
            st->cur_slot = sinfo.value;
        else
            st->cur_slot = -1;
    } else {
        st->cur_slot = 0;
    }
}

static void reset_slots(State *st) {
    st->cur_slot = 0;
    st->had_multi = false;
    st->st_touch_down = false;
    st->st_touch_new = false;
    for (int i = 0; i < MAX_SLOTS; i++) {
        st->slot_id[i] = -1;
        st->slot_x[i] = 0;
        st->slot_y[i] = 0;
        st->slot_new[i] = false;
    }
}

static bool open_touchpad(State *st) {
    if (!detect_touchpad(st))
        return false;
    int fd = open(st->event_path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0)
        return false;

    struct input_absinfo ax, ay;
    bool is_mt = true;
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) < 0 ||
        ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) < 0 ||
        ax.maximum <= ax.minimum || ay.maximum <= ay.minimum) {
        is_mt = false;
        if (ioctl(fd, EVIOCGABS(ABS_X), &ax) < 0 ||
            ioctl(fd, EVIOCGABS(ABS_Y), &ay) < 0 ||
            ax.maximum <= ax.minimum || ay.maximum <= ay.minimum) {
            close(fd);
            return false;
        }
    }
    st->tp_fd = fd;
    st->is_mt = is_mt;
    st->minx = ax.minimum;
    st->maxx = ax.maximum;
    st->miny = ay.minimum;
    st->maxy = ay.maximum;
    st->grabbed = false;
    reset_slots(st);
    sync_mt_slot(st);
    if (g_verbose)
        log_msg("fioren-numpad: opened %s (i2c-%d, hidraw=%s, max=%dx%d, mt=%d)",
                st->event_path, st->i2c_bus,
                st->hidraw_path[0] ? st->hidraw_path : "none",
                st->maxx, st->maxy, (int)st->is_mt);
    return true;
}

static void close_touchpad(State *st) {
    release_active_key(st);
    if (st->tp_fd >= 0) {
        set_grab(st, false);
        close(st->tp_fd);
        st->tp_fd = -1;
    }
    reset_slots(st);
}

static void process_syn(State *st) {
    int count = 0;
    int active_slot = -1;
    bool any_new = false;

    for (int i = 0; i < MAX_SLOTS; i++) {
        if (st->slot_id[i] >= 0) {
            count++;
            if (active_slot < 0)
                active_slot = i;
            if (st->slot_new[i])
                any_new = true;
        }
    }

    if (count > 1)
        st->had_multi = true;

    if (count == 0) {
        release_active_key(st);
        st->ignore_until_lift = false;
        st->had_multi = false;
        st->st_touch_new = false;
        for (int i = 0; i < MAX_SLOTS; i++)
            st->slot_new[i] = false;
        return;
    }

    if (st->ignore_until_lift || count != 1 || st->had_multi || !any_new || active_slot < 0) {
        for (int i = 0; i < MAX_SLOTS; i++)
            st->slot_new[i] = false;
        return;
    }

    int x = st->slot_x[active_slot];
    int y = st->slot_y[active_slot];
    st->slot_new[active_slot] = false;

    double nx = (double)(x - st->minx) / (double)(st->maxx - st->minx + 1);
    double ny = (double)(y - st->miny) / (double)(st->maxy - st->miny + 1);

    if (nx > CORNER_X_FRAC && ny < CORNER_Y_FRAC) {
        long long now = mono_ms();
        if (now - st->last_toggle_ms >= TOGGLE_DEBOUNCE_MS)
            set_numpad_active(st, !st->numlock, true);
        return;
    }

    if (!st->numlock || st->active_key)
        return;

    int col = (int)floor((double)COLS * nx);
    int row = (int)floor((double)ROWS * ny - TOP_OFFSET);
    if (col < 0 || col >= COLS || row < 0 || row >= ROWS)
        return;

    st->active_key = UX3402ZA_KEYS[row][col];
    emit_key(st->uinput_fd, st->active_key, true);
}

static bool read_touchpad_events(State *st) {
    struct input_event evs[64];
    for (;;) {
        ssize_t n = read(st->tp_fd, evs, sizeof(evs));
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK)
                return true;
            if (errno == EINTR)
                continue;
            return false; /* ENODEV / EIO — reopen */
        }
        if (n == 0)
            return false;
        size_t cnt = (size_t)n / sizeof(evs[0]);
        for (size_t i = 0; i < cnt; i++) {
            const struct input_event *e = &evs[i];
            if (e->type == EV_ABS) {
                switch (e->code) {
                case ABS_MT_SLOT:
                    if (e->value >= 0 && e->value < MAX_SLOTS)
                        st->cur_slot = e->value;
                    else
                        st->cur_slot = -1; /* Out-of-range slot: ignore subsequent MT events */
                    break;
                case ABS_MT_TRACKING_ID:
                    if (st->cur_slot < 0 || st->cur_slot >= MAX_SLOTS)
                        break;
                    if (e->value >= 0) {
                        bool was_down = (st->slot_id[st->cur_slot] >= 0);
                        st->slot_id[st->cur_slot] = e->value;
                        if (!was_down)
                            st->slot_new[st->cur_slot] = true;
                    } else {
                        st->slot_id[st->cur_slot] = -1;
                        st->slot_new[st->cur_slot] = false;
                    }
                    break;
                case ABS_MT_POSITION_X:
                    if (st->cur_slot >= 0 && st->cur_slot < MAX_SLOTS)
                        st->slot_x[st->cur_slot] = e->value;
                    break;
                case ABS_MT_POSITION_Y:
                    if (st->cur_slot >= 0 && st->cur_slot < MAX_SLOTS)
                        st->slot_y[st->cur_slot] = e->value;
                    break;
                case ABS_X:
                    if (!st->is_mt) {
                        st->last_st_x = e->value;
                        st->slot_x[0] = e->value;
                    }
                    break;
                case ABS_Y:
                    if (!st->is_mt) {
                        st->last_st_y = e->value;
                        st->slot_y[0] = e->value;
                    }
                    break;
                default:
                    break;
                }
            } else if (e->type == EV_KEY && !st->is_mt && e->code == BTN_TOUCH) {
                if (e->value > 0) {
                    if (!st->st_touch_down) {
                        st->st_touch_down = true;
                        st->slot_id[0] = 1;
                        st->slot_new[0] = true;
                    }
                } else {
                    st->st_touch_down = false;
                    st->slot_id[0] = -1;
                    st->slot_new[0] = false;
                }
            } else if (e->type == EV_SYN) {
                if (e->code == SYN_DROPPED) {
                    release_active_key(st);
                    reset_slots(st);
                    sync_mt_slot(st);
                    st->ignore_until_lift = false;
                } else if (e->code == SYN_REPORT) {
                    process_syn(st);
                }
            }
        }
    }
}

/* ==================== Control Socket ==================== */

static int open_control_socket(void) {
    unlink(SOCK_PATH);
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        log_msg("fioren-numpad: socket() failed: %s", strerror(errno));
        return -1;
    }
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", SOCK_PATH);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 8) != 0) {
        log_msg("fioren-numpad: bind/listen %s failed: %s", SOCK_PATH, strerror(errno));
        close(fd);
        return -1;
    }
    struct group *vg = getgrnam("video");
    if (vg) {
        if (chown(SOCK_PATH, 0, vg->gr_gid) != 0)
            log_msg("fioren-numpad: chown(%s) warning: %s", SOCK_PATH, strerror(errno));
    }
    chmod(SOCK_PATH, 0660);
    return fd;
}

static void handle_client(State *st) {
    /* Bounded non-blocking accept + tight total budget so a stalled video-group
     * client can never starve touchpad input or shutdown signals. */
    long long total_deadline = mono_ms() + 100;
    for (int served = 0; served < 8 && !g_stop; served++) {
        if (mono_ms() >= total_deadline)
            return;
        int cfd = accept4(st->sock_fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
        if (cfd < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        char buf[64];
        size_t got = 0;
        long long deadline = mono_ms() + 40;
        if (deadline > total_deadline) deadline = total_deadline;
        while (got + 1 < sizeof(buf) && !g_stop) {
            long long rem = deadline - mono_ms();
            if (rem <= 0)
                break;
            struct pollfd cpfd = { .fd = cfd, .events = POLLIN };
            int pr = poll(&cpfd, 1, (int)rem);
            if (pr <= 0) {
                if (pr < 0 && errno == EINTR)
                    continue;
                break;
            }
            if (!(cpfd.revents & POLLIN))
                break;
            ssize_t r = read(cfd, buf + got, sizeof(buf) - 1 - got);
            if (r <= 0)
                break;
            got += (size_t)r;
            if (memchr(buf, '\n', got) != NULL)
                break;
        }
        if (got > 0) {
            buf[got] = '\0';
            size_t n = got;
            while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' '))
                buf[--n] = '\0';

            char resp[64];
            if (strcmp(buf, "on") == 0) {
                set_numpad_active(st, true, false);
                snprintf(resp, sizeof(resp), "%s\n", st->numlock ? "on" : "off");
            } else if (strcmp(buf, "off") == 0) {
                set_numpad_active(st, false, false);
                snprintf(resp, sizeof(resp), "%s\n", st->numlock ? "on" : "off");
            } else if (strcmp(buf, "toggle") == 0) {
                set_numpad_active(st, !st->numlock, false);
                snprintf(resp, sizeof(resp), "%s\n", st->numlock ? "on" : "off");
            } else if (strcmp(buf, "status") == 0) {
                snprintf(resp, sizeof(resp), "%s\n", st->numlock ? "on" : "off");
            } else if (strncmp(buf, "bright ", 7) == 0) {
                const char *arg = buf + 7;
                if (strcmp(arg, "cycle") == 0)
                    g_bright_idx = (g_bright_idx + 1) % 3;
                else {
                    int idx = atoi(arg);
                    if (idx < 0) idx = 0;
                    if (idx > 2) idx = 2;
                    g_bright_idx = idx;
                }
                if (st->numlock)
                    set_numpad_led(st, true);
                snprintf(resp, sizeof(resp), "level %d (0x%02x)\n", g_bright_idx, BRIGHT_VAL[g_bright_idx]);
            } else {
                snprintf(resp, sizeof(resp), "err\n");
            }
            size_t rlen = strlen(resp);
            ssize_t w = send(cfd, resp, rlen, MSG_NOSIGNAL | MSG_DONTWAIT);
            (void)w;
        }
        close(cfd);
    }
}

static void parse_args(int argc, char **argv) {
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--start-on") == 0)
            g_start_on = true;
        else if (strcmp(argv[i], "--start-off") == 0)
            g_start_on = false;
        else if (strcmp(argv[i], "--raw-percent") == 0)
            g_raw_percent = true;
        else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0)
            g_verbose = true;
        else if (strcmp(argv[i], "--bright") == 0 && i + 1 < argc) {
            int idx = atoi(argv[++i]);
            g_bright_idx = (idx < 0) ? 0 : (idx > 2 ? 2 : idx);
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            fprintf(stderr,
                "Usage: fioren-numpad [--start-on|--start-off] [--bright 0|1|2] [--raw-percent] [-v]\n");
            exit(0);
        }
    }
}

int main(int argc, char **argv) {
    parse_args(argc, argv);

    if (pipe2(g_sig_pipe, O_CLOEXEC | O_NONBLOCK) != 0) {
        g_sig_pipe[0] = -1;
        g_sig_pipe[1] = -1;
    }

    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGUSR1, &sa, NULL);
    sigaction(SIGUSR2, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);

    State st;
    memset(&st, 0, sizeof(st));
    st.i2c_bus = -1;
    st.tp_fd = -1;
    st.uinput_fd = -1;
    st.sock_fd = -1;
    reset_slots(&st);

    /* Wait up to 5s during early boot for touchpad & /dev/uinput */
    for (int tries = 0; tries < 50 && !g_stop; tries++) {
        if (st.uinput_fd < 0)
            st.uinput_fd = create_uinput();
        if (st.tp_fd < 0)
            open_touchpad(&st);
        if (st.uinput_fd >= 0 && st.tp_fd >= 0)
            break;
        struct timespec ts = { 0, 100 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }

    if (st.uinput_fd < 0) {
        log_msg("fioren-numpad: exiting — /dev/uinput unavailable");
        close_touchpad(&st);
        return 1;
    }

    st.sock_fd = open_control_socket();
    if (g_start_on && st.tp_fd >= 0)
        set_numpad_active(&st, true, false);
    else if (st.tp_fd >= 0)
        set_numpad_led(&st, false);

    int retry_ms = 500;
    while (!g_stop) {
        unsigned int flags = atomic_exchange(&g_sig_flags, 0);
        if (flags & SIG_FLAG_OFF)
            set_numpad_active(&st, false, false);
        if (flags & SIG_FLAG_ON)
            set_numpad_active(&st, true, false);
        if (flags & SIG_FLAG_RESYNC) {
            /* Post-resume resync: release any stuck key/finger slots, re-verify hidraw, re-apply LED. */
            if (st.active_key) {
                emit_key(st.uinput_fd, st.active_key, false);
                st.active_key = 0;
            }
            reset_slots(&st);
            st.ignore_until_lift = false;
            st.hidraw_path[0] = '\0';
            if (st.tp_fd >= 0) {
                find_hidraw_for_i2c_bus(st.i2c_bus, st.hidraw_path, sizeof(st.hidraw_path));
                set_numpad_led(&st, st.numlock);
            }
        }

        if (st.tp_fd < 0) {
            /* Keep serving control socket and signal wakeups while backing off touchpad retries. */
            struct pollfd pfds[2];
            int npfds = 0;
            int sock_idx = -1, sig_idx = -1;
            if (st.sock_fd >= 0) {
                sock_idx = npfds;
                pfds[npfds].fd = st.sock_fd;
                pfds[npfds].events = POLLIN;
                npfds++;
            }
            if (g_sig_pipe[0] >= 0) {
                sig_idx = npfds;
                pfds[npfds].fd = g_sig_pipe[0];
                pfds[npfds].events = POLLIN;
                npfds++;
            }
            poll(pfds, (nfds_t)npfds, retry_ms);
            if (sig_idx >= 0 && (pfds[sig_idx].revents & POLLIN)) {
                char drain[32];
                while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {}
                retry_ms = 500;
            }
            if (sock_idx >= 0 && (pfds[sock_idx].revents & POLLIN))
                handle_client(&st);
            if (!g_stop && open_touchpad(&st)) {
                retry_ms = 500;
                if (st.numlock)
                    set_grab(&st, true);
                set_numpad_led(&st, st.numlock);
            } else if (retry_ms < 5000) {
                retry_ms *= 2;
                if (retry_ms > 5000) retry_ms = 5000;
            }
            continue;
        }
        retry_ms = 500;

        struct pollfd pfds[3];
        int npfds = 0;
        pfds[npfds].fd = st.tp_fd;
        pfds[npfds].events = POLLIN;
        npfds++;
        int sock_idx = -1, sig_idx = -1;
        if (st.sock_fd >= 0) {
            sock_idx = npfds;
            pfds[npfds].fd = st.sock_fd;
            pfds[npfds].events = POLLIN;
            npfds++;
        }
        if (g_sig_pipe[0] >= 0) {
            sig_idx = npfds;
            pfds[npfds].fd = g_sig_pipe[0];
            pfds[npfds].events = POLLIN;
            npfds++;
        }

        int rc = poll(pfds, (nfds_t)npfds, -1);
        if (rc < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (sig_idx >= 0 && (pfds[sig_idx].revents & POLLIN)) {
            char drain[32];
            while (read(g_sig_pipe[0], drain, sizeof(drain)) > 0) {}
        }
        if (pfds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            if (!read_touchpad_events(&st)) {
                log_msg("fioren-numpad: touchpad disconnected, will retry");
                close_touchpad(&st);
            }
        }
        if (sock_idx >= 0 && (pfds[sock_idx].revents & POLLIN))
            handle_client(&st);
    }

    /* Clean shutdown: ungrab, LED off, restore NumLock, destroy uinput & socket */
    if (st.numlock)
        set_numpad_active(&st, false, false);
    else if (st.tp_fd >= 0)
        set_numpad_led(&st, false);
    close_touchpad(&st);
    if (st.uinput_fd >= 0) {
        ioctl(st.uinput_fd, UI_DEV_DESTROY);
        close(st.uinput_fd);
    }
    if (st.sock_fd >= 0) {
        close(st.sock_fd);
        unlink(SOCK_PATH);
    }
    if (g_sig_pipe[0] >= 0) close(g_sig_pipe[0]);
    if (g_sig_pipe[1] >= 0) close(g_sig_pipe[1]);
    return 0;
}

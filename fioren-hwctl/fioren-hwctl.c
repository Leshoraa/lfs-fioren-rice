/*
 * fioren-hwctl — lightweight rootless ASUS Vivobook hardware control CLI
 *
 * Controls:
 *   kbd   up | down | cycle | set <0..max> | get | restore
 *   touch on | off  | toggle | status | restore
 *   numpad on | off | toggle | status | bright <0|1|2|cycle>
 *
 * Options:
 *   -q, --quiet   Suppress desktop notifications (for boot/resume hooks)
 *
 * Zero shell spawning for sysfs/socket I/O; notifications run asynchronously
 * via notify-send only when a Wayland/DBus session is present.
 */

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define KBD_LEDS_DIR        "/sys/class/leds"
#define KBD_STATE_FILE      "/etc/fioren-kbd-backlight"

#define I2C_DEV_DIR         "/sys/bus/i2c/devices"
#define I2C_HID_DRV_DIR     "/sys/bus/i2c/drivers/i2c_hid_acpi"
#define TOUCH_STATE_FILE    "/etc/fioren-touchscreen"
#define TOUCH_COOLDOWN_MS   350

#define NUMPAD_SOCK_PATH    "/run/fioren-numpad.sock"
#define NUMPAD_PID_FILE     "/run/fioren-numpad.pid"

static bool g_quiet = false;

static long long mono_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (long long)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL;
}

static bool read_line(const char *path, char *buf, size_t cap) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0)
        return false;
    buf[n] = '\0';
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' || buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = '\0';
    return n > 0;
}

static bool read_int_file(const char *path, int *out) {
    char buf[64];
    if (!read_line(path, buf, sizeof(buf)))
        return false;
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf || *end != '\0' || v < INT_MIN || v > INT_MAX)
        return false;
    *out = (int)v;
    return true;
}

static bool write_str_file(const char *path, const char *s) {
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    size_t len = strlen(s);
    ssize_t n = write(fd, s, len);
    int saved = errno;
    close(fd);
    errno = saved;
    return n == (ssize_t)len;
}

static void save_state_file(const char *path, const char *val) {
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0664);
    if (fd < 0)
        return;
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%s\n", val);
    if (n > 0 && n < (int)sizeof(buf)) {
        ssize_t w = write(fd, buf, (size_t)n);
        (void)w;
    }
    close(fd);
}

static bool debounce_ok(const char *tag, long long cooldown_ms) {
    char path[128];
    snprintf(path, sizeof(path), "/tmp/.fioren-hwctl-%s.%lu", tag, (unsigned long)getuid());
    long long now = mono_ms();
    char buf[64];
    if (read_line(path, buf, sizeof(buf))) {
        char *end = NULL;
        long long prev = strtoll(buf, &end, 10);
        if (end != buf && now >= prev && (now - prev) < cooldown_ms)
            return false;
    }
    snprintf(buf, sizeof(buf), "%lld\n", now);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t w = write(fd, buf, strlen(buf));
        (void)w;
        close(fd);
    }
    return true;
}

static void notify_osd(const char *sync_id, const char *icon, const char *title, const char *body) {
    if (g_quiet)
        return;
    if (!getenv("WAYLAND_DISPLAY") && !getenv("DBUS_SESSION_BUS_ADDRESS"))
        return;
    pid_t pid = fork();
    if (pid != 0)
        return;
    /* Detach child so parent exits immediately and init reaps it. */
    if (setsid() >= 0) {
        int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2)
                close(devnull);
        }
    }
    if (fork() != 0)
        _exit(0);
    char hint[128];
    snprintf(hint, sizeof(hint), "string:x-canonical-private-synchronous:%s", sync_id);
    char *const argv[] = {
        "notify-send",
        "-u", "low",
        "-t", "1600",
        "-a", "ASUS",
        "-i", (char *)icon,
        "-h", hint,
        (char *)title,
        (char *)body,
        NULL
    };
    execvp("notify-send", argv);
    _exit(127);
}

/* ==================== Keyboard Backlight ==================== */

static bool find_kbd_led(char *br_path, size_t br_cap, char *max_path, size_t max_cap) {
    /* Fast path for ASUS laptops */
    const char *pref = KBD_LEDS_DIR "/asus::kbd_backlight/brightness";
    const char *pref_max = KBD_LEDS_DIR "/asus::kbd_backlight/max_brightness";
    if (access(pref, F_OK) == 0 && access(pref_max, F_OK) == 0) {
        snprintf(br_path, br_cap, "%s", pref);
        snprintf(max_path, max_cap, "%s", pref_max);
        return true;
    }
    DIR *d = opendir(KBD_LEDS_DIR);
    if (!d)
        return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.')
            continue;
        size_t len = strlen(de->d_name);
        if (len < 13 || strcmp(de->d_name + len - 13, "kbd_backlight") != 0)
            continue;
        snprintf(br_path, br_cap, "%s/%s/brightness", KBD_LEDS_DIR, de->d_name);
        snprintf(max_path, max_cap, "%s/%s/max_brightness", KBD_LEDS_DIR, de->d_name);
        if (access(br_path, F_OK) == 0 && access(max_path, F_OK) == 0) {
            found = true;
            break;
        }
    }
    closedir(d);
    return found;
}

static int cmd_kbd(int argc, char **argv) {
    const char *op = (argc > 0) ? argv[0] : "get";
    char br_path[PATH_MAX], max_path[PATH_MAX];
    if (!find_kbd_led(br_path, sizeof(br_path), max_path, sizeof(max_path))) {
        fprintf(stderr, "fioren-hwctl: no *kbd_backlight LED found\n");
        return 1;
    }
    int cur = 0, mx = 0;
    if (!read_int_file(br_path, &cur) || !read_int_file(max_path, &mx) || mx <= 0) {
        fprintf(stderr, "fioren-hwctl: cannot read %s\n", br_path);
        return 1;
    }
    if (strcmp(op, "get") == 0) {
        printf("%d/%d\n", cur, mx);
        return 0;
    }

    int target = cur;
    if (strcmp(op, "up") == 0) {
        target = (cur < mx) ? cur + 1 : mx;
    } else if (strcmp(op, "down") == 0) {
        target = (cur > 0) ? cur - 1 : 0;
    } else if (strcmp(op, "cycle") == 0) {
        target = (cur >= mx) ? 0 : cur + 1;
    } else if (strcmp(op, "off") == 0) {
        target = 0;
    } else if (strcmp(op, "set") == 0) {
        if (argc < 2) {
            fprintf(stderr, "usage: fioren-hwctl kbd set <0..%d>\n", mx);
            return 2;
        }
        char *end = NULL;
        long v = strtol(argv[1], &end, 10);
        if (end == argv[1] || *end != '\0') {
            fprintf(stderr, "fioren-hwctl: invalid level '%s'\n", argv[1]);
            return 2;
        }
        target = (v < 0) ? 0 : (v > mx ? mx : (int)v);
    } else if (strcmp(op, "restore") == 0) {
        int saved = 0;
        if (!read_int_file(KBD_STATE_FILE, &saved))
            return 0;
        target = (saved < 0) ? 0 : (saved > mx ? mx : saved);
    } else {
        fprintf(stderr, "usage: fioren-hwctl kbd up|down|cycle|off|set <N>|get|restore\n");
        return 2;
    }

    char val_str[32];
    snprintf(val_str, sizeof(val_str), "%d\n", target);
    if (!write_str_file(br_path, val_str)) {
        fprintf(stderr, "fioren-hwctl: failed to write %s: %s\n", br_path, strerror(errno));
        return 1;
    }
    if (strcmp(op, "restore") != 0) {
        char state_str[32];
        snprintf(state_str, sizeof(state_str), "%d", target);
        save_state_file(KBD_STATE_FILE, state_str);
    }
    char body[64];
    if (target == 0)
        snprintf(body, sizeof(body), "Off (0/%d)", mx);
    else
        snprintf(body, sizeof(body), "Level %d/%d (%d%%)", target, mx, (target * 100 + mx / 2) / mx);
    notify_osd("fioren-kbd", "keyboard-brightness", "Keyboard Backlight", body);
    return 0;
}

/* ==================== Touchscreen (i2c_hid_acpi bind/unbind) ==================== */

static bool is_known_touchpad_name(const char *name) {
    return strncmp(name, "i2c-ASUE", 8) == 0 ||
           strncmp(name, "i2c-SYN", 7) == 0 ||
           strncmp(name, "i2c-MSFT", 8) == 0;
}

static bool has_direct_input_prop(const char *i2c_dev_dir) {
    DIR *d = opendir(i2c_dev_dir);
    if (!d)
        return false;
    struct dirent *de;
    bool is_direct = false;
    while ((de = readdir(d)) != NULL && !is_direct) {
        if (strchr(de->d_name, ':') == NULL)
            continue;
        char inp_dir[PATH_MAX];
        int il = snprintf(inp_dir, sizeof(inp_dir), "%s/%s/input", i2c_dev_dir, de->d_name);
        if (il < 0 || (size_t)il >= sizeof(inp_dir))
            continue;
        DIR *id = opendir(inp_dir);
        if (!id)
            continue;
        struct dirent *ie;
        while ((ie = readdir(id)) != NULL && !is_direct) {
            if (strncmp(ie->d_name, "input", 5) != 0)
                continue;
            char name_path[PATH_MAX], prop_path[PATH_MAX];
            char name_buf[128], prop_buf[64];
            int nl = snprintf(name_path, sizeof(name_path), "%s/%s/name", inp_dir, ie->d_name);
            int pl = snprintf(prop_path, sizeof(prop_path), "%s/%s/capabilities/properties", inp_dir, ie->d_name);
            if (nl < 0 || (size_t)nl >= sizeof(name_path) || pl < 0 || (size_t)pl >= sizeof(prop_path))
                continue;
            if (!read_line(prop_path, prop_buf, sizeof(prop_buf))) {
                pl = snprintf(prop_path, sizeof(prop_path), "%s/%s/properties", inp_dir, ie->d_name);
                if (pl < 0 || (size_t)pl >= sizeof(prop_path) || !read_line(prop_path, prop_buf, sizeof(prop_buf)))
                    continue;
            }
            /* Skip anything labeled Touchpad even if properties look strange. */
            if (read_line(name_path, name_buf, sizeof(name_buf)) && strcasestr(name_buf, "touchpad") != NULL)
                continue;
            unsigned long prop = strtoul(prop_buf, NULL, 16);
            /* INPUT_PROP_DIRECT == 0x01 (bit 1 -> mask 0x02) */
            if (prop & 0x2UL)
                is_direct = true;
        }
        closedir(id);
    }
    closedir(d);
    return is_direct;
}

static bool is_known_touchscreen_id(const char *name) {
    /* Prefix match for common I2C-HID touchscreen ACPI IDs (never ASUE touchpads). */
    return strncmp(name, "i2c-WDHT", 8) == 0 ||
           strncmp(name, "i2c-GDIX", 8) == 0 ||
           strncmp(name, "i2c-WCOM", 8) == 0 ||
           strncmp(name, "i2c-ELAN9", 9) == 0 ||
           strncmp(name, "i2c-ATML", 8) == 0 ||
           strncmp(name, "i2c-GXTP", 8) == 0 ||
           strncmp(name, "i2c-NVTK", 8) == 0;
}

static bool find_touchscreen_dev(char *out, size_t cap) {
    /* Exact ASUS Vivobook TN3402QA device first */
    if (access(I2C_DEV_DIR "/i2c-WDHT1F01:00", F_OK) == 0) {
        snprintf(out, cap, "i2c-WDHT1F01:00");
        return true;
    }
    DIR *d = opendir(I2C_DEV_DIR);
    if (!d)
        return false;
    struct dirent *de;
    bool found = false;
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "i2c-", 4) != 0)
            continue;
        if (is_known_touchpad_name(de->d_name))
            continue;
        char full[PATH_MAX];
        int dl = snprintf(full, sizeof(full), "%s/%s", I2C_DEV_DIR, de->d_name);
        if (dl < 0 || (size_t)dl >= sizeof(full))
            continue;
        if (is_known_touchscreen_id(de->d_name) || has_direct_input_prop(full)) {
            int ol = snprintf(out, cap, "%s", de->d_name);
            if (ol >= 0 && (size_t)ol < cap) {
                found = true;
                break;
            }
        }
    }
    closedir(d);
    return found;
}

static bool touch_is_bound(const char *dev) {
    char p[PATH_MAX];
    snprintf(p, sizeof(p), "%s/%s", I2C_HID_DRV_DIR, dev);
    return access(p, F_OK) == 0;
}

static bool touch_set_bound(const char *dev, bool enable) {
    if (touch_is_bound(dev) == enable)
        return true;
    char ctrl[PATH_MAX];
    snprintf(ctrl, sizeof(ctrl), "%s/%s", I2C_HID_DRV_DIR, enable ? "bind" : "unbind");
    char payload[128];
    snprintf(payload, sizeof(payload), "%s\n", dev);
    if (!write_str_file(ctrl, payload)) {
        /* Some kernels accept without trailing newline */
        if (!write_str_file(ctrl, dev))
            return false;
    }
    /* Wait briefly for driver state to settle (max ~500 ms). */
    for (int i = 0; i < 25; i++) {
        if (touch_is_bound(dev) == enable)
            return true;
        struct timespec ts = { 0, 20 * 1000 * 1000 };
        nanosleep(&ts, NULL);
    }
    return touch_is_bound(dev) == enable;
}

static int cmd_touch(int argc, char **argv) {
    const char *op = (argc > 0) ? argv[0] : "status";
    char dev[256];
    if (!find_touchscreen_dev(dev, sizeof(dev))) {
        fprintf(stderr, "fioren-hwctl: no I2C-HID touchscreen device found\n");
        return 1;
    }
    bool cur = touch_is_bound(dev);
    if (strcmp(op, "status") == 0) {
        puts(cur ? "on" : "off");
        return cur ? 0 : 1;
    }

    bool target;
    if (strcmp(op, "on") == 0 || strcmp(op, "enable") == 0) {
        target = true;
    } else if (strcmp(op, "off") == 0 || strcmp(op, "disable") == 0) {
        target = false;
    } else if (strcmp(op, "toggle") == 0) {
        if (!debounce_ok("touch", TOUCH_COOLDOWN_MS))
            return 0;
        target = !cur;
    } else if (strcmp(op, "restore") == 0) {
        char buf[32];
        if (!read_line(TOUCH_STATE_FILE, buf, sizeof(buf)))
            return 0; /* Keep kernel default if no saved preference. */
        if (strcmp(buf, "0") == 0 || strcasecmp(buf, "off") == 0 || strcasecmp(buf, "disabled") == 0)
            target = false;
        else if (strcmp(buf, "1") == 0 || strcasecmp(buf, "on") == 0 || strcasecmp(buf, "enabled") == 0)
            target = true;
        else
            return 0;
    } else {
        fprintf(stderr, "usage: fioren-hwctl touch on|off|toggle|status|restore\n");
        return 2;
    }

    if (!touch_set_bound(dev, target)) {
        fprintf(stderr, "fioren-hwctl: failed to %s %s: %s\n",
                target ? "bind" : "unbind", dev, strerror(errno));
        return 1;
    }
    if (strcmp(op, "restore") != 0)
        save_state_file(TOUCH_STATE_FILE, target ? "1" : "0");
    notify_osd("fioren-touch", "input-touchscreen", "Touchscreen", target ? "Enabled" : "Disabled");
    return 0;
}

/* ==================== NumberPad (talks to fioren-numpad daemon) ==================== */

static bool numpad_sock_cmd(const char *cmd, char *resp, size_t rcap) {
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return false;
    struct timeval tv = { 1, 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", NUMPAD_SOCK_PATH);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }
    char line[64];
    int n = snprintf(line, sizeof(line), "%s\n", cmd);
    if (write(fd, line, (size_t)n) != n) {
        close(fd);
        return false;
    }
    ssize_t r = read(fd, resp, rcap - 1);
    close(fd);
    if (r <= 0)
        return false;
    resp[r] = '\0';
    while (r > 0 && (resp[r - 1] == '\n' || resp[r - 1] == '\r'))
        resp[--r] = '\0';
    return true;
}

static bool numpad_signal_fallback(const char *op) {
    int pid = 0;
    if (!read_int_file(NUMPAD_PID_FILE, &pid) || pid <= 1)
        return false;
    int sig = 0;
    if (strcmp(op, "off") == 0)
        sig = SIGUSR1;
    else if (strcmp(op, "on") == 0)
        sig = SIGUSR2;
    else
        return false;
    return kill((pid_t)pid, sig) == 0;
}

static int cmd_numpad(int argc, char **argv) {
    const char *op = (argc > 0) ? argv[0] : "status";
    char cmd[64];
    if (strcmp(op, "bright") == 0) {
        if (argc < 2) {
            fprintf(stderr, "usage: fioren-hwctl numpad bright 0|1|2|cycle\n");
            return 2;
        }
        snprintf(cmd, sizeof(cmd), "bright %s", argv[1]);
    } else if (strcmp(op, "on") == 0 || strcmp(op, "off") == 0 ||
               strcmp(op, "toggle") == 0 || strcmp(op, "status") == 0) {
        if (strcmp(op, "toggle") == 0 && !debounce_ok("numpad", 250))
            return 0;
        snprintf(cmd, sizeof(cmd), "%s", op);
    } else {
        fprintf(stderr, "usage: fioren-hwctl numpad on|off|toggle|status|bright <0|1|2|cycle>\n");
        return 2;
    }

    char resp[64];
    if (!numpad_sock_cmd(cmd, resp, sizeof(resp))) {
        if (numpad_signal_fallback(op)) {
            notify_osd("fioren-numpad", "input-dialpad", "NumberPad",
                       strcmp(op, "on") == 0 ? "Enabled" : "Disabled");
            return 0;
        }
        fprintf(stderr, "fioren-hwctl: fioren-numpad daemon not reachable (%s)\n", NUMPAD_SOCK_PATH);
        return 1;
    }
    if (strcmp(op, "status") == 0) {
        puts(resp);
        return strcmp(resp, "on") == 0 ? 0 : 1;
    }
    if (strcmp(op, "bright") == 0) {
        notify_osd("fioren-numpad", "input-dialpad", "NumberPad Brightness", resp);
    } else {
        notify_osd("fioren-numpad", "input-dialpad", "NumberPad",
                   strcmp(resp, "on") == 0 ? "Enabled" : "Disabled");
    }
    return 0;
}

static void usage(void) {
    fprintf(stderr,
        "Usage: fioren-hwctl [-q] <command> ...\n"
        "  kbd    up | down | cycle | off | set <N> | get | restore\n"
        "  touch  on | off  | toggle | status | restore\n"
        "  numpad on | off  | toggle | status | bright <0|1|2|cycle>\n");
}

int main(int argc, char **argv) {
    int i = 1;
    while (i < argc && argv[i][0] == '-') {
        if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            g_quiet = true;
            i++;
        } else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            usage();
            return 0;
        } else {
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    const char *sub = argv[i++];
    if (strcmp(sub, "kbd") == 0)
        return cmd_kbd(argc - i, argv + i);
    if (strcmp(sub, "touch") == 0)
        return cmd_touch(argc - i, argv + i);
    if (strcmp(sub, "numpad") == 0)
        return cmd_numpad(argc - i, argv + i);
    usage();
    return 2;
}

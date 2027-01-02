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
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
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

#define KBD_LEDS_DIR        "/sys/class/leds"
#define KBD_STATE_FILE      "/etc/fioren-kbd-backlight"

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
    /* State file in /etc is pre-created (0664 root:video); never follow symlinks. */
    int fd = open(path, O_WRONLY | O_TRUNC | O_NOFOLLOW | O_CLOEXEC);
    if (fd < 0 && errno == ENOENT)
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0664);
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
    char path[PATH_MAX];
    const char *rdir = getenv("XDG_RUNTIME_DIR");
    if (rdir && rdir[0] == '/')
        snprintf(path, sizeof(path), "%s/.fioren-hwctl-%s", rdir, tag);
    else
        snprintf(path, sizeof(path), "/tmp/.fioren-hwctl-%s.%lu", tag, (unsigned long)getuid());

    long long now = mono_ms();
    int fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0)
        return true;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != getuid()) {
        close(fd);
        return true;
    }
    while (flock(fd, LOCK_EX) < 0 && errno == EINTR) {}

    char rbuf[64];
    ssize_t rn = read(fd, rbuf, sizeof(rbuf) - 1);
    if (rn > 0) {
        rbuf[rn] = '\0';
        char *end = NULL;
        long long prev = strtoll(rbuf, &end, 10);
        if (end != rbuf && now >= prev && (now - prev) < cooldown_ms) {
            close(fd);
            return false;
        }
    }

    char wbuf[64];
    int n = snprintf(wbuf, sizeof(wbuf), "%lld\n", now);
    if (lseek(fd, 0, SEEK_SET) == 0 && ftruncate(fd, 0) == 0 && n > 0 && n < (int)sizeof(wbuf)) {
        ssize_t w = write(fd, wbuf, (size_t)n);
        (void)w;
    }
    close(fd);
    return true;
}

static void notify_osd(const char *sync_id, const char *icon, const char *title, const char *body) {
    if (g_quiet)
        return;
    if (!getenv("WAYLAND_DISPLAY") && !getenv("DBUS_SESSION_BUS_ADDRESS"))
        return;
    pid_t pid = fork();
    if (pid < 0)
        return;
    if (pid > 0) {
        /* Reap the intermediate double-fork child immediately so no zombie lingers. */
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
            ;
        return;
    }
    if (setsid() >= 0) {
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            if (devnull != STDIN_FILENO) dup2(devnull, STDIN_FILENO);
            if (devnull != STDOUT_FILENO) dup2(devnull, STDOUT_FILENO);
            if (devnull != STDERR_FILENO) dup2(devnull, STDERR_FILENO);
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

/* ==================== Touchscreen (Progressive soft-toggle IPC) ==================== */

static bool progressive_touch_ipc(const char *op, char *out, size_t out_cap) {
    int pfd[2];
    if (pipe2(pfd, O_CLOEXEC) != 0)
        return false;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        if (pfd[1] == STDOUT_FILENO) {
            fcntl(STDOUT_FILENO, F_SETFD, 0);
        } else {
            dup2(pfd[1], STDOUT_FILENO);
            close(pfd[1]);
        }
        int devnull = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (devnull >= 0) {
            if (devnull == STDERR_FILENO)
                fcntl(STDERR_FILENO, F_SETFD, 0);
            else {
                dup2(devnull, STDERR_FILENO);
                if (devnull > 2)
                    close(devnull);
            }
        }
        char cmd[32];
        snprintf(cmd, sizeof(cmd), "touch %s", op);
        char *const argv[] = { "progressivectl", "raw", cmd, NULL };
        execvp("progressivectl", argv);
        _exit(127);
    }
    close(pfd[1]);
    size_t used = 0;
    long long deadline = mono_ms() + 2000;
    bool timed_out = false;
    while (used + 1 < out_cap) {
        long long rem = deadline - mono_ms();
        if (rem <= 0) { timed_out = true; break; }
        struct pollfd p = { .fd = pfd[0], .events = POLLIN };
        int pr = poll(&p, 1, (int)rem);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) { timed_out = true; break; }
        ssize_t n = read(pfd[0], out + used, out_cap - 1 - used);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        used += (size_t)n;
    }
    out[used] = '\0';
    close(pfd[0]);
    if (timed_out)
        kill(pid, SIGTERM);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
        ;
    return !timed_out && WIFEXITED(status) && WEXITSTATUS(status) == 0 && strstr(out, "\"ok\":true") != NULL;
}

static int cmd_touch(int argc, char **argv) {
    const char *op = (argc > 0) ? argv[0] : "status";
    /* Never unbind i2c-WDHT1F01:00 at kernel level: re-binding hangs AMDI0010:01
     * (i2c_designware) until reboot. Progressive keeps touchscreen soft-disabled
     * by default on every start and handles live soft-toggling over IPC. */
    if (strcmp(op, "restore") == 0)
        return 0;

    const char *ipc_op = NULL;
    if (strcmp(op, "on") == 0 || strcmp(op, "enable") == 0) {
        ipc_op = "on";
    } else if (strcmp(op, "off") == 0 || strcmp(op, "disable") == 0) {
        ipc_op = "off";
    } else if (strcmp(op, "toggle") == 0) {
        if (!debounce_ok("touch", TOUCH_COOLDOWN_MS))
            return 0;
        ipc_op = "toggle";
    } else if (strcmp(op, "status") == 0) {
        ipc_op = "status";
    } else {
        fprintf(stderr, "usage: fioren-hwctl touch on|off|toggle|status|restore\n");
        return 2;
    }

    char resp[256];
    if (!progressive_touch_ipc(ipc_op, resp, sizeof(resp))) {
        fprintf(stderr, "fioren-hwctl: progressive touch IPC failed (is updated progressive running?)\n");
        return 1;
    }
    bool enabled = strstr(resp, "\"enabled\":true") != NULL;
    if (strcmp(ipc_op, "status") == 0) {
        puts(enabled ? "on" : "off");
        return enabled ? 0 : 1;
    }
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
    if (n <= 0 || n >= (int)sizeof(line) || write(fd, line, (size_t)n) != n) {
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
    /* Verify the PID still belongs to fioren-numpad before sending SIGUSR1/SIGUSR2. */
    char comm_path[64], comm[64];
    snprintf(comm_path, sizeof(comm_path), "/proc/%d/comm", pid);
    if (!read_line(comm_path, comm, sizeof(comm)) || strcmp(comm, "fioren-numpad") != 0)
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
    signal(SIGPIPE, SIG_IGN);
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

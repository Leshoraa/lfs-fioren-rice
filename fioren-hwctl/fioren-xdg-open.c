/*
 * xdg-open — minimal, zero-shell, zero-Python Wayland-aware URI/file opener
 * for Fioren LFS (pure C11).
 *
 * Handles http/https (OAuth/browser login), file:// (with RFC 3986 %XX decode),
 * local files & directories, and custom URI schemes (antigravity://, vscodium://,
 * mailto:, etc.) with full Freedesktop Desktop Entry Exec= quote/escape parsing.
 */
#define _GNU_SOURCE

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <libgen.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static bool g_dry_run = false;

static bool is_exec_file(const char *path) {
    if (!path || !path[0]) return false;
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode)) return false;
    return access(path, X_OK) == 0;
}

static bool has_control_chars(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

static const char *get_home(void) {
    const char *h = getenv("HOME");
    return (h && h[0]) ? h : "/root";
}

static void setup_env(void) {
    const char *home = get_home();
    const char *old_path = getenv("PATH");
    char new_path[4096];
    if (old_path && old_path[0]) {
        snprintf(new_path, sizeof(new_path), "%s/.local/bin:%s/.nix-profile/bin:/usr/local/bin:/usr/bin:/bin:%s",
                 home, home, old_path);
    } else {
        snprintf(new_path, sizeof(new_path), "%s/.local/bin:%s/.nix-profile/bin:/usr/local/bin:/usr/bin:/bin",
                 home, home);
    }
    setenv("PATH", new_path, 1);

    const char *old_xdg = getenv("XDG_DATA_DIRS");
    const char *base_xdg = (old_xdg && old_xdg[0]) ? old_xdg : "/usr/local/share:/usr/share";
    char new_xdg[4096];
    snprintf(new_xdg, sizeof(new_xdg), "%s:%s/.local/share:%s/.nix-profile/share",
             base_xdg, home, home);
    setenv("XDG_DATA_DIRS", new_xdg, 1);
}

static bool find_in_path(const char *cmd, char *out, size_t cap) {
    if (!cmd || !cmd[0]) return false;
    if (strchr(cmd, '/')) {
        if (!is_exec_file(cmd)) return false;
        return (size_t)snprintf(out, cap, "%s", cmd) < cap;
    }
    const char *path = getenv("PATH");
    if (!path) return false;
    const char *p = path;
    while (*p) {
        const char *col = strchr(p, ':');
        size_t dlen = col ? (size_t)(col - p) : strlen(p);
        char cand[PATH_MAX];
        if (dlen == 0) {
            if ((size_t)snprintf(cand, sizeof(cand), "./%s", cmd) < sizeof(cand) && is_exec_file(cand))
                return (size_t)snprintf(out, cap, "%s", cand) < cap;
        } else if (dlen + 1 + strlen(cmd) + 1 < sizeof(cand)) {
            memcpy(cand, p, dlen);
            cand[dlen] = '/';
            strcpy(cand + dlen + 1, cmd);
            if (is_exec_file(cand))
                return (size_t)snprintf(out, cap, "%s", cand) < cap;
        }
        if (!col) break;
        p = col + 1;
    }
    return false;
}

static void launch_detached(char *const argv[]) {
    if (g_dry_run) {
        for (int i = 0; argv[i]; i++) {
            if (i > 0) putchar('\t');
            fputs(argv[i], stdout);
        }
        putchar('\n');
        exit(0);
    }

    pid_t pid = fork();
    if (pid < 0) {
        fprintf(stderr, "xdg-open: fork failed: %s\n", strerror(errno));
        exit(1);
    }
    if (pid == 0) {
        (void)setsid();
        pid_t gp = fork();
        if (gp == 0) {
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
                if (dn != STDOUT_FILENO) dup2(dn, STDOUT_FILENO);
                if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
                if (dn > STDERR_FILENO) close(dn);
            }
            signal(SIGPIPE, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    exit(0);
}

static bool resolve_browser(char *out, size_t cap) {
    const char *home = get_home();
    const char *env_b = getenv("BROWSER");
    if (env_b && env_b[0]) {
        const char *p = env_b;
        while (*p) {
            const char *col = strchr(p, ':');
            size_t len = col ? (size_t)(col - p) : strlen(p);
            if (len > 0 && len < PATH_MAX) {
                char cand[PATH_MAX];
                memcpy(cand, p, len);
                cand[len] = '\0';
                if (strcmp(cand, "xdg-open") != 0) {
                    if (cand[0] == '/') {
                        if (is_exec_file(cand))
                            return (size_t)snprintf(out, cap, "%s", cand) < cap;
                    } else {
                        char wrap[PATH_MAX];
                        if ((size_t)snprintf(wrap, sizeof(wrap), "%s/.local/bin/%s", home, cand) < sizeof(wrap) &&
                            is_exec_file(wrap)) {
                            return (size_t)snprintf(out, cap, "%s", wrap) < cap;
                        }
                        if (find_in_path(cand, out, cap))
                            return true;
                    }
                }
            }
            if (!col) break;
            p = col + 1;
        }
    }

    char wrap[PATH_MAX];
    if ((size_t)snprintf(wrap, sizeof(wrap), "%s/.local/bin/falkon", home) < sizeof(wrap) &&
        is_exec_file(wrap)) {
        return (size_t)snprintf(out, cap, "%s", wrap) < cap;
    }

    static const char *const k_browsers[] = {
        "falkon", "chromium", "google-chrome", "brave", "librewolf"
    };
    for (size_t i = 0; i < sizeof(k_browsers) / sizeof(k_browsers[0]); i++) {
        if (find_in_path(k_browsers[i], out, cap))
            return true;
    }
    return false;
}

static void open_browser(const char *uri) {
    char browser[PATH_MAX];
    if (resolve_browser(browser, sizeof(browser))) {
        char *argv[] = { browser, (char *)uri, NULL };
        launch_detached(argv);
    }
    char gio[PATH_MAX];
    if (find_in_path("gio", gio, sizeof(gio))) {
        char *argv[] = { gio, "open", (char *)uri, NULL };
        launch_detached(argv);
    }
    fprintf(stderr, "xdg-open: no web browser found\n");
    exit(3);
}

static bool run_cmd_first_line(char *const argv[], char *out, size_t cap, int timeout_ms) {
    out[0] = '\0';
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    (void)fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    (void)fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    int fl = fcntl(pfd[0], F_GETFL, 0);
    if (fl >= 0) (void)fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int dn = open("/dev/null", O_RDWR);
        if (dn >= 0) {
            if (dn != STDIN_FILENO) dup2(dn, STDIN_FILENO);
            if (dn != STDERR_FILENO) dup2(dn, STDERR_FILENO);
            if (dn > STDERR_FILENO) close(dn);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pfd[1]);

    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t deadline = (int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL + timeout_ms;
    size_t used = 0;
    bool timed_out = false;

    for (;;) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
        int64_t rem = deadline - ((int64_t)ts.tv_sec * 1000LL + ts.tv_nsec / 1000000LL);
        if (rem <= 0) { timed_out = true; break; }
        struct pollfd p = { .fd = pfd[0], .events = POLLIN };
        int pr = poll(&p, 1, (int)rem);
        if (pr < 0) { if (errno == EINTR) continue; break; }
        if (pr == 0) { timed_out = true; break; }
        char buf[256];
        ssize_t r = read(pfd[0], buf, sizeof(buf));
        if (r > 0) {
            size_t cp = (size_t)r;
            if (used + cp >= cap) cp = (cap > used + 1) ? (cap - 1 - used) : 0;
            if (cp > 0) {
                memcpy(out + used, buf, cp);
                used += cp;
                out[used] = '\0';
            }
            if (memchr(out, '\n', used)) break;
        } else if (r == 0) {
            break;
        } else if (errno != EAGAIN && errno != EINTR) {
            break;
        }
    }
    close(pfd[0]);
    if (timed_out) (void)kill(pid, SIGKILL);
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    char *nl = strpbrk(out, "\r\n");
    if (nl) *nl = '\0';
    return !timed_out && WIFEXITED(st) && WEXITSTATUS(st) == 0 && out[0] != '\0';
}

/* Parse Desktop Entry Exec= line (quotes & backslash escapes, zero shell/Python). */
static int parse_desktop_exec_tokens(const char *exec_line, char **tokens, int max_tokens) {
    int n = 0;
    const char *p = exec_line;
    while (*p && n < max_tokens) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        char buf[2048];
        size_t blen = 0;
        bool in_dq = false, in_sq = false;
        while (*p) {
            if (!in_dq && !in_sq && (*p == ' ' || *p == '\t')) break;
            if (!in_sq && *p == '"') {
                in_dq = !in_dq;
                p++;
                continue;
            }
            if (!in_dq && *p == '\'') {
                in_sq = !in_sq;
                p++;
                continue;
            }
            if (!in_sq && *p == '\\' && p[1]) {
                p++;
                /* Desktop Entry spec unescapes \\, \", \`, \$, and general escapes. */
                if (blen + 1 < sizeof(buf)) buf[blen++] = *p;
                p++;
                continue;
            }
            if (blen + 1 < sizeof(buf)) buf[blen++] = *p;
            p++;
        }
        if (in_dq || in_sq) {
            for (int i = 0; i < n; i++) free(tokens[i]);
            return -1;
        }
        buf[blen] = '\0';
        tokens[n] = strdup(buf);
        if (!tokens[n]) {
            for (int i = 0; i < n; i++) free(tokens[i]);
            return -1;
        }
        n++;
    }
    return n;
}

static bool desktop_matches_mime(const char *df_path, const char *want_mime,
                                 char *exec_out, size_t exec_cap) {
    FILE *f = fopen(df_path, "r");
    if (!f) return false;

    bool in_entry = false;
    bool mime_ok = false;
    exec_out[0] = '\0';

    char line[4096];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == 0 || line[0] == '#') continue;
        if (line[0] == '[') {
            in_entry = (strcmp(line, "[Desktop Entry]") == 0);
            continue;
        }
        if (!in_entry) continue;

        if (strncmp(line, "MimeType=", 9) == 0) {
            const char *p = line + 9;
            while (*p) {
                const char *sc = strchr(p, ';');
                size_t tlen = sc ? (size_t)(sc - p) : strlen(p);
                while (tlen > 0 && (*p == ' ' || *p == '\t')) { p++; tlen--; }
                while (tlen > 0 && (p[tlen - 1] == ' ' || p[tlen - 1] == '\t')) tlen--;
                if (tlen == strlen(want_mime) && strncasecmp(p, want_mime, tlen) == 0) {
                    mime_ok = true;
                }
                if (!sc) break;
                p = sc + 1;
            }
        } else if (!exec_out[0] && strncmp(line, "Exec=", 5) == 0) {
            if ((size_t)snprintf(exec_out, exec_cap, "%s", line + 5) >= exec_cap)
                exec_out[exec_cap - 1] = '\0';
        }
    }
    fclose(f);
    return mime_ok && exec_out[0] != '\0';
}

static bool launch_scheme_from_desktop(const char *scheme, const char *uri) {
    char mime[192];
    snprintf(mime, sizeof(mime), "x-scheme-handler/%s", scheme);

    /* Prefer gio if it already knows a valid .desktop default handler. */
    char gio[PATH_MAX];
    if (find_in_path("gio", gio, sizeof(gio))) {
        char *gargv[] = { gio, "mime", mime, NULL };
        char line[512];
        if (run_cmd_first_line(gargv, line, sizeof(line), 1500)) {
            const char *col = strstr(line, ": ");
            if (col) {
                const char *def_app = col + 2;
                size_t dlen = strlen(def_app);
                if (dlen > 8 && strcmp(def_app + dlen - 8, ".desktop") == 0) {
                    char *oargv[] = { gio, "open", (char *)uri, NULL };
                    launch_detached(oargv);
                }
            }
        }
    }

    const char *home = get_home();
    char d1[PATH_MAX], d2[PATH_MAX];
    snprintf(d1, sizeof(d1), "%s/.local/share/applications", home);
    snprintf(d2, sizeof(d2), "%s/.nix-profile/share/applications", home);
    const char *dirs[] = { d1, d2, "/usr/local/share/applications", "/usr/share/applications" };

    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        DIR *d = opendir(dirs[i]);
        if (!d) continue;
        /* Sort directory entries for deterministic matching across filesystems. */
        struct dirent **namelist = NULL;
        closedir(d);
        int cnt = scandir(dirs[i], &namelist, NULL, alphasort);
        if (cnt < 0) continue;

        for (int j = 0; j < cnt; j++) {
            const char *nm = namelist[j]->d_name;
            size_t nlen = strlen(nm);
            if (nlen <= 8 || strcmp(nm + nlen - 8, ".desktop") != 0)
                continue;
            char df[PATH_MAX];
            if ((size_t)snprintf(df, sizeof(df), "%s/%s", dirs[i], nm) >= sizeof(df))
                continue;
            char exec_line[2048];
            if (!desktop_matches_mime(df, mime, exec_line, sizeof(exec_line)))
                continue;

            char *raw_toks[64];
            int nt = parse_desktop_exec_tokens(exec_line, raw_toks, 64);
            if (nt <= 0) continue;

            char cmd_bin[PATH_MAX];
            if (raw_toks[0][0] != '/') {
                char wrap[PATH_MAX];
                if ((size_t)snprintf(wrap, sizeof(wrap), "%s/.local/bin/%s", home, raw_toks[0]) < sizeof(wrap) &&
                    is_exec_file(wrap)) {
                    snprintf(cmd_bin, sizeof(cmd_bin), "%s", wrap);
                } else {
                    snprintf(cmd_bin, sizeof(cmd_bin), "%s", raw_toks[0]);
                }
            } else {
                snprintf(cmd_bin, sizeof(cmd_bin), "%s", raw_toks[0]);
            }

            char *out_argv[70];
            int oi = 0;
            out_argv[oi++] = cmd_bin;
            bool inserted = false;
            for (int k = 1; k < nt && oi < 68; k++) {
                const char *a = raw_toks[k];
                if (strcmp(a, "%u") == 0 || strcmp(a, "%U") == 0 ||
                    strcmp(a, "%f") == 0 || strcmp(a, "%F") == 0) {
                    out_argv[oi++] = (char *)uri;
                    inserted = true;
                } else if (strcmp(a, "%i") == 0 || strcmp(a, "%c") == 0 ||
                           strcmp(a, "%k") == 0 || strcmp(a, "%d") == 0 ||
                           strcmp(a, "%D") == 0 || strcmp(a, "%n") == 0 ||
                           strcmp(a, "%N") == 0 || strcmp(a, "%v") == 0 ||
                           strcmp(a, "%m") == 0) {
                    continue;
                } else if (strcmp(a, "%%") == 0) {
                    out_argv[oi++] = "%";
                } else {
                    out_argv[oi++] = raw_toks[k];
                }
            }
            if (!inserted && oi < 69)
                out_argv[oi++] = (char *)uri;
            out_argv[oi] = NULL;

            for (int m = 0; m < cnt; m++) free(namelist[m]);
            free(namelist);
            launch_detached(out_argv);
            /* launch_detached exits; unreachable, but free for static analysis cleanliness */
            for (int k = 0; k < nt; k++) free(raw_toks[k]);
            return true;
        }
        for (int m = 0; m < cnt; m++) free(namelist[m]);
        free(namelist);
    }
    return false;
}

static int hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool decode_file_uri(const char *uri, char *out, size_t cap) {
    if (strncasecmp(uri, "file://", 7) != 0) return false;
    const char *p = uri + 7;
    if (strncasecmp(p, "localhost/", 10) == 0)
        p += 9; /* keep leading '/' */

    size_t o = 0;
    while (*p && o + 1 < cap) {
        if (p[0] == '%' && hex_val(p[1]) >= 0 && hex_val(p[2]) >= 0) {
            unsigned char b = (unsigned char)((hex_val(p[1]) << 4) | hex_val(p[2]));
            if (b == 0 || b < 0x20 || b == 0x7f) return false;
            out[o++] = (char)b;
            p += 3;
        } else {
            out[o++] = *p++;
        }
    }
    if (*p) return false;
    out[o] = '\0';
    return o > 0;
}

static bool open_fm(const char *dir) {
    const char *home = get_home();
    char fm[PATH_MAX];
    if ((size_t)snprintf(fm, sizeof(fm), "%s/.local/bin/pcmanfm-qt", home) < sizeof(fm) &&
        is_exec_file(fm)) {
        char *argv[] = { fm, (char *)dir, NULL };
        launch_detached(argv);
    }
    if (find_in_path("pcmanfm-qt", fm, sizeof(fm))) {
        char *argv[] = { fm, (char *)dir, NULL };
        launch_detached(argv);
    }
    return false;
}

static bool ext_in_list(const char *path, const char *const *exts) {
    const char *dot = strrchr(path, '.');
    if (!dot || dot[1] == '\0') return false;
    for (size_t i = 0; exts[i]; i++) {
        if (strcasecmp(dot, exts[i]) == 0) return true;
    }
    return false;
}

static void open_local(const char *p) {
    struct stat st;
    if (stat(p, &st) == 0 && S_ISDIR(st.st_mode))
        (void)open_fm(p);

    static const char *const k_media_exts[] = {
        ".png", ".jpg", ".jpeg", ".webp", ".gif", ".bmp", ".avif", ".svg", ".ico",
        ".mp4", ".mkv", ".webm", ".mov", ".avi", ".m4v", NULL
    };
    static const char *const k_html_exts[] = {
        ".html", ".htm", ".xhtml", NULL
    };

    if (ext_in_list(p, k_media_exts)) {
        char fv[PATH_MAX];
        if (find_in_path("fioren-view", fv, sizeof(fv))) {
            char *argv[] = { fv, (char *)p, NULL };
            launch_detached(argv);
        }
    }
    if (ext_in_list(p, k_html_exts))
        open_browser(p);

    char gio[PATH_MAX];
    if (find_in_path("gio", gio, sizeof(gio))) {
        char *argv[] = { gio, "open", (char *)p, NULL };
        launch_detached(argv);
    }

    char copy[PATH_MAX];
    if ((size_t)snprintf(copy, sizeof(copy), "%s", p) < sizeof(copy))
        (void)open_fm(dirname(copy));

    fprintf(stderr, "xdg-open: no handler for %s\n", p);
    exit(3);
}

static bool extract_rfc3986_scheme(const char *target, char *scheme_out, size_t cap) {
    const char *col = strchr(target, ':');
    if (!col || col == target) return false;
    size_t slen = (size_t)(col - target);
    if (slen + 1 > cap) return false;
    if (!isalpha((unsigned char)target[0])) return false;
    for (size_t i = 0; i < slen; i++) {
        unsigned char c = (unsigned char)target[i];
        if (!(isalnum(c) || c == '+' || c == '.' || c == '-')) return false;
        scheme_out[i] = (char)tolower(c);
    }
    scheme_out[slen] = '\0';
    return true;
}

int main(int argc, char **argv) {
    setup_env();
    const char *dry = getenv("FIOREN_XDG_OPEN_DRYRUN");
    if (dry && dry[0] && strcmp(dry, "0") != 0)
        g_dry_run = true;

    int argi = 1;
    if (argc < 2 || argv[1][0] == '\0') {
        fprintf(stderr, "usage: xdg-open <uri-or-file>\n");
        return 1;
    }
    if (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "--manual") == 0) {
        fprintf(stderr, "usage: xdg-open <uri-or-file>\n");
        return 0;
    }
    if (strcmp(argv[1], "--version") == 0) {
        printf("xdg-open (fioren-lfs) 2.0\n");
        return 0;
    }
    if (strcmp(argv[1], "--") == 0)
        argi = 2;

    if (argi >= argc || argv[argi][0] == '\0') {
        fprintf(stderr, "xdg-open: missing target\n");
        return 1;
    }

    const char *target = argv[argi];
    if (has_control_chars(target)) {
        fprintf(stderr, "xdg-open: invalid control character in target\n");
        return 1;
    }

    if (strncasecmp(target, "http://", 7) == 0 || strncasecmp(target, "https://", 8) == 0)
        open_browser(target);

    if (strncasecmp(target, "file://", 7) == 0) {
        char decoded[PATH_MAX];
        if (!decode_file_uri(target, decoded, sizeof(decoded))) {
            fprintf(stderr, "xdg-open: invalid file URI\n");
            return 1;
        }
        open_local(decoded);
    }

    char scheme[64];
    struct stat st;
    if (extract_rfc3986_scheme(target, scheme, sizeof(scheme)) && stat(target, &st) != 0) {
        (void)launch_scheme_from_desktop(scheme, target);
        char gio[PATH_MAX];
        if (find_in_path("gio", gio, sizeof(gio))) {
            char *gargv[] = { gio, "open", (char *)target, NULL };
            launch_detached(gargv);
        }
        fprintf(stderr, "xdg-open: no application registered for scheme '%s'\n", scheme);
        return 3;
    }

    open_local(target);
    return 0;
}

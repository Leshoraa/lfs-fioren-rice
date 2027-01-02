/*
 * fioren-lock-auth — minimal setuid-root password verifier for fioren-lock.
 *
 * Security model:
 *   - Accepts zero arguments; verifies ONLY the calling real UID (getuid()).
 *   - Disables core dumps (PR_SET_DUMPABLE=0).
 *   - Serializes per-UID verification with flock() in /run so parallel spawns
 *     cannot bypass the failure delay or act as a fast brute-force oracle.
 *   - Enforces /etc/shadow account and password expiration fields.
 *   - Compares crypt_r(pass, shadow_hash) in constant time and logs failures
 *     to LOG_AUTHPRIV.
 *   - Wipes plaintext password and crypt_data memory before exit.
 *   - Exits 0 on match, 1 on mismatch or error.
 */
#define _GNU_SOURCE
#include <crypt.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <shadow.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <syslog.h>
#include <time.h>
#include <unistd.h>

static void wipe(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
}

static void sleep_400ms_uninterruptible(void) {
    struct timespec req = { 0, 400000000L }, rem = { 0, 0 };
    while (nanosleep(&req, &rem) < 0 && errno == EINTR)
        req = rem;
}

static void sanitize_stdio(void) {
    for (int fd = 0; fd <= 2; fd++) {
        if (fcntl(fd, F_GETFD) < 0 && errno == EBADF) {
            int dn = open("/dev/null", O_RDWR);
            if (dn < 0) _exit(1);
            if (dn != fd) {
                dup2(dn, fd);
                close(dn);
            }
        }
    }
}

static bool ct_eq(const char *a, const char *b) {
    size_t la = strlen(a);
    size_t lb = strlen(b);
    if (la == 0 || la != lb) return false;
    unsigned char diff = 0;
    for (size_t i = 0; i < la; i++)
        diff |= (unsigned char)(a[i] ^ b[i]);
    return diff == 0;
}

static bool shadow_account_valid(const struct spwd *sp) {
    if (!sp) return true;
    time_t now = time(NULL);
    if (now < 0) return false;
    long today = (long)(now / 86400);
    if (sp->sp_expire > 0 && today >= sp->sp_expire)
        return false;
    if (sp->sp_lstchg == 0)
        return false;
    if (sp->sp_lstchg > 0 && sp->sp_max > 0 && sp->sp_inact >= 0) {
        if (today > sp->sp_lstchg + sp->sp_max + sp->sp_inact)
            return false;
    }
    return true;
}

/* Acquire a per-UID exclusive lock in root-owned /run to prevent parallel brute force. */
static int acquire_uid_lock(uid_t uid) {
    char lock_path[96];
    snprintf(lock_path, sizeof(lock_path), "/run/fioren-lock-auth.%lu.lock", (unsigned long)uid);
    int fd = open(lock_path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    struct stat st;
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid()) {
        close(fd);
        return -1;
    }
    while (flock(fd, LOCK_EX) < 0) {
        if (errno != EINTR) {
            close(fd);
            return -1;
        }
    }
    return fd;
}

int main(int argc, char **argv) {
    (void)argv;
    if (argc != 1) return 1;

    prctl(PR_SET_DUMPABLE, 0, 0, 0, 0);
    umask(0077);
    sanitize_stdio();

    /* Block terminal/termination signals so PTY SIGINT/SIGQUIT cannot abort the 400ms delay. */
    signal(SIGINT, SIG_IGN);
    signal(SIGQUIT, SIG_IGN);
    signal(SIGTERM, SIG_IGN);
    signal(SIGHUP, SIG_IGN);
    signal(SIGTSTP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    uid_t uid = getuid();
    struct passwd *pw = getpwuid(uid);
    if (!pw || !pw->pw_name || !pw->pw_name[0]) return 1;

    char pass[256];
    memset(pass, 0, sizeof(pass));
    size_t len = 0;
    while (len + 1 < sizeof(pass)) {
        unsigned char ch = 0;
        ssize_t r = read(STDIN_FILENO, &ch, 1);
        if (r < 0) {
            if (errno == EINTR) continue;
            wipe(pass, sizeof(pass));
            return 1;
        }
        if (r == 0 || ch == '\n') break;
        if (ch == '\r') continue;
        pass[len++] = (char)ch;
    }
    pass[len] = '\0';

    int lock_fd = acquire_uid_lock(uid);
    if (lock_fd < 0) {
        /* Fail closed: never allow unserialized auth verification if /run lock fails. */
        wipe(pass, sizeof(pass));
        openlog("fioren-lock-auth", LOG_PID, LOG_AUTHPRIV);
        syslog(LOG_ERR, "failed to acquire auth lock for uid=%lu", (unsigned long)uid);
        closelog();
        sleep_400ms_uninterruptible();
        return 1;
    }

    if (len == 0) {
        wipe(pass, sizeof(pass));
        sleep_400ms_uninterruptible();
        if (lock_fd >= 0) close(lock_fd);
        return 1;
    }

    const char *hash = pw->pw_passwd;
    struct spwd *sp = getspnam(pw->pw_name);
    if (sp && sp->sp_pwdp)
        hash = sp->sp_pwdp;

    bool ok = false;
    if (shadow_account_valid(sp) &&
        hash && hash[0] != '\0' && hash[0] != '!' && hash[0] != '*') {
        struct crypt_data cd;
        memset(&cd, 0, sizeof(cd));
        const char *calc = crypt_r(pass, hash, &cd);
        if (calc) ok = ct_eq(calc, hash);
        wipe(&cd, sizeof(cd));
    }

    wipe(pass, sizeof(pass));
    if (!ok) {
        openlog("fioren-lock-auth", LOG_PID, LOG_AUTHPRIV);
        syslog(LOG_WARNING, "authentication failed for uid=%lu user=%s",
               (unsigned long)uid, pw->pw_name);
        closelog();
        sleep_400ms_uninterruptible();
        if (lock_fd >= 0) close(lock_fd);
        return 1;
    }
    if (lock_fd >= 0) close(lock_fd);
    return 0;
}

/*
 * fioren-lock-auth — minimal setuid-root password verifier for fioren-lock.
 *
 * Security model:
 *   - Accepts zero arguments; verifies ONLY the calling real UID (getuid()).
 *   - Reads one password line (max 255 bytes) from stdin.
 *   - Compares crypt(pass, shadow_hash) in constant time.
 *   - Wipes plaintext password memory before exit; sleeps 400ms on failure.
 *   - Exits 0 on match, 1 on mismatch or error.
 */
#define _GNU_SOURCE
#include <crypt.h>
#include <errno.h>
#include <pwd.h>
#include <shadow.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void wipe(void *p, size_t n) {
    volatile unsigned char *v = (volatile unsigned char *)p;
    while (n--) *v++ = 0;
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

int main(int argc, char **argv) {
    (void)argv;
    if (argc != 1) return 1;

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
    if (len == 0) {
        wipe(pass, sizeof(pass));
        usleep(400000);
        return 1;
    }

    const char *hash = pw->pw_passwd;
    struct spwd *sp = getspnam(pw->pw_name);
    if (sp && sp->sp_pwdp)
        hash = sp->sp_pwdp;

    bool ok = false;
    if (hash && hash[0] != '\0' && hash[0] != '!' && hash[0] != '*') {
        struct crypt_data cd;
        memset(&cd, 0, sizeof(cd));
        const char *calc = crypt_r(pass, hash, &cd);
        if (calc) ok = ct_eq(calc, hash);
        wipe(&cd, sizeof(cd));
    }

    wipe(pass, sizeof(pass));
    if (!ok) {
        usleep(400000);
        return 1;
    }
    return 0;
}

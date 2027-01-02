/*
 * fioren_http.h — minimal, strict pure-C11 HTTP/1.1 + HTTPS (OpenSSL TLS 1.2+)
 * client and tiny JSON number/object helper for fioren-bar & fioren-lock.
 *
 * Eliminates all runtime python3 subprocess spawns for weather and album-art fetches.
 * Designed to run inside a short-lived forked child so parent Wayland compositors/bars
 * keep 0 ms blocking and 0 resident OpenSSL heap.
 */
#ifndef FIOREN_HTTP_H
#define FIOREN_HTTP_H

#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

typedef struct {
    unsigned char *data;
    size_t len;
    int status;
} FiorenHttpBuf;

static inline void fioren_http_close_extra_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (d) {
        int dfd = dirfd(d);
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (!isdigit((unsigned char)de->d_name[0])) continue;
            int fd = atoi(de->d_name);
            if (fd >= 3 && fd != dfd) close(fd);
        }
        closedir(d);
        return;
    }
    long maxfd = sysconf(_SC_OPEN_MAX);
    if (maxfd < 3 || maxfd > 4096) maxfd = 1024;
    for (int fd = 3; fd < (int)maxfd; fd++) close(fd);
}

static inline void fioren_http_buf_free(FiorenHttpBuf *b) {
    if (!b) return;
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->status = 0;
}

static inline int64_t fioren_http_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000LL);
}

static inline bool fioren_http_has_cntrl(const char *s) {
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (c < 0x20 || c == 0x7f) return true;
    }
    return false;
}

typedef struct {
    bool https;
    char host[256];
    char port[16];
    char path[1024];
    bool is_ipv6;
} FiorenParsedUrl;

static inline bool fioren_http_parse_url(const char *url, FiorenParsedUrl *u) {
    if (!url || !u || fioren_http_has_cntrl(url)) return false;
    memset(u, 0, sizeof(*u));

    const char *p = NULL;
    if (strncasecmp(url, "https://", 8) == 0) {
        u->https = true;
        p = url + 8;
        snprintf(u->port, sizeof(u->port), "443");
    } else if (strncasecmp(url, "http://", 7) == 0) {
        u->https = false;
        p = url + 7;
        snprintf(u->port, sizeof(u->port), "80");
    } else {
        return false;
    }

    const char *slash = strpbrk(p, "/?#");
    size_t auth_len = slash ? (size_t)(slash - p) : strlen(p);
    if (auth_len == 0 || auth_len >= sizeof(u->host) + sizeof(u->port) + 4) return false;

    /* Reject userinfo (@) in authority. */
    if (memchr(p, '@', auth_len) != NULL) return false;

    if (*p == '[') {
        const char *rb = memchr(p + 1, ']', auth_len - 1);
        if (!rb) return false;
        size_t hlen = (size_t)(rb - (p + 1));
        if (hlen == 0 || hlen >= sizeof(u->host)) return false;
        memcpy(u->host, p + 1, hlen);
        u->host[hlen] = '\0';
        u->is_ipv6 = true;
        const char *after = rb + 1;
        size_t rem = (size_t)((p + auth_len) - after);
        if (rem > 0) {
            if (*after != ':' || rem <= 1 || rem - 1 >= sizeof(u->port)) return false;
            for (size_t i = 1; i < rem; i++)
                if (!isdigit((unsigned char)after[i])) return false;
            memcpy(u->port, after + 1, rem - 1);
            u->port[rem - 1] = '\0';
        }
    } else {
        const char *colon = memchr(p, ':', auth_len);
        size_t hlen = colon ? (size_t)(colon - p) : auth_len;
        if (hlen == 0 || hlen >= sizeof(u->host)) return false;
        memcpy(u->host, p, hlen);
        u->host[hlen] = '\0';
        if (colon) {
            size_t plen = (size_t)((p + auth_len) - (colon + 1));
            if (plen == 0 || plen >= sizeof(u->port)) return false;
            for (size_t i = 0; i < plen; i++)
                if (!isdigit((unsigned char)colon[1 + i])) return false;
            memcpy(u->port, colon + 1, plen);
            u->port[plen] = '\0';
        }
    }

    long port_num = strtol(u->port, NULL, 10);
    if (port_num < 1 || port_num > 65535) return false;

    if (!slash) {
        snprintf(u->path, sizeof(u->path), "/");
    } else {
        /* Strip #fragment before sending over wire */
        const char *hash = strchr(slash, '#');
        size_t plen = hash ? (size_t)(hash - slash) : strlen(slash);
        if (*slash == '?') {
            if (plen + 2 >= sizeof(u->path)) return false;
            u->path[0] = '/';
            memcpy(u->path + 1, slash, plen);
            u->path[1 + plen] = '\0';
        } else if (*slash == '#') {
            snprintf(u->path, sizeof(u->path), "/");
        } else {
            if (plen == 0 || plen >= sizeof(u->path)) return false;
            memcpy(u->path, slash, plen);
            u->path[plen] = '\0';
        }
    }
    return true;
}

static inline bool fioren_http_is_ip_literal(const char *host) {
    struct in_addr a4;
    struct in6_addr a6;
    return inet_pton(AF_INET, host, &a4) == 1 || inet_pton(AF_INET6, host, &a6) == 1;
}

static inline bool fioren_http_wait_fd(int fd, short events, int64_t deadline_ms) {
    for (;;) {
        int64_t rem = deadline_ms - fioren_http_now_ms();
        if (rem <= 0) return false;
        int wait_ms = rem > INT_MAX ? INT_MAX : (int)rem;
        struct pollfd pfd = { .fd = fd, .events = events };
        int r = poll(&pfd, 1, wait_ms);
        if (r > 0) return true;
        if (r == 0) return false;
        if (errno != EINTR) return false;
    }
}

static inline int fioren_http_connect_tcp(const char *host, const char *port, int64_t deadline_ms) {
    struct addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    struct addrinfo *res = NULL;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res)
        return -1;

    int sock = -1;
    for (struct addrinfo *ai = res; ai != NULL; ai = ai->ai_next) {
        if (fioren_http_now_ms() >= deadline_ms) break;
        int fd = socket(ai->ai_family, ai->ai_socktype | SOCK_NONBLOCK | SOCK_CLOEXEC, ai->ai_protocol);
        if (fd < 0) continue;
        int rc = connect(fd, ai->ai_addr, ai->ai_addrlen);
        if (rc == 0) {
            sock = fd;
            break;
        }
        if (errno == EINPROGRESS) {
            if (fioren_http_wait_fd(fd, POLLOUT, deadline_ms)) {
                int so_err = 0;
                socklen_t slen = sizeof(so_err);
                if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &so_err, &slen) == 0 && so_err == 0) {
                    sock = fd;
                    break;
                }
            }
        }
        close(fd);
    }
    freeaddrinfo(res);
    return sock;
}

typedef struct {
    int fd;
    SSL_CTX *ctx;
    SSL *ssl;
} FiorenHttpConn;

static inline void fioren_http_conn_close(FiorenHttpConn *c) {
    if (!c) return;
    if (c->ssl) {
        SSL_free(c->ssl);
        c->ssl = NULL;
    }
    if (c->ctx) {
        SSL_CTX_free(c->ctx);
        c->ctx = NULL;
    }
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
}

static inline bool fioren_http_conn_open(FiorenHttpConn *c, const FiorenParsedUrl *u, int64_t deadline_ms) {
    memset(c, 0, sizeof(*c));
    c->fd = fioren_http_connect_tcp(u->host, u->port, deadline_ms);
    if (c->fd < 0) return false;
    if (!u->https) return true;

    c->ctx = SSL_CTX_new(TLS_client_method());
    if (!c->ctx) { fioren_http_conn_close(c); return false; }
    SSL_CTX_set_min_proto_version(c->ctx, TLS1_2_VERSION);
    (void)SSL_CTX_set_default_verify_paths(c->ctx);
    if (access("/etc/ssl/certs/ca-certificates.crt", R_OK) == 0)
        (void)SSL_CTX_load_verify_locations(c->ctx, "/etc/ssl/certs/ca-certificates.crt", NULL);
    SSL_CTX_set_verify(c->ctx, SSL_VERIFY_PEER, NULL);

    c->ssl = SSL_new(c->ctx);
    if (!c->ssl) { fioren_http_conn_close(c); return false; }
    SSL_set_fd(c->ssl, c->fd);

    if (fioren_http_is_ip_literal(u->host)) {
        X509_VERIFY_PARAM *vp = SSL_get0_param(c->ssl);
        if (!vp || X509_VERIFY_PARAM_set1_ip_asc(vp, u->host) != 1) {
            fioren_http_conn_close(c);
            return false;
        }
    } else {
        if (SSL_set_tlsext_host_name(c->ssl, u->host) != 1 ||
            SSL_set1_host(c->ssl, u->host) != 1) {
            fioren_http_conn_close(c);
            return false;
        }
    }

    for (;;) {
        int rc = SSL_connect(c->ssl);
        if (rc == 1) return true;
        int err = SSL_get_error(c->ssl, rc);
        if (err == SSL_ERROR_WANT_READ) {
            if (!fioren_http_wait_fd(c->fd, POLLIN, deadline_ms)) break;
        } else if (err == SSL_ERROR_WANT_WRITE) {
            if (!fioren_http_wait_fd(c->fd, POLLOUT, deadline_ms)) break;
        } else {
            break;
        }
    }
    fioren_http_conn_close(c);
    return false;
}

static inline bool fioren_http_write_all(FiorenHttpConn *c, const void *buf, size_t len, int64_t deadline_ms) {
    const unsigned char *p = (const unsigned char *)buf;
    size_t off = 0;
    while (off < len) {
        if (c->ssl) {
            int n = SSL_write(c->ssl, p + off, (int)((len - off) > 16384 ? 16384 : (len - off)));
            if (n > 0) { off += (size_t)n; continue; }
            int err = SSL_get_error(c->ssl, n);
            if (err == SSL_ERROR_WANT_READ) {
                if (!fioren_http_wait_fd(c->fd, POLLIN, deadline_ms)) return false;
            } else if (err == SSL_ERROR_WANT_WRITE) {
                if (!fioren_http_wait_fd(c->fd, POLLOUT, deadline_ms)) return false;
            } else {
                return false;
            }
        } else {
            ssize_t n = send(c->fd, p + off, len - off, MSG_NOSIGNAL);
            if (n > 0) { off += (size_t)n; continue; }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (!fioren_http_wait_fd(c->fd, POLLOUT, deadline_ms)) return false;
                continue;
            }
            return false;
        }
    }
    return true;
}

/* Returns >0 bytes read, 0 on clean EOF, -1 on error/timeout. */
static inline ssize_t fioren_http_read_some(FiorenHttpConn *c, void *buf, size_t cap, int64_t deadline_ms) {
    for (;;) {
        if (c->ssl) {
            int n = SSL_read(c->ssl, buf, (int)(cap > 16384 ? 16384 : cap));
            if (n > 0) return n;
            int err = SSL_get_error(c->ssl, n);
            if (err == SSL_ERROR_ZERO_RETURN) return 0;
            if (err == SSL_ERROR_WANT_READ) {
                if (!fioren_http_wait_fd(c->fd, POLLIN, deadline_ms)) return -1;
            } else if (err == SSL_ERROR_WANT_WRITE) {
                if (!fioren_http_wait_fd(c->fd, POLLOUT, deadline_ms)) return -1;
            } else if (err == SSL_ERROR_SYSCALL && n == 0) {
                return 0;
            } else {
                return -1;
            }
        } else {
            ssize_t n = recv(c->fd, buf, cap, 0);
            if (n >= 0) return n;
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (!fioren_http_wait_fd(c->fd, POLLIN, deadline_ms)) return -1;
                continue;
            }
            return -1;
        }
    }
}

static inline bool fioren_http_buf_append(unsigned char **buf, size_t *len, size_t *cap,
                                   const void *src, size_t n, size_t max_bytes) {
    if (n == 0) return true;
    if (*len > max_bytes || n > max_bytes - *len) return false;
    size_t need = *len + n + 1;
    if (need > *cap) {
        size_t ncap = (*cap == 0) ? 4096 : *cap;
        while (ncap < need) {
            if (ncap > max_bytes / 2 + 1) { ncap = max_bytes + 1; break; }
            ncap *= 2;
        }
        if (ncap < need) ncap = need;
        unsigned char *nb = realloc(*buf, ncap);
        if (!nb) return false;
        *buf = nb;
        *cap = ncap;
    }
    memcpy(*buf + *len, src, n);
    *len += n;
    (*buf)[*len] = 0;
    return true;
}

static inline bool fioren_http_decode_chunked(const unsigned char *raw, size_t raw_len,
                                       size_t max_bytes, unsigned char **out, size_t *out_len) {
    *out = NULL;
    *out_len = 0;
    size_t cap = 0;
    size_t pos = 0;

    for (;;) {
        const unsigned char *eol = memchr(raw + pos, '\n', raw_len - pos);
        if (!eol) { free(*out); *out = NULL; return false; }
        size_t line_len = (size_t)(eol - (raw + pos));
        if (line_len > 0 && raw[pos + line_len - 1] == '\r') line_len--;

        /* Parse hex chunk size (ignore optional ;chunk-ext) */
        size_t i = 0;
        while (i < line_len && (raw[pos + i] == ' ' || raw[pos + i] == '\t')) i++;
        if (i >= line_len || !isxdigit(raw[pos + i])) { free(*out); *out = NULL; return false; }
        uint64_t csz = 0;
        while (i < line_len && isxdigit(raw[pos + i])) {
            unsigned char ch = raw[pos + i++];
            uint64_t v = (ch >= '0' && ch <= '9') ? (uint64_t)(ch - '0')
                       : (ch >= 'a' && ch <= 'f') ? (uint64_t)(ch - 'a' + 10)
                       : (uint64_t)(ch - 'A' + 10);
            if (csz > (UINT64_MAX >> 4)) { free(*out); *out = NULL; return false; }
            csz = (csz << 4) | v;
        }
        pos = (size_t)(eol - raw) + 1;
        if (csz == 0) {
            if (!*out) {
                *out = calloc(1, 1);
                if (!*out) return false;
            }
            return true;
        }
        if (csz > raw_len - pos) { free(*out); *out = NULL; return false; }
        if (!fioren_http_buf_append(out, out_len, &cap, raw + pos, (size_t)csz, max_bytes)) {
            free(*out);
            *out = NULL;
            return false;
        }
        pos += (size_t)csz;
        if (pos + 1 < raw_len && raw[pos] == '\r' && raw[pos + 1] == '\n') pos += 2;
        else if (pos < raw_len && raw[pos] == '\n') pos += 1;
        else { free(*out); *out = NULL; return false; }
    }
}

static inline bool fioren_http_resolve_redirect(const FiorenParsedUrl *base, const char *loc,
                                         char *dst, size_t dst_cap) {
    if (!loc || !loc[0] || fioren_http_has_cntrl(loc)) return false;
    if (strncasecmp(loc, "http://", 7) == 0 || strncasecmp(loc, "https://", 8) == 0) {
        return (size_t)snprintf(dst, dst_cap, "%s", loc) < dst_cap;
    }
    if (strncmp(loc, "//", 2) == 0) {
        return (size_t)snprintf(dst, dst_cap, "%s:%s", base->https ? "https" : "http", loc) < dst_cap;
    }
    bool default_port = (base->https && strcmp(base->port, "443") == 0) ||
                        (!base->https && strcmp(base->port, "80") == 0);
    char hostport[300];
    if (base->is_ipv6) {
        if (default_port) snprintf(hostport, sizeof(hostport), "[%s]", base->host);
        else snprintf(hostport, sizeof(hostport), "[%s]:%s", base->host, base->port);
    } else {
        if (default_port) snprintf(hostport, sizeof(hostport), "%s", base->host);
        else snprintf(hostport, sizeof(hostport), "%s:%s", base->host, base->port);
    }
    if (loc[0] == '/') {
        return (size_t)snprintf(dst, dst_cap, "%s://%s%s",
                                base->https ? "https" : "http", hostport, loc) < dst_cap;
    }
    /* Relative to current directory */
    const char *slash = strrchr(base->path, '/');
    size_t dirlen = slash ? (size_t)(slash - base->path + 1) : 1;
    char dir[1024];
    if (dirlen >= sizeof(dir)) return false;
    memcpy(dir, base->path, dirlen);
    dir[dirlen] = '\0';
    return (size_t)snprintf(dst, dst_cap, "%s://%s%s%s",
                            base->https ? "https" : "http", hostport, dir, loc) < dst_cap;
}

static inline bool fioren_http_get(const char *url, const char *user_agent,
                            size_t max_bytes, int timeout_ms, FiorenHttpBuf *out) {
    if (!url || !out || max_bytes == 0 || timeout_ms <= 0) return false;
    memset(out, 0, sizeof(*out));
    if (!user_agent || !user_agent[0]) user_agent = "fioren-http";

    int64_t deadline = fioren_http_now_ms() + (int64_t)timeout_ms;
    char cur_url[1536];
    if ((size_t)snprintf(cur_url, sizeof(cur_url), "%s", url) >= sizeof(cur_url))
        return false;

    for (int hop = 0; hop <= 5; hop++) {
        FiorenParsedUrl pu;
        if (!fioren_http_parse_url(cur_url, &pu)) return false;

        FiorenHttpConn conn;
        if (!fioren_http_conn_open(&conn, &pu, deadline)) return false;

        bool default_port = (pu.https && strcmp(pu.port, "443") == 0) ||
                            (!pu.https && strcmp(pu.port, "80") == 0);
        char host_hdr[300];
        if (pu.is_ipv6) {
            if (default_port) snprintf(host_hdr, sizeof(host_hdr), "[%s]", pu.host);
            else snprintf(host_hdr, sizeof(host_hdr), "[%s]:%s", pu.host, pu.port);
        } else {
            if (default_port) snprintf(host_hdr, sizeof(host_hdr), "%s", pu.host);
            else snprintf(host_hdr, sizeof(host_hdr), "%s:%s", pu.host, pu.port);
        }

        char req[2048];
        int req_len = snprintf(
            req, sizeof(req),
            "GET %s HTTP/1.1\r\n"
            "Host: %s\r\n"
            "User-Agent: %s\r\n"
            "Accept: */*\r\n"
            "Accept-Encoding: identity\r\n"
            "Connection: close\r\n\r\n",
            pu.path, host_hdr, user_agent);
        if (req_len <= 0 || (size_t)req_len >= sizeof(req) ||
            !fioren_http_write_all(&conn, req, (size_t)req_len, deadline)) {
            fioren_http_conn_close(&conn);
            return false;
        }

        /* Read response headers (capped at 32 KiB) */
        unsigned char *raw = NULL;
        size_t raw_len = 0, raw_cap = 0;
        size_t hdr_end = 0;
        const size_t max_hdr = 32768;
        const size_t raw_cap_limit = max_bytes + max_hdr + 65536;

        while (hdr_end == 0) {
            unsigned char tmp[4096];
            ssize_t r = fioren_http_read_some(&conn, tmp, sizeof(tmp), deadline);
            if (r <= 0) {
                free(raw);
                fioren_http_conn_close(&conn);
                return false;
            }
            if (!fioren_http_buf_append(&raw, &raw_len, &raw_cap, tmp, (size_t)r, raw_cap_limit)) {
                free(raw);
                fioren_http_conn_close(&conn);
                return false;
            }
            for (size_t i = 0; i + 3 < raw_len; i++) {
                if (raw[i] == '\r' && raw[i + 1] == '\n' && raw[i + 2] == '\r' && raw[i + 3] == '\n') {
                    hdr_end = i + 4;
                    break;
                }
            }
            if (hdr_end == 0 && raw_len > max_hdr) {
                free(raw);
                fioren_http_conn_close(&conn);
                return false;
            }
        }

        /* Parse status code & headers */
        char *hdr_str = malloc(hdr_end + 1);
        if (!hdr_str) { free(raw); fioren_http_conn_close(&conn); return false; }
        memcpy(hdr_str, raw, hdr_end);
        hdr_str[hdr_end] = '\0';

        int status = 0;
        if (strncasecmp(hdr_str, "HTTP/", 5) == 0) {
            const char *sp = strchr(hdr_str, ' ');
            if (sp) status = atoi(sp + 1);
        }

        bool is_chunked = false;
        bool has_cl = false;
        size_t content_len = 0;
        char location[1536] = "";

        char *line = strstr(hdr_str, "\r\n");
        if (line) line += 2;
        while (line && *line) {
            char *next = strstr(line, "\r\n");
            if (next) *next = '\0';
            if (*line == '\0') break;
            char *colon = strchr(line, ':');
            if (colon) {
                *colon = '\0';
                char *val = colon + 1;
                while (*val == ' ' || *val == '\t') val++;
                size_t vl = strlen(val);
                while (vl > 0 && (val[vl - 1] == ' ' || val[vl - 1] == '\t')) val[--vl] = '\0';
                if (strcasecmp(line, "Transfer-Encoding") == 0) {
                    for (char *q = val; *q; q++) *q = (char)tolower((unsigned char)*q);
                    if (strstr(val, "chunked") != NULL) is_chunked = true;
                } else if (strcasecmp(line, "Content-Length") == 0) {
                    char *endp = NULL;
                    errno = 0;
                    unsigned long long cl = strtoull(val, &endp, 10);
                    if (errno == 0 && endp != val && *endp == '\0') {
                        has_cl = true;
                        content_len = (size_t)cl;
                    }
                } else if (strcasecmp(line, "Location") == 0) {
                    snprintf(location, sizeof(location), "%s", val);
                }
            }
            if (!next) break;
            line = next + 2;
        }
        free(hdr_str);

        /* Follow HTTP redirects */
        if ((status == 301 || status == 302 || status == 303 || status == 307 || status == 308) &&
            location[0]) {
            free(raw);
            fioren_http_conn_close(&conn);
            char next_url[1536];
            if (hop >= 5 || !fioren_http_resolve_redirect(&pu, location, next_url, sizeof(next_url)))
                return false;
            snprintf(cur_url, sizeof(cur_url), "%s", next_url);
            continue;
        }

        if (status < 200 || status >= 300) {
            free(raw);
            fioren_http_conn_close(&conn);
            return false;
        }
        if (has_cl && !is_chunked && content_len > max_bytes) {
            free(raw);
            fioren_http_conn_close(&conn);
            return false;
        }

        /* Collect body bytes */
        unsigned char *body = NULL;
        size_t body_len = 0, body_cap = 0;
        size_t body_limit = is_chunked ? (max_bytes + 65536) : max_bytes;
        if (raw_len > hdr_end) {
            if (!fioren_http_buf_append(&body, &body_len, &body_cap,
                                        raw + hdr_end, raw_len - hdr_end, body_limit)) {
                free(raw);
                free(body);
                fioren_http_conn_close(&conn);
                return false;
            }
        }
        free(raw);
        raw = NULL;

        for (;;) {
            if (has_cl && !is_chunked && body_len >= content_len)
                break;
            unsigned char tmp[8192];
            ssize_t r = fioren_http_read_some(&conn, tmp, sizeof(tmp), deadline);
            if (r == 0) break;
            if (r < 0) {
                free(body);
                fioren_http_conn_close(&conn);
                return false;
            }
            if (!fioren_http_buf_append(&body, &body_len, &body_cap, tmp, (size_t)r, body_limit)) {
                free(body);
                fioren_http_conn_close(&conn);
                return false;
            }
        }
        fioren_http_conn_close(&conn);

        if (is_chunked) {
            unsigned char *dec = NULL;
            size_t dec_len = 0;
            bool ok = body && fioren_http_decode_chunked(body, body_len, max_bytes, &dec, &dec_len);
            free(body);
            if (!ok) return false;
            out->data = dec;
            out->len = dec_len;
            out->status = status;
            return true;
        }

        if (has_cl && body_len < content_len) {
            free(body);
            return false;
        }
        if (has_cl && body_len > content_len) {
            body_len = content_len;
            body[body_len] = 0;
        }
        if (!body) {
            body = calloc(1, 1);
            if (!body) return false;
        }
        out->data = body;
        out->len = body_len;
        out->status = status;
        return true;
    }
    return false;
}

static inline bool fioren_http_write_atomic_file(const char *dst_path, const void *data, size_t len) {
    if (!dst_path || !dst_path[0] || !data || len == 0) return false;
    char tmp[PATH_MAX];
    if ((size_t)snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", dst_path, (long)getpid()) >= sizeof(tmp))
        return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    const unsigned char *p = (const unsigned char *)data;
    size_t rem = len;
    bool ok = true;
    while (rem > 0) {
        ssize_t w = write(fd, p, rem);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (w == 0) { ok = false; break; }
        p += (size_t)w;
        rem -= (size_t)w;
    }
    if (close(fd) != 0) ok = false;
    if (!ok || rename(tmp, dst_path) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

static inline bool fioren_http_download_atomic(const char *url, const char *dst_path,
                                        const char *user_agent, size_t max_bytes, int timeout_ms) {
    FiorenHttpBuf buf;
    if (!fioren_http_get(url, user_agent, max_bytes, timeout_ms, &buf))
        return false;
    bool ok = (buf.len > 0 && buf.len <= max_bytes &&
               fioren_http_write_atomic_file(dst_path, buf.data, buf.len));
    fioren_http_buf_free(&buf);
    return ok;
}

/* ---- Minimal depth-aware JSON helpers for weather API ---- */

static inline const char *fioren_json_skip_ws(const char *p, const char *end) {
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')) p++;
    return p;
}

static inline const char *fioren_json_skip_string(const char *p, const char *end) {
    if (p >= end || *p != '"') return p;
    p++;
    while (p < end) {
        if (*p == '\\') {
            p += (p + 1 < end) ? 2 : 1;
            continue;
        }
        if (*p == '"') return p + 1;
        p++;
    }
    return end;
}

static inline const char *fioren_json_skip_value(const char *p, const char *end) {
    p = fioren_json_skip_ws(p, end);
    if (p >= end) return end;
    if (*p == '"') return fioren_json_skip_string(p, end);
    if (*p == '{' || *p == '[') {
        char open_c = *p, close_c = (open_c == '{') ? '}' : ']';
        int depth = 1;
        p++;
        while (p < end && depth > 0) {
            if (*p == '"') { p = fioren_json_skip_string(p, end); continue; }
            if (*p == open_c) depth++;
            else if (*p == close_c) depth--;
            p++;
        }
        return p;
    }
    while (p < end && *p != ',' && *p != '}' && *p != ']' &&
           *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
        p++;
    return p;
}

/* Find top-level member value inside a JSON object slice [obj, obj + len). */
static inline bool fioren_json_obj_member(const char *obj, size_t len, const char *key,
                                   const char **val_start, size_t *val_len) {
    const char *p = obj, *end = obj + len;
    p = fioren_json_skip_ws(p, end);
    if (p >= end || *p != '{') return false;
    p++;
    size_t klen = strlen(key);

    for (;;) {
        p = fioren_json_skip_ws(p, end);
        if (p >= end || *p == '}') return false;
        if (*p != '"') return false;
        const char *ks = p + 1;
        const char *ke = fioren_json_skip_string(p, end);
        if (ke <= ks || *(ke - 1) != '"') return false;
        size_t cur_klen = (size_t)((ke - 1) - ks);
        p = fioren_json_skip_ws(ke, end);
        if (p >= end || *p != ':') return false;
        p = fioren_json_skip_ws(p + 1, end);
        const char *vs = p;
        const char *ve = fioren_json_skip_value(vs, end);
        if (cur_klen == klen && memcmp(ks, key, klen) == 0) {
            *val_start = vs;
            *val_len = (size_t)(ve - vs);
            return true;
        }
        p = fioren_json_skip_ws(ve, end);
        if (p < end && *p == ',') { p++; continue; }
        return false;
    }
}

static inline bool fioren_json_obj_number(const char *obj, size_t len, const char *key, double *out) {
    const char *vs = NULL;
    size_t vl = 0;
    if (!fioren_json_obj_member(obj, len, key, &vs, &vl) || vl == 0 || vl >= 64)
        return false;
    if (*vs != '-' && !isdigit((unsigned char)*vs)) return false;
    char tmp[64];
    memcpy(tmp, vs, vl);
    tmp[vl] = '\0';
    char *ep = NULL;
    errno = 0;
    double v = strtod(tmp, &ep);
    if (errno != 0 || ep == tmp || *ep != '\0') return false;
    *out = v;
    return true;
}

#endif /* FIOREN_HTTP_H */

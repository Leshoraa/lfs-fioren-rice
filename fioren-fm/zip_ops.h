#ifndef FIOREN_FM_ZIP_OPS_H
#define FIOREN_FM_ZIP_OPS_H

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#include <zlib.h>

/* Classic non-ZIP64 limits plus a per-entry memory cap to prevent ZIP-bomb OOM DoS. */
#define ZIP_MAX_ENTRIES      65535
#define ZIP_MAX_DEPTH        128
#define ZIP_MAX_EXTRACT_SIZE (512u * 1024u * 1024u)

typedef struct {
    char *name;
    uint32_t crc;
    uint32_t comp_size;
    uint32_t orig_size;
    uint32_t offset;
    uint16_t method;
    uint16_t mod_time;
    uint16_t mod_date;
    uint32_t ext_attr;
} ZipCdRec;

typedef struct {
    ZipCdRec *recs;
    int count;
    int cap;
    FILE *fp;
    int files_added;
} ZipWriter;

static inline void zw_u16(FILE *f, uint16_t v) {
    unsigned char b[2] = { (unsigned char)(v & 0xff), (unsigned char)((v >> 8) & 0xff) };
    fwrite(b, 1, 2, f);
}

static inline void zw_u32(FILE *f, uint32_t v) {
    unsigned char b[4] = {
        (unsigned char)(v & 0xff),
        (unsigned char)((v >> 8) & 0xff),
        (unsigned char)((v >> 16) & 0xff),
        (unsigned char)((v >> 24) & 0xff),
    };
    fwrite(b, 1, 4, f);
}

static inline uint16_t zr_u16(const unsigned char *b) {
    return (uint16_t)b[0] | ((uint16_t)b[1] << 8);
}

static inline uint32_t zr_u32(const unsigned char *b) {
    return (uint32_t)b[0] | ((uint32_t)b[1] << 8) | ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
}

static void zip_dos_datetime(time_t t, uint16_t *mt, uint16_t *md) {
    struct tm tm_buf;
    struct tm *tm = localtime_r(&t, &tm_buf);
    if (!tm || tm->tm_year < 80) {
        *mt = 0;
        *md = (1u << 5) | 1u;
        return;
    }
    *mt = (uint16_t)(((tm->tm_hour & 0x1f) << 11) | ((tm->tm_min & 0x3f) << 5) | ((tm->tm_sec / 2) & 0x1f));
    *md = (uint16_t)((((tm->tm_year - 80) & 0x7f) << 9) | (((tm->tm_mon + 1) & 0x0f) << 5) | (tm->tm_mday & 0x1f));
}

static bool zip_push_rec(ZipWriter *zw, const char *arcname, uint32_t crc, uint32_t comp_sz,
                         uint32_t orig_sz, uint32_t off, uint16_t method, uint16_t mt,
                         uint16_t md, uint32_t ext_attr) {
    if (zw->count >= ZIP_MAX_ENTRIES) return false;
    char *nm = strdup(arcname);
    if (!nm) return false;
    if (zw->count >= zw->cap) {
        int nc = zw->cap ? zw->cap * 2 : 32;
        ZipCdRec *nr = realloc(zw->recs, (size_t)nc * sizeof(*nr));
        if (!nr) { free(nm); return false; }
        zw->recs = nr;
        zw->cap = nc;
    }
    ZipCdRec *r = &zw->recs[zw->count++];
    r->name = nm;
    r->crc = crc;
    r->comp_size = comp_sz;
    r->orig_size = orig_sz;
    r->offset = off;
    r->method = method;
    r->mod_time = mt;
    r->mod_date = md;
    r->ext_attr = ext_attr;
    return true;
}

static bool zip_add_file(ZipWriter *zw, const char *full, const char *arcname, const struct stat *st) {
    size_t alen = strlen(arcname);
    if (alen == 0 || alen > UINT16_MAX) return false;
    if (st->st_size < 0 || (uint64_t)st->st_size > UINT32_MAX) return false;
    long off_l = ftell(zw->fp);
    if (off_l < 0 || (uint64_t)off_l > UINT32_MAX) return false;

    FILE *in = fopen(full, "rbe");
    if (!in) return false;
    uint32_t orig_sz = (uint32_t)st->st_size;

    unsigned char *raw = orig_sz ? malloc(orig_sz) : NULL;
    if (orig_sz && !raw) { fclose(in); return false; }
    if (orig_sz && fread(raw, 1, orig_sz, in) != orig_sz) {
        free(raw);
        fclose(in);
        return false;
    }
    fclose(in);

    uint32_t crc = raw ? (uint32_t)crc32(crc32(0L, Z_NULL, 0), raw, orig_sz) : 0;
    uint16_t method = 0, mt = 0, md = 0;
    zip_dos_datetime(st->st_mtime, &mt, &md);

    unsigned char *comp = NULL;
    uint32_t comp_sz = orig_sz;
    if (orig_sz >= 32) {
        uLongf ccap = compressBound(orig_sz) + 16;
        if (ccap <= UINT32_MAX) comp = malloc(ccap);
        if (comp) {
            z_stream zs;
            memset(&zs, 0, sizeof(zs));
            if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -MAX_WBITS, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
                zs.next_in = raw;
                zs.avail_in = orig_sz;
                zs.next_out = comp;
                zs.avail_out = (uInt)ccap;
                if (deflate(&zs, Z_FINISH) == Z_STREAM_END && zs.total_out < orig_sz) {
                    comp_sz = (uint32_t)zs.total_out;
                    method = 8;
                }
                deflateEnd(&zs);
            }
        }
    }

    uint32_t off = (uint32_t)off_l;
    uint16_t nlen = (uint16_t)alen;
    if ((uint64_t)off + 30u + nlen + comp_sz > UINT32_MAX) {
        free(comp);
        free(raw);
        return false;
    }
    zw_u32(zw->fp, 0x04034b50u);
    zw_u16(zw->fp, 20);
    zw_u16(zw->fp, 0);
    zw_u16(zw->fp, method);
    zw_u16(zw->fp, mt);
    zw_u16(zw->fp, md);
    zw_u32(zw->fp, crc);
    zw_u32(zw->fp, comp_sz);
    zw_u32(zw->fp, orig_sz);
    zw_u16(zw->fp, nlen);
    zw_u16(zw->fp, 0);
    fwrite(arcname, 1, nlen, zw->fp);
    if (method == 8) fwrite(comp, 1, comp_sz, zw->fp);
    else if (orig_sz) fwrite(raw, 1, orig_sz, zw->fp);

    free(comp);
    free(raw);
    if (ferror(zw->fp)) return false;
    zw->files_added++;
    return zip_push_rec(zw, arcname, crc, comp_sz, orig_sz, off, method, mt, md,
                        ((uint32_t)(st->st_mode & 0xffff)) << 16);
}

static bool zip_add_dir_entry(ZipWriter *zw, const char *arcname, const struct stat *st) {
    char dname[PATH_MAX];
    size_t l = strlen(arcname);
    if (l == 0 || l + 2 >= sizeof(dname) || l + 1 > UINT16_MAX) return false;
    snprintf(dname, sizeof(dname), "%s%s", arcname, (arcname[l - 1] == '/') ? "" : "/");
    long off_l = ftell(zw->fp);
    if (off_l < 0 || (uint64_t)off_l > UINT32_MAX) return false;
    uint16_t mt = 0, md = 0, nlen = (uint16_t)strlen(dname);
    if ((uint64_t)off_l + 30u + nlen > UINT32_MAX) return false;
    zip_dos_datetime(st->st_mtime, &mt, &md);
    uint32_t off = (uint32_t)off_l;
    zw_u32(zw->fp, 0x04034b50u);
    zw_u16(zw->fp, 20);
    zw_u16(zw->fp, 0);
    zw_u16(zw->fp, 0);
    zw_u16(zw->fp, mt);
    zw_u16(zw->fp, md);
    zw_u32(zw->fp, 0);
    zw_u32(zw->fp, 0);
    zw_u32(zw->fp, 0);
    zw_u16(zw->fp, nlen);
    zw_u16(zw->fp, 0);
    fwrite(dname, 1, nlen, zw->fp);
    if (ferror(zw->fp)) return false;
    return zip_push_rec(zw, dname, 0, 0, 0, off, 0, mt, md,
                        (((uint32_t)(st->st_mode & 0xffff)) << 16) | 0x10u);
}

static bool zip_add_recursive_depth(ZipWriter *zw, const char *full, const char *arcname, int depth) {
    if (depth > ZIP_MAX_DEPTH) return false;
    struct stat st;
    if (lstat(full, &st) != 0) return false;
    if (S_ISREG(st.st_mode))
        return zip_add_file(zw, full, arcname, &st);
    if (S_ISDIR(st.st_mode)) {
        if (!zip_add_dir_entry(zw, arcname, &st)) return false;
        DIR *d = opendir(full);
        if (!d) return false;
        struct dirent *de;
        bool ok = true;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char subf[PATH_MAX], suba[PATH_MAX];
            int nf = snprintf(subf, sizeof(subf), "%s/%s", full, de->d_name);
            int na = snprintf(suba, sizeof(suba), "%s/%s", arcname, de->d_name);
            if (nf < 0 || (size_t)nf >= sizeof(subf) || na < 0 || (size_t)na >= sizeof(suba)) {
                ok = false;
                continue;
            }
            if (!zip_add_recursive_depth(zw, subf, suba, depth + 1)) ok = false;
        }
        closedir(d);
        return ok;
    }
    return true;
}

static bool zip_create(const char *out_path, const char *const *paths, int count,
                       int *out_files, char *err, size_t errlen) {
    ZipWriter zw = {0};
    zw.fp = fopen(out_path, "wbe");
    if (!zw.fp) {
        if (err) snprintf(err, errlen, "cannot create zip: %s", strerror(errno));
        return false;
    }
    bool ok = true;
    for (int i = 0; i < count; i++) {
        const char *p = paths[i];
        const char *base = strrchr(p, '/');
        base = (base && base[1]) ? base + 1 : p;
        if (!zip_add_recursive_depth(&zw, p, base, 0)) ok = false;
    }
    long cd_off_l = ftell(zw.fp);
    if (cd_off_l < 0 || (uint64_t)cd_off_l > UINT32_MAX || zw.count > ZIP_MAX_ENTRIES)
        ok = false;
    uint32_t cd_off = (uint32_t)(cd_off_l > 0 ? cd_off_l : 0);
    if (ok) {
        for (int i = 0; i < zw.count; i++) {
            ZipCdRec *r = &zw.recs[i];
            uint16_t nlen = (uint16_t)strlen(r->name);
            zw_u32(zw.fp, 0x02014b50u);
            zw_u16(zw.fp, 0x0314u); /* unix + v2.0 */
            zw_u16(zw.fp, 20);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, r->method);
            zw_u16(zw.fp, r->mod_time);
            zw_u16(zw.fp, r->mod_date);
            zw_u32(zw.fp, r->crc);
            zw_u32(zw.fp, r->comp_size);
            zw_u32(zw.fp, r->orig_size);
            zw_u16(zw.fp, nlen);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, 0);
            zw_u32(zw.fp, r->ext_attr);
            zw_u32(zw.fp, r->offset);
            fwrite(r->name, 1, nlen, zw.fp);
        }
        long cd_end_l = ftell(zw.fp);
        if (cd_end_l < cd_off_l || (uint64_t)(cd_end_l - cd_off_l) > UINT32_MAX) {
            ok = false;
        } else {
            uint32_t cd_sz = (uint32_t)(cd_end_l - cd_off_l);
            zw_u32(zw.fp, 0x06054b50u);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, 0);
            zw_u16(zw.fp, (uint16_t)zw.count);
            zw_u16(zw.fp, (uint16_t)zw.count);
            zw_u32(zw.fp, cd_sz);
            zw_u32(zw.fp, cd_off);
            zw_u16(zw.fp, 0);
        }
    }
    if (fflush(zw.fp) != 0 || ferror(zw.fp)) ok = false;
    if (fclose(zw.fp) != 0) ok = false;
    for (int i = 0; i < zw.count; i++) free(zw.recs[i].name);
    free(zw.recs);
    if (out_files) *out_files = zw.files_added;
    if (!ok) {
        unlink(out_path);
        if (err) snprintf(err, errlen, "zip creation failed");
    }
    return ok;
}

static bool zip_safe_relpath(const char *name) {
    if (!name || !name[0] || name[0] == '/') return false;
    for (const char *q = name; *q; q++) {
        unsigned char c = (unsigned char)*q;
        if (c == '\\' || c < 0x20) return false;
    }
    const char *p = name;
    while (*p) {
        if (p[0] == '.' && p[1] == '.' && (p[2] == '/' || p[2] == '\0')) return false;
        const char *sl = strchr(p, '/');
        if (!sl) break;
        p = sl + 1;
    }
    return true;
}

static void zip_mkdir_p(const char *path) {
    if (!path || !path[0]) return;
    char tmp[PATH_MAX];
    int n = snprintf(tmp, sizeof(tmp), "%s", path);
    if (n <= 0 || (size_t)n >= sizeof(tmp)) return;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            mkdir(tmp, 0755);
            *p = '/';
        }
    }
    mkdir(tmp, 0755);
}

/* Verify that candidate directory resolves strictly inside dest_real (defeats symlink traversal). */
static bool zip_dir_inside_root(const char *dest_real, const char *cand_dir) {
    char cand_real[PATH_MAX];
    if (!realpath(cand_dir, cand_real)) return false;
    size_t rl = strlen(dest_real);
    if (rl == 0) return false;
    if (strcmp(cand_real, dest_real) == 0) return true;
    if (strncmp(cand_real, dest_real, rl) != 0) return false;
    return dest_real[rl - 1] == '/' || cand_real[rl] == '/';
}

/* Create rel_dir component-by-component under dest_real, rejecting symlinks BEFORE mkdir. */
static bool zip_mkdir_inside_root(const char *dest_real, const char *rel_dir) {
    if (!dest_real || !dest_real[0]) return false;
    if (!rel_dir || !rel_dir[0]) return true;
    char cur[PATH_MAX];
    int n = snprintf(cur, sizeof(cur), "%s", dest_real);
    if (n <= 0 || (size_t)n >= sizeof(cur)) return false;
    size_t cur_len = (size_t)n;
    while (cur_len > 1 && cur[cur_len - 1] == '/') cur[--cur_len] = 0;

    const char *p = rel_dir;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *sl = strchr(p, '/');
        size_t clen = sl ? (size_t)(sl - p) : strlen(p);
        if (clen == 0 || (clen == 1 && p[0] == '.') ||
            (clen == 2 && p[0] == '.' && p[1] == '.'))
            return false;
        if (cur_len + 1 + clen >= sizeof(cur)) return false;
        cur[cur_len++] = '/';
        memcpy(cur + cur_len, p, clen);
        cur_len += clen;
        cur[cur_len] = 0;

        struct stat st;
        if (lstat(cur, &st) == 0) {
            if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) return false;
        } else {
            if (errno != ENOENT) return false;
            if (mkdir(cur, 0755) != 0) {
                if (errno != EEXIST) return false;
                if (lstat(cur, &st) != 0 || S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode))
                    return false;
            }
        }
        p = sl ? sl + 1 : p + clen;
    }
    return zip_dir_inside_root(dest_real, cur);
}

#define ZIP_MAX_TOTAL_EXTRACT_SIZE (2ULL * 1024ULL * 1024ULL * 1024ULL)

static bool zip_write_all_fd(int fd, const unsigned char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        off += (size_t)w;
    }
    return true;
}

static bool zip_extract(const char *zip_path, const char *dest_dir,
                        int *out_files, char *err, size_t errlen) {
    FILE *fp = fopen(zip_path, "rbe");
    if (!fp) {
        if (err) snprintf(err, errlen, "cannot open zip");
        return false;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        if (err) snprintf(err, errlen, "cannot seek zip");
        return false;
    }
    long fsz = ftell(fp);
    if (fsz < 22) {
        fclose(fp);
        if (err) snprintf(err, errlen, "invalid zip file");
        return false;
    }
    long scan = fsz > 65557 ? 65557 : fsz;
    unsigned char *tail = malloc((size_t)scan);
    if (!tail) { fclose(fp); return false; }
    if (fseek(fp, fsz - scan, SEEK_SET) != 0 || fread(tail, 1, (size_t)scan, fp) != (size_t)scan) {
        free(tail);
        fclose(fp);
        return false;
    }
    long eocd = -1;
    for (long i = scan - 22; i >= 0; i--) {
        if (zr_u32(tail + i) == 0x06054b50u) {
            uint16_t clen = zr_u16(tail + i + 20);
            if (i + 22 + (long)clen == scan) {
                eocd = i;
                break;
            }
        }
    }
    if (eocd < 0) {
        free(tail);
        fclose(fp);
        if (err) snprintf(err, errlen, "zip directory not found");
        return false;
    }
    uint16_t nent = zr_u16(tail + eocd + 10);
    uint32_t cd_off = zr_u32(tail + eocd + 16);
    free(tail);
    if ((uint64_t)cd_off >= (uint64_t)fsz) {
        fclose(fp);
        if (err) snprintf(err, errlen, "corrupt zip central directory");
        return false;
    }

    zip_mkdir_p(dest_dir);
    char dest_real[PATH_MAX];
    if (!realpath(dest_dir, dest_real)) {
        fclose(fp);
        if (err) snprintf(err, errlen, "cannot resolve extract destination");
        return false;
    }

    if (fseek(fp, (long)cd_off, SEEK_SET) != 0) {
        fclose(fp);
        return false;
    }
    int extracted = 0;
    uint64_t total_extracted = 0;
    for (uint16_t i = 0; i < nent; i++) {
        unsigned char ch[46];
        if (fread(ch, 1, 46, fp) != 46 || zr_u32(ch) != 0x02014b50u) break;
        uint16_t method = zr_u16(ch + 10);
        uint32_t crc = zr_u32(ch + 16);
        uint32_t csz = zr_u32(ch + 20);
        uint32_t osz = zr_u32(ch + 24);
        uint16_t nlen = zr_u16(ch + 28);
        uint16_t elen = zr_u16(ch + 30);
        uint16_t clen = zr_u16(ch + 32);
        uint32_t ext_attr = zr_u32(ch + 38);
        uint32_t loff = zr_u32(ch + 42);
        char name[PATH_MAX];
        if (nlen >= sizeof(name) || fread(name, 1, nlen, fp) != nlen) break;
        name[nlen] = 0;
        long cur_pos = ftell(fp);
        if (cur_pos < 0) break;
        long next_cd = cur_pos + (long)elen + (long)clen;

        if (!zip_safe_relpath(name)) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        /* Reject Unix symlink entries, per-file and cumulative zip-bomb payloads before alloc. */
        mode_t unix_type = (mode_t)((ext_attr >> 16) & S_IFMT);
        if (unix_type == S_IFLNK || (uint64_t)csz > (uint64_t)fsz ||
            osz > ZIP_MAX_EXTRACT_SIZE ||
            (uint64_t)osz > ZIP_MAX_TOTAL_EXTRACT_SIZE - total_extracted) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        char outp[PATH_MAX];
        int on = snprintf(outp, sizeof(outp), "%s/%s", dest_real, name);
        if (on <= 0 || (size_t)on >= sizeof(outp)) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        if (nlen > 0 && name[nlen - 1] == '/') {
            char rel_dir[PATH_MAX];
            snprintf(rel_dir, sizeof(rel_dir), "%s", name);
            size_t dl = strlen(rel_dir);
            while (dl > 0 && rel_dir[dl - 1] == '/') rel_dir[--dl] = 0;
            if (dl > 0) (void)zip_mkdir_inside_root(dest_real, rel_dir);
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        char rel_parent[PATH_MAX];
        snprintf(rel_parent, sizeof(rel_parent), "%s", name);
        char *sl = strrchr(rel_parent, '/');
        if (sl) {
            *sl = 0;
            if (!zip_mkdir_inside_root(dest_real, rel_parent)) {
                if (fseek(fp, next_cd, SEEK_SET) != 0) break;
                continue;
            }
        }

        if ((uint64_t)loff + 30u > (uint64_t)fsz || fseek(fp, (long)loff, SEEK_SET) != 0) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        unsigned char lh[30];
        if (fread(lh, 1, 30, fp) != 30 || zr_u32(lh) != 0x04034b50u) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }
        uint16_t ln = zr_u16(lh + 26), le = zr_u16(lh + 28);
        uint64_t data_off = (uint64_t)loff + 30u + (uint64_t)ln + (uint64_t)le;
        if (data_off + (uint64_t)csz > (uint64_t)fsz || fseek(fp, (long)data_off, SEEK_SET) != 0) {
            if (fseek(fp, next_cd, SEEK_SET) != 0) break;
            continue;
        }

        unsigned char *cbuf = csz ? malloc(csz) : NULL;
        unsigned char *obuf = osz ? malloc(osz) : NULL;
        bool ok = (!csz || cbuf) && (!osz || obuf);
        if (ok && csz && fread(cbuf, 1, csz, fp) != csz) ok = false;
        if (ok) {
            if (method == 0) {
                if (osz && csz == osz) memcpy(obuf, cbuf, osz);
                else if (osz) ok = false;
            } else if (method == 8) {
                z_stream zs;
                memset(&zs, 0, sizeof(zs));
                if (inflateInit2(&zs, -MAX_WBITS) == Z_OK) {
                    zs.next_in = cbuf;
                    zs.avail_in = csz;
                    zs.next_out = obuf;
                    zs.avail_out = osz;
                    int r = inflate(&zs, Z_FINISH);
                    inflateEnd(&zs);
                    if (r != Z_STREAM_END || zs.total_out != osz) ok = false;
                } else ok = false;
            } else {
                ok = false;
            }
        }
        if (ok) {
            uint32_t got_crc = obuf ? (uint32_t)crc32(crc32(0L, Z_NULL, 0), obuf, osz) : 0;
            if (got_crc == crc) {
                /* O_NOFOLLOW prevents overwriting arbitrary targets via a pre-existing symlink. */
                int ofd = open(outp, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
                if (ofd >= 0) {
                    bool wok = (!osz || zip_write_all_fd(ofd, obuf, osz));
                    mode_t mode = (mode_t)((ext_attr >> 16) & 0777);
                    if (wok && mode) fchmod(ofd, mode);
                    if (close(ofd) != 0) wok = false;
                    if (wok) {
                        extracted++;
                        total_extracted += (uint64_t)osz;
                    }
                    else unlink(outp);
                }
            }
        }
        free(cbuf);
        free(obuf);
        if (fseek(fp, next_cd, SEEK_SET) != 0) break;
    }
    fclose(fp);
    if (out_files) *out_files = extracted;
    if (extracted == 0 && nent > 0) {
        if (err) snprintf(err, errlen, "no files extracted from zip");
        return false;
    }
    return true;
}

#endif

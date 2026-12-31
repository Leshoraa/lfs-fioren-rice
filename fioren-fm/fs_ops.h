#ifndef FIOREN_FM_FS_OPS_H
#define FIOREN_FM_FS_OPS_H

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "config.h"
#include "zip_ops.h"

#define FM_MAX_ENTRIES 4096
#define FM_MAX_DEVS 24
#define FM_MAX_SEL_PATHS 512
#define FS_MAX_DEPTH 128

typedef struct {
    char name[256];
    char full[1024];
    char exec_cmd[512];
    bool is_dir;
    bool is_symlink;
    bool is_exec;
    bool is_hidden;
    bool is_desktop;
    bool selected;
    bool thumb_queued;
    bool thumb_failed;
    int img_w;
    int img_h;
    off_t size;
    time_t mtime;
    mode_t mode;
    uid_t uid;
    gid_t gid;
    unsigned char *thumb_px; /* ARGB32 premul buffer from worker thread */
    int thumb_w;
    int thumb_h;
    int thumb_stride;
} FmEntry;

typedef struct {
    char label[64];
    char mount[512];
    char dev[256];
    uint64_t free_bytes;
    uint64_t total_bytes;
} FmDevice;

static inline bool fs_is_archive(const char *n) {
    if (!n) return false;
    size_t l = strlen(n);
    const char *exts[] = {
        ".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst",
        ".tgz", ".txz", ".tbz2", ".tzst", ".tar", ".zip", ".7z", ".gz", ".xz", ".bz2", ".zst"
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        size_t el = strlen(exts[i]);
        if (l >= el && !strcasecmp(n + l - el, exts[i])) return true;
    }
    return false;
}

static inline bool fs_is_zip(const char *n) {
    if (!n) return false;
    size_t l = strlen(n);
    return l >= 4 && !strcasecmp(n + l - 4, ".zip");
}

static inline bool fs_is_tar_archive(const char *n) {
    if (!n) return false;
    size_t l = strlen(n);
    const char *exts[] = {
        ".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst",
        ".tgz", ".txz", ".tbz2", ".tzst", ".tar"
    };
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        size_t el = strlen(exts[i]);
        if (l >= el && !strcasecmp(n + l - el, exts[i])) return true;
    }
    return false;
}

/* Formats decoded in-process by stb_image (excludes WebP, which fioren-view decodes via libwebp). */
static inline bool fs_is_stbi_image(const char *n) {
    if (!n) return false;
    const char *d = strrchr(n, '.');
    if (!d) return false;
    return !strcasecmp(d, ".jpg") || !strcasecmp(d, ".jpeg") ||
           !strcasecmp(d, ".png") || !strcasecmp(d, ".bmp") ||
           !strcasecmp(d, ".gif");
}

static inline bool fs_is_image(const char *n) {
    if (!n) return false;
    if (fs_is_stbi_image(n)) return true;
    const char *d = strrchr(n, '.');
    return d && !strcasecmp(d, ".webp");
}

static inline bool fs_is_video(const char *n) {
    if (!n) return false;
    const char *d = strrchr(n, '.');
    if (!d) return false;
    return !strcasecmp(d, ".mp4") || !strcasecmp(d, ".mkv") ||
           !strcasecmp(d, ".webm") || !strcasecmp(d, ".mov") ||
           !strcasecmp(d, ".avi") || !strcasecmp(d, ".m4v") ||
           !strcasecmp(d, ".ts") || !strcasecmp(d, ".flv");
}

static inline bool fs_is_script(const char *n, bool exec) {
    if (exec) return true;
    if (!n) return false;
    const char *d = strrchr(n, '.');
    return d && (!strcasecmp(d, ".sh") || !strcasecmp(d, ".py") || !strcasecmp(d, ".pl"));
}

static const char *fs_ext(const char *n) {
    if (!n) return "";
    const char *d = strrchr(n, '.');
    if (!d || d == n) return "";
    return d + 1;
}

static const char *fs_file_type(const FmEntry *e) {
    if (e->is_desktop) return "App";
    if (e->is_dir) return e->is_symlink ? "Link/Dir" : "Folder";
    if (fs_is_image(e->name)) return "Image";
    if (fs_is_video(e->name)) return "Video";
    if (fs_is_zip(e->name)) return "ZIP";
    if (fs_is_tar_archive(e->name)) return "Archive";
    if (fs_is_archive(e->name)) return "Archive";
    if (fs_is_script(e->name, e->is_exec)) return "Script";
    const char *ext = fs_ext(e->name);
    if (!ext[0]) return e->is_symlink ? "Link" : "File";
    return ext;
}

static void fs_fmt_size(off_t sz, char *out, size_t cap) {
    static const char *const u[] = { "B", "KiB", "MiB", "GiB", "TiB" };
    if (sz < 0) sz = 0;
    double v = (double)sz;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; i++; }
    if (i == 0) snprintf(out, cap, "%lld B", (long long)sz);
    else snprintf(out, cap, "%.1f %s", v, u[i]);
}

static void fs_fmt_mode(mode_t m, char *out, size_t cap) {
    char t = S_ISDIR(m) ? 'd' : (S_ISLNK(m) ? 'l' : '-');
    snprintf(out, cap, "%c%c%c%c%c%c%c%c%c%c (%04o)",
             t,
             (m & S_IRUSR) ? 'r' : '-', (m & S_IWUSR) ? 'w' : '-', (m & S_IXUSR) ? 'x' : '-',
             (m & S_IRGRP) ? 'r' : '-', (m & S_IWGRP) ? 'w' : '-', (m & S_IXGRP) ? 'x' : '-',
             (m & S_IROTH) ? 'r' : '-', (m & S_IWOTH) ? 'w' : '-', (m & S_IXOTH) ? 'x' : '-',
             (unsigned)(m & 07777));
}

static void fs_owner_str(uid_t uid, gid_t gid, char *out, size_t cap) {
    struct passwd *pw = getpwuid(uid);
    struct group *gr = getgrgid(gid);
    snprintf(out, cap, "%s:%s", pw ? pw->pw_name : "?", gr ? gr->gr_name : "?");
}

static void fs_clean_path(const char *in, char *out, size_t cap) {
    if (!in || !in[0]) {
        snprintf(out, cap, "/");
        return;
    }
    char tmp[PATH_MAX];
    fm_expand_home(in, tmp, sizeof(tmp));
    /* Strip file:// prefix if passed via URI */
    if (!strncmp(tmp, "file://", 7)) {
        memmove(tmp, tmp + 7, strlen(tmp + 7) + 1);
    }
    char res[PATH_MAX];
    if (realpath(tmp, res) != NULL) {
        snprintf(out, cap, "%s", res);
        return;
    }
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    snprintf(out, cap, "%s", tmp);
}

static void fs_parent_dir(const char *path, char *out, size_t cap) {
    if (!path || !path[0] || !strcmp(path, "/")) {
        snprintf(out, cap, "/");
        return;
    }
    char tmp[1024];
    snprintf(tmp, sizeof(tmp), "%s", path);
    size_t n = strlen(tmp);
    while (n > 1 && tmp[n - 1] == '/') tmp[--n] = 0;
    char *sl = strrchr(tmp, '/');
    if (!sl || sl == tmp) snprintf(out, cap, "/");
    else { *sl = 0; snprintf(out, cap, "%s", tmp); }
}

static void fs_join_path(const char *dir, const char *name, char *out, size_t cap) {
    if (!strcmp(dir, "/")) snprintf(out, cap, "/%s", name);
    else snprintf(out, cap, "%s/%s", dir, name);
}

static const char *fs_basename_ptr(const char *path) {
    const char *sl = strrchr(path, '/');
    return (sl && sl[1]) ? sl + 1 : path;
}

static bool fs_contains_ci(const char *hay, const char *needle) {
    if (!needle || !needle[0]) return true;
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        if (strncasecmp(p, needle, nl) == 0) return true;
    }
    return false;
}

static void fs_strip_archive_ext(const char *name, char *out, size_t cap) {
    snprintf(out, cap, "%s", name);
    const char *exts[] = {
        ".tar.gz", ".tar.xz", ".tar.bz2", ".tar.zst",
        ".tgz", ".txz", ".tbz2", ".tzst", ".tar", ".zip"
    };
    size_t l = strlen(out);
    for (size_t i = 0; i < sizeof(exts) / sizeof(exts[0]); i++) {
        size_t el = strlen(exts[i]);
        if (l > el && !strcasecmp(out + l - el, exts[i])) {
            out[l - el] = 0;
            return;
        }
    }
}

static bool fs_unique_path(const char *dir, const char *name, char *out, size_t cap) {
    fs_join_path(dir, name, out, cap);
    struct stat st;
    if (lstat(out, &st) != 0) return true;

    char stem[512], ext[128];
    const char *dot = strrchr(name, '.');
    if (dot && dot != name) {
        size_t sl = (size_t)(dot - name);
        if (sl >= sizeof(stem)) sl = sizeof(stem) - 1;
        memcpy(stem, name, sl);
        stem[sl] = 0;
        snprintf(ext, sizeof(ext), "%s", dot);
    } else {
        snprintf(stem, sizeof(stem), "%s", name);
        ext[0] = 0;
    }
    for (int i = 1; i < 10000; i++) {
        char cand[768];
        snprintf(cand, sizeof(cand), "%s_%d%s", stem, i, ext);
        fs_join_path(dir, cand, out, cap);
        if (lstat(out, &st) != 0) return true;
    }
    /* High-entropy fallback so caller never silently overwrites an existing file. */
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    char cand[768];
    snprintf(cand, sizeof(cand), "%s_%ld_%ld%s", stem, (long)getpid(), (long)ts.tv_nsec, ext);
    fs_join_path(dir, cand, out, cap);
    return lstat(out, &st) != 0;
}

/* Global sort context for qsort */
static FmSortCol g_sort_col_ctx = SORT_NAME;
static bool g_sort_asc_ctx = true;
static bool g_sort_dirs_first_ctx = true;

static int fs_cmp_entry(const void *a, const void *b) {
    const FmEntry *ea = (const FmEntry *)a;
    const FmEntry *eb = (const FmEntry *)b;
    if (g_sort_dirs_first_ctx && ea->is_dir != eb->is_dir)
        return ea->is_dir ? -1 : 1;
    int r = 0;
    switch (g_sort_col_ctx) {
    case SORT_SIZE:
        if (ea->size < eb->size) r = -1;
        else if (ea->size > eb->size) r = 1;
        break;
    case SORT_TYPE:
        r = strcasecmp(fs_file_type(ea), fs_file_type(eb));
        break;
    case SORT_MTIME:
        if (ea->mtime < eb->mtime) r = -1;
        else if (ea->mtime > eb->mtime) r = 1;
        break;
    case SORT_NAME:
    default:
        r = strcasecmp(ea->name, eb->name);
        break;
    }
    if (r == 0) r = strcasecmp(ea->name, eb->name);
    return g_sort_asc_ctx ? r : -r;
}

static void fs_sort_entries(FmEntry *entries, int count, FmSortCol col, bool asc, bool dirs_first) {
    if (count <= 1) return;
    g_sort_col_ctx = col;
    g_sort_asc_ctx = asc;
    g_sort_dirs_first_ctx = dirs_first;
    qsort(entries, (size_t)count, sizeof(FmEntry), fs_cmp_entry);
}

static void fs_free_entries_thumbs(FmEntry *entries, int count) {
    for (int i = 0; i < count; i++) {
        free(entries[i].thumb_px);
        entries[i].thumb_px = NULL;
    }
}

static int fs_scan_dir(const char *dir, FmEntry *out, int cap,
                       bool show_hidden, FmSortCol col, bool asc, bool dirs_first,
                       const char *filter, int *out_hidden) {
    DIR *d = opendir(dir);
    if (!d) {
        if (out_hidden) *out_hidden = 0;
        return -1;
    }
    int n = 0, hid = 0;
    struct dirent *de;
    while ((de = readdir(d))) {
        if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
        bool is_hid = (de->d_name[0] == '.');
        if (is_hid) hid++;
        if (is_hid && !show_hidden) continue;
        if (filter && filter[0] && !fs_contains_ci(de->d_name, filter)) continue;
        if (n >= cap) continue;
        FmEntry *e = &out[n];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", de->d_name);
        fs_join_path(dir, de->d_name, e->full, sizeof(e->full));
        e->is_hidden = is_hid;
        struct stat lst, st;
        if (lstat(e->full, &lst) == 0) {
            e->is_symlink = S_ISLNK(lst.st_mode);
            if (stat(e->full, &st) == 0) {
                e->is_dir = S_ISDIR(st.st_mode);
                e->is_exec = !e->is_dir && (st.st_mode & (S_IXUSR | S_IXGRP | S_IXOTH));
                e->size = st.st_size;
                e->mtime = st.st_mtime;
                e->mode = st.st_mode;
                e->uid = st.st_uid;
                e->gid = st.st_gid;
            } else {
                e->size = lst.st_size;
                e->mtime = lst.st_mtime;
                e->mode = lst.st_mode;
                e->uid = lst.st_uid;
                e->gid = lst.st_gid;
            }
        }
        n++;
    }
    closedir(d);
    fs_sort_entries(out, n, col, asc, dirs_first);
    if (out_hidden) *out_hidden = hid;
    return n;
}

static bool fs_parse_desktop_file(const char *path, char *name, size_t ncap,
                                  char *exec_cmd, size_t ecap, bool *nodisp) {
    FILE *f = fopen(path, "r");
    if (!f) return false;
    bool in_entry = false;
    name[0] = 0;
    exec_cmd[0] = 0;
    *nodisp = false;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        size_t l = strlen(line);
        while (l > 0 && (line[l - 1] == '\n' || line[l - 1] == '\r')) line[--l] = 0;
        if (line[0] == '[') {
            in_entry = !strcmp(line, "[Desktop Entry]");
            continue;
        }
        if (!in_entry) continue;
        if (!strncmp(line, "Name=", 5) && !name[0])
            snprintf(name, ncap, "%s", line + 5);
        else if (!strncmp(line, "Exec=", 5) && !exec_cmd[0])
            snprintf(exec_cmd, ecap, "%s", line + 5);
        else if (!strncmp(line, "NoDisplay=true", 14))
            *nodisp = true;
    }
    fclose(f);
    if (*nodisp || !name[0] || !exec_cmd[0]) return false;
    return true;
}

static int fs_scan_applications(FmEntry *out, int cap, const char *filter) {
    char user_apps[512];
    fm_expand_home("~/.local/share/applications", user_apps, sizeof(user_apps));
    const char *dirs[2] = { user_apps, "/usr/share/applications" };
    int n = 0;
    for (int di = 0; di < 2; di++) {
        DIR *d = opendir(dirs[di]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d)) && n < cap) {
            size_t l = strlen(de->d_name);
            if (l < 9 || strcmp(de->d_name + l - 8, ".desktop") != 0) continue;
            char full[1024], name[256], cmd[512];
            bool nodisp = false;
            fs_join_path(dirs[di], de->d_name, full, sizeof(full));
            if (!fs_parse_desktop_file(full, name, sizeof(name), cmd, sizeof(cmd), &nodisp)) continue;
            if (filter && filter[0] && !fs_contains_ci(name, filter)) continue;
            bool dup = false;
            for (int i = 0; i < n; i++)
                if (!strcasecmp(out[i].name, name)) { dup = true; break; }
            if (dup) continue;
            FmEntry *e = &out[n++];
            memset(e, 0, sizeof(*e));
            snprintf(e->name, sizeof(e->name), "%s", name);
            snprintf(e->full, sizeof(e->full), "%s", full);
            snprintf(e->exec_cmd, sizeof(e->exec_cmd), "%s", cmd);
            e->is_desktop = true;
            struct stat st;
            if (stat(full, &st) == 0) {
                e->size = st.st_size;
                e->mtime = st.st_mtime;
                e->mode = st.st_mode;
            }
        }
        closedir(d);
    }
    fs_sort_entries(out, n, SORT_NAME, true, false);
    return n;
}

static void fs_lookup_dev_label(const char *dev, char *label, size_t cap) {
    label[0] = 0;
    DIR *d = opendir("/dev/disk/by-label");
    if (!d) return;
    char dev_real[PATH_MAX];
    if (realpath(dev, dev_real) == NULL) snprintf(dev_real, sizeof(dev_real), "%s", dev);
    struct dirent *de;
    while ((de = readdir(d))) {
        if (de->d_name[0] == '.') continue;
        char lp[PATH_MAX], tr[PATH_MAX];
        snprintf(lp, sizeof(lp), "/dev/disk/by-label/%s", de->d_name);
        if (realpath(lp, tr) != NULL && !strcmp(tr, dev_real)) {
            /* Decode \x20 escapes */
            size_t j = 0;
            for (size_t i = 0; de->d_name[i] && j + 1 < cap; i++) {
                if (de->d_name[i] == '\\' && de->d_name[i + 1] == 'x' &&
                    isxdigit((unsigned char)de->d_name[i + 2]) &&
                    isxdigit((unsigned char)de->d_name[i + 3])) {
                    unsigned v = 0;
                    sscanf(de->d_name + i + 2, "%02x", &v);
                    label[j++] = (char)v;
                    i += 3;
                } else {
                    label[j++] = de->d_name[i];
                }
            }
            label[j] = 0;
            break;
        }
    }
    closedir(d);
}

static int fs_scan_devices(FmDevice *devs, int cap) {
    FILE *f = fopen("/proc/mounts", "r");
    if (!f) return 0;
    int n = 0;
    char line[1024];
    while (fgets(line, sizeof(line), f) && n < cap) {
        char dev[256], mnt[512], fstype[64];
        if (sscanf(line, "%255s %511s %63s", dev, mnt, fstype) != 3) continue;
        if (strncmp(dev, "/dev/", 5) != 0) continue;
        if (!strncmp(dev, "/dev/loop", 9)) continue;
        if (!strcmp(fstype, "devtmpfs") || !strcmp(fstype, "proc") ||
            !strcmp(fstype, "sysfs") || !strcmp(fstype, "tmpfs") ||
            !strcmp(fstype, "efivarfs")) continue;
        /* Unescape \040 */
        char mclean[512];
        size_t j = 0;
        for (size_t i = 0; mnt[i] && j + 1 < sizeof(mclean); i++) {
            if (mnt[i] == '\\' && isdigit((unsigned char)mnt[i + 1]) &&
                isdigit((unsigned char)mnt[i + 2]) && isdigit((unsigned char)mnt[i + 3])) {
                mclean[j++] = (char)((mnt[i + 1] - '0') * 64 + (mnt[i + 2] - '0') * 8 + (mnt[i + 3] - '0'));
                i += 3;
            } else {
                mclean[j++] = mnt[i];
            }
        }
        mclean[j] = 0;
        if (!strcmp(mclean, "/boot") || !strcmp(mclean, "/boot/efi") || !strcmp(mclean, "/efi"))
            continue;
        bool dup = false;
        for (int i = 0; i < n; i++)
            if (!strcmp(devs[i].mount, mclean)) { dup = true; break; }
        if (dup) continue;

        FmDevice *dv = &devs[n];
        memset(dv, 0, sizeof(*dv));
        snprintf(dv->dev, sizeof(dv->dev), "%s", dev);
        snprintf(dv->mount, sizeof(dv->mount), "%s", mclean);
        fs_lookup_dev_label(dev, dv->label, sizeof(dv->label));
        if (!dv->label[0]) {
            if (!strcmp(mclean, "/")) snprintf(dv->label, sizeof(dv->label), "Root");
            else snprintf(dv->label, sizeof(dv->label), "%s", fs_basename_ptr(mclean));
        }
        struct statvfs vfs;
        if (statvfs(mclean, &vfs) == 0) {
            dv->free_bytes = (uint64_t)vfs.f_bavail * (uint64_t)vfs.f_frsize;
            dv->total_bytes = (uint64_t)vfs.f_blocks * (uint64_t)vfs.f_frsize;
        }
        n++;
    }
    fclose(f);
    return n;
}

static bool fs_copy_file_raw(const char *src, const char *dst, mode_t mode, char *err, size_t errlen) {
    int in = open(src, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        if (err) snprintf(err, errlen, "read error: %s", strerror(errno));
        return false;
    }
    int out = open(dst, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, mode & 07777);
    if (out < 0) {
        close(in);
        if (err) snprintf(err, errlen, "write error: %s", strerror(errno));
        return false;
    }
    unsigned char buf[65536];
    ssize_t r;
    bool ok = true;
    for (;;) {
        r = read(in, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        if (r == 0) break;
        ssize_t off = 0;
        while (off < r) {
            ssize_t w = write(out, buf + off, (size_t)(r - off));
            if (w < 0) {
                if (errno == EINTR) continue;
                ok = false;
                break;
            }
            if (w == 0) { ok = false; break; }
            off += w;
        }
        if (!ok) break;
    }
    close(in);
    if (close(out) != 0) ok = false;
    if (!ok) {
        unlink(dst);
        if (err) snprintf(err, errlen, "copy failed: %s", strerror(errno));
    }
    return ok;
}

/* Check whether dst is the same path as src or lies inside src (resolving symlinks and "/"). */
static bool fs_is_same_or_subpath(const char *src, const char *dst) {
    char sr[PATH_MAX], dr[PATH_MAX];
    if (!realpath(src, sr)) snprintf(sr, sizeof(sr), "%s", src);
    if (!realpath(dst, dr)) {
        char dpar[PATH_MAX], p_real[PATH_MAX];
        fs_parent_dir(dst, dpar, sizeof(dpar));
        if (realpath(dpar, p_real)) {
            const char *base = fs_basename_ptr(dst);
            fs_join_path(p_real, base, dr, sizeof(dr));
        } else {
            snprintf(dr, sizeof(dr), "%s", dst);
        }
    }
    if (strcmp(sr, "/") == 0) return dr[0] == '/';
    size_t sl = strlen(sr);
    if (strncmp(dr, sr, sl) != 0) return false;
    return dr[sl] == '/' || dr[sl] == '\0';
}

static bool fs_copy_recursive_depth(const char *src, const char *dst, int depth, char *err, size_t errlen) {
    if (depth > FS_MAX_DEPTH) {
        if (err) snprintf(err, errlen, "directory nesting too deep");
        return false;
    }
    struct stat st;
    if (lstat(src, &st) != 0) {
        if (err) snprintf(err, errlen, "stat failed: %s", strerror(errno));
        return false;
    }
    if (S_ISLNK(st.st_mode)) {
        char link[PATH_MAX];
        ssize_t rl = readlink(src, link, sizeof(link) - 1);
        if (rl < 0) return false;
        link[rl] = 0;
        unlink(dst);
        return symlink(link, dst) == 0;
    }
    if (S_ISREG(st.st_mode)) {
        return fs_copy_file_raw(src, dst, st.st_mode, err, errlen);
    }
    if (S_ISDIR(st.st_mode)) {
        if (fs_is_same_or_subpath(src, dst)) {
            if (err) snprintf(err, errlen, "cannot copy folder into itself");
            return false;
        }
        /* Create with owner RWX so read-only (0555) source directories can be populated, then restore mode. */
        bool created = (mkdir(dst, (st.st_mode & 07777) | 0700) == 0);
        if (!created && errno != EEXIST) {
            if (err) snprintf(err, errlen, "mkdir failed: %s", strerror(errno));
            return false;
        }
        DIR *d = opendir(src);
        if (!d) return false;
        struct dirent *de;
        bool ok = true;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sub_s[PATH_MAX], sub_d[PATH_MAX];
            int ns = !strcmp(src, "/") ? snprintf(sub_s, sizeof(sub_s), "/%s", de->d_name)
                                       : snprintf(sub_s, sizeof(sub_s), "%s/%s", src, de->d_name);
            int nd = !strcmp(dst, "/") ? snprintf(sub_d, sizeof(sub_d), "/%s", de->d_name)
                                       : snprintf(sub_d, sizeof(sub_d), "%s/%s", dst, de->d_name);
            if (ns < 0 || (size_t)ns >= sizeof(sub_s) || nd < 0 || (size_t)nd >= sizeof(sub_d)) {
                ok = false;
                continue;
            }
            if (!fs_copy_recursive_depth(sub_s, sub_d, depth + 1, err, errlen)) ok = false;
        }
        closedir(d);
        if (created) chmod(dst, st.st_mode & 07777);
        return ok;
    }
    return true;
}

static bool fs_copy_recursive(const char *src, const char *dst, char *err, size_t errlen) {
    return fs_copy_recursive_depth(src, dst, 0, err, errlen);
}

static bool fs_delete_recursive_depth(const char *path, int depth, char *err, size_t errlen) {
    if (depth > FS_MAX_DEPTH) {
        if (err) snprintf(err, errlen, "directory nesting too deep");
        return false;
    }
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (err) snprintf(err, errlen, "stat failed: %s", strerror(errno));
        return false;
    }
    if (S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode)) {
        DIR *d = opendir(path);
        if (!d) {
            if (err) snprintf(err, errlen, "opendir failed: %s", strerror(errno));
            return false;
        }
        struct dirent *de;
        bool ok = true;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sub[PATH_MAX];
            int ns = !strcmp(path, "/") ? snprintf(sub, sizeof(sub), "/%s", de->d_name)
                                        : snprintf(sub, sizeof(sub), "%s/%s", path, de->d_name);
            if (ns < 0 || (size_t)ns >= sizeof(sub)) { ok = false; continue; }
            if (!fs_delete_recursive_depth(sub, depth + 1, err, errlen)) ok = false;
        }
        closedir(d);
        if (rmdir(path) != 0) {
            if (err) snprintf(err, errlen, "rmdir failed: %s", strerror(errno));
            ok = false;
        }
        return ok;
    }
    if (unlink(path) != 0) {
        if (err) snprintf(err, errlen, "unlink failed: %s", strerror(errno));
        return false;
    }
    return true;
}

static bool fs_delete_recursive(const char *path, char *err, size_t errlen) {
    return fs_delete_recursive_depth(path, 0, err, errlen);
}

static bool fs_move_to_dir(const char *src, const char *dst_dir, char *err, size_t errlen) {
    char parent[PATH_MAX];
    fs_parent_dir(src, parent, sizeof(parent));
    if (!strcmp(parent, dst_dir)) return true; /* no-op move to same dir */
    const char *base = fs_basename_ptr(src);
    char dst[PATH_MAX];
    if (!fs_unique_path(dst_dir, base, dst, sizeof(dst))) {
        if (err) snprintf(err, errlen, "cannot allocate destination name");
        return false;
    }
    if (fs_is_same_or_subpath(src, dst)) {
        if (err) snprintf(err, errlen, "cannot move folder into itself");
        return false;
    }
    if (rename(src, dst) == 0) return true;
    if (errno != EXDEV) {
        if (err) snprintf(err, errlen, "move failed: %s", strerror(errno));
        return false;
    }
    if (!fs_copy_recursive(src, dst, err, errlen)) {
        fs_delete_recursive(dst, NULL, 0);
        return false;
    }
    return fs_delete_recursive(src, err, errlen);
}

static bool fs_copy_to_dir(const char *src, const char *dst_dir, char *err, size_t errlen) {
    const char *base = fs_basename_ptr(src);
    char dst[PATH_MAX];
    if (!fs_unique_path(dst_dir, base, dst, sizeof(dst))) {
        if (err) snprintf(err, errlen, "cannot allocate destination name");
        return false;
    }
    return fs_copy_recursive(src, dst, err, errlen);
}

static void fs_uri_encode_path(const char *path, char *out, size_t cap) {
    size_t j = 0;
    const char *pref = "file://";
    for (size_t i = 0; pref[i] && j + 1 < cap; i++) out[j++] = pref[i];
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; path[i] && j + 4 < cap; i++) {
        unsigned char c = (unsigned char)path[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '/' || c == '-' || c == '_' || c == '.' || c == '~') {
            out[j++] = (char)c;
        } else {
            out[j++] = '%';
            out[j++] = hex[(c >> 4) & 0xf];
            out[j++] = hex[c & 0xf];
        }
    }
    out[j] = 0;
}

static char *fs_build_uri_list(const char *const *paths, int count, const char *gnome_op) {
    size_t cap = (size_t)count * 1200u + 64u;
    char *buf = malloc(cap);
    if (!buf) return NULL;
    size_t off = 0;
    if (gnome_op && gnome_op[0]) {
        off += (size_t)snprintf(buf + off, cap - off, "%s\n", gnome_op);
    }
    for (int i = 0; i < count; i++) {
        char uri[1152];
        fs_uri_encode_path(paths[i], uri, sizeof(uri));
        size_t ul = strlen(uri);
        if (off + ul + 4 >= cap) break;
        memcpy(buf + off, uri, ul);
        off += ul;
        if (gnome_op) buf[off++] = '\n';
        else { buf[off++] = '\r'; buf[off++] = '\n'; }
    }
    buf[off] = 0;
    return buf;
}

static int fs_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int fs_parse_uri_list(const char *buf, size_t len, char out_paths[][1024], int max_paths, bool *out_cut) {
    if (out_cut) *out_cut = false;
    int n = 0;
    size_t i = 0;
    while (i < len && n < max_paths) {
        size_t start = i;
        while (i < len && buf[i] != '\n' && buf[i] != '\r') i++;
        size_t l = i - start;
        while (i < len && (buf[i] == '\n' || buf[i] == '\r')) i++;
        if (l == 0) continue;
        const char *line = buf + start;
        if (line[0] == '#') continue;
        if (l == 3 && !strncmp(line, "cut", 3)) { if (out_cut) *out_cut = true; continue; }
        if (l == 4 && !strncmp(line, "copy", 4)) { if (out_cut) *out_cut = false; continue; }
        if (l > 7 && !strncmp(line, "file://", 7)) {
            line += 7;
            l -= 7;
            /* Skip optional localhost hostname */
            if (l > 9 && !strncmp(line, "localhost", 9) && line[9] == '/') {
                line += 9;
                l -= 9;
            }
        } else if (line[0] != '/') {
            continue;
        }
        size_t j = 0;
        for (size_t k = 0; k < l && j + 1 < 1024; k++) {
            if (line[k] == '%' && k + 2 < l) {
                int a = fs_hex_val(line[k + 1]), b = fs_hex_val(line[k + 2]);
                if (a >= 0 && b >= 0) {
                    out_paths[n][j++] = (char)((a << 4) | b);
                    k += 2;
                    continue;
                }
            }
            out_paths[n][j++] = line[k];
        }
        out_paths[n][j] = 0;
        if (out_paths[n][0] == '/' && access(out_paths[n], F_OK) == 0) n++;
    }
    return n;
}

static void fs_trash_dirs(char *files_dir, size_t fcap, char *info_dir, size_t icap) {
    char base[512];
    fm_expand_home("~/.local/share/Trash", base, sizeof(base));
    snprintf(files_dir, fcap, "%s/files", base);
    snprintf(info_dir, icap, "%s/info", base);
    zip_mkdir_p(files_dir);
    zip_mkdir_p(info_dir);
}

static bool fs_trash_path(const char *src, char *err, size_t errlen) {
    char files_dir[640], info_dir[640];
    fs_trash_dirs(files_dir, sizeof(files_dir), info_dir, sizeof(info_dir));
    const char *base = fs_basename_ptr(src);
    char dst[PATH_MAX];
    if (!fs_unique_path(files_dir, base, dst, sizeof(dst))) {
        if (err) snprintf(err, errlen, "cannot allocate trash name");
        return false;
    }
    if (fs_is_same_or_subpath(src, dst)) {
        if (err) snprintf(err, errlen, "cannot trash parent of Trash");
        return false;
    }
    const char *tname = fs_basename_ptr(dst);

    if (rename(src, dst) != 0) {
        if (errno == EXDEV) {
            if (!fs_copy_recursive(src, dst, err, errlen)) {
                fs_delete_recursive(dst, NULL, 0);
                return false;
            }
            if (!fs_delete_recursive(src, err, errlen))
                return false;
        } else {
            if (err) snprintf(err, errlen, "trash failed: %s", strerror(errno));
            return false;
        }
    }
    char info_path[PATH_MAX], enc[1152], ts[32] = "1970-01-01T00:00:00";
    snprintf(info_path, sizeof(info_path), "%s/%s.trashinfo", info_dir, tname);
    fs_uri_encode_path(src, enc, sizeof(enc));
    const char *p = (!strncmp(enc, "file://", 7)) ? enc + 7 : enc;
    time_t now = time(NULL);
    struct tm tm_buf;
    struct tm *tm = localtime_r(&now, &tm_buf);
    if (tm) strftime(ts, sizeof(ts), "%Y-%m-%dT%H:%M:%S", tm);
    FILE *f = fopen(info_path, "we");
    if (f) {
        fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", p, ts);
        fclose(f);
    }
    return true;
}

static bool fs_empty_trash(char *err, size_t errlen) {
    char files_dir[640], info_dir[640];
    fs_trash_dirs(files_dir, sizeof(files_dir), info_dir, sizeof(info_dir));
    const char *dirs[2] = { files_dir, info_dir };
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        DIR *d = opendir(dirs[i]);
        if (!d) continue;
        struct dirent *de;
        while ((de = readdir(d))) {
            if (!strcmp(de->d_name, ".") || !strcmp(de->d_name, "..")) continue;
            char sub[1024];
            fs_join_path(dirs[i], de->d_name, sub, sizeof(sub));
            if (!fs_delete_recursive(sub, err, errlen)) ok = false;
        }
        closedir(d);
    }
    return ok;
}

static int fs_run_cmd_wait(char *const argv[], const char *cwd) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (cwd && chdir(cwd) != 0) _exit(127);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, 0);
            dup2(devnull, 1);
            dup2(devnull, 2);
            if (devnull > 2) close(devnull);
        }
        execvp(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static void fs_spawn_detached(char *const argv[], const char *cwd) {
    pid_t p = fork();
    if (p < 0) return;
    if (p == 0) {
        setsid();
        pid_t p2 = fork();
        if (p2 == 0) {
            if (cwd && chdir(cwd) != 0) {}
            int dn = open("/dev/null", O_RDWR);
            if (dn >= 0) {
                dup2(dn, 0);
                dup2(dn, 1);
                dup2(dn, 2);
                if (dn > 2) close(dn);
            }
            execvp(argv[0], argv);
            _exit(127);
        }
        _exit(0);
    }
    int st = 0;
    while (waitpid(p, &st, 0) < 0 && errno == EINTR) {}
}

/* Parse a Freedesktop Desktop Entry Exec= string into argv without invoking /bin/sh. */
static void fs_spawn_desktop_exec(const char *cmd, const char *cwd) {
    if (!cmd || !cmd[0]) return;
    char storage[1024];
    char *argv[64];
    int argc = 0;
    size_t si = 0;
    const char *p = cmd;

    while (*p && argc < 63) {
        while (*p && isspace((unsigned char)*p)) p++;
        if (!*p) break;

        size_t tok_start = si;
        bool in_dq = false, in_sq = false;
        bool is_field_only = (*p == '%' && p[1] && p[1] != '%' &&
                              (p[2] == '\0' || isspace((unsigned char)p[2])));
        if (is_field_only) {
            p += 2;
            continue;
        }

        while (*p && (in_dq || in_sq || !isspace((unsigned char)*p))) {
            if (in_dq) {
                if (*p == '\\' && p[1]) {
                    p++;
                    if (si + 1 < sizeof(storage)) storage[si++] = *p;
                    p++;
                } else if (*p == '"') {
                    in_dq = false;
                    p++;
                } else if (*p == '%' && p[1]) {
                    if (p[1] == '%') {
                        if (si + 1 < sizeof(storage)) storage[si++] = '%';
                    }
                    p += 2;
                } else {
                    if (si + 1 < sizeof(storage)) storage[si++] = *p;
                    p++;
                }
            } else if (in_sq) {
                if (*p == '\'') { in_sq = false; p++; }
                else {
                    if (si + 1 < sizeof(storage)) storage[si++] = *p;
                    p++;
                }
            } else {
                if (*p == '"') { in_dq = true; p++; }
                else if (*p == '\'') { in_sq = true; p++; }
                else if (*p == '\\' && p[1]) {
                    p++;
                    if (si + 1 < sizeof(storage)) storage[si++] = *p;
                    p++;
                } else if (*p == '%' && p[1]) {
                    if (p[1] == '%') {
                        if (si + 1 < sizeof(storage)) storage[si++] = '%';
                    }
                    p += 2;
                } else {
                    if (si + 1 < sizeof(storage)) storage[si++] = *p;
                    p++;
                }
            }
        }
        if (si > tok_start) {
            if (si < sizeof(storage)) storage[si++] = '\0';
            else break;
            argv[argc++] = &storage[tok_start];
        }
    }
    if (argc == 0) return;
    argv[argc] = NULL;
    fs_spawn_detached(argv, cwd);
}

static void fs_open_default(const char *path) {
    if (fs_is_image(path) || fs_is_video(path)) {
        char *argv[] = { "fioren-view", (char *)path, NULL };
        fs_spawn_detached(argv, NULL);
        return;
    }
    char *argv[] = { "xdg-open", (char *)path, NULL };
    fs_spawn_detached(argv, NULL);
}

static void fs_open_terminal(const char *dir, const char *term) {
    char *argv[] = { (char *)(term && term[0] ? term : "underterm"), NULL };
    fs_spawn_detached(argv, dir);
}

static bool fs_create_tar(const char *out_path, const char *base_dir,
                          const char *const *rel_names, int count, bool use_xz,
                          char *err, size_t errlen) {
    int cap = count + 10;
    char **argv = calloc((size_t)cap, sizeof(char *));
    if (!argv) return false;
    int k = 0;
    argv[k++] = "tar";
    argv[k++] = "--force-local";
    argv[k++] = use_xz ? "-cJf" : "-czf";
    argv[k++] = (char *)out_path;
    argv[k++] = "-C";
    argv[k++] = (char *)base_dir;
    argv[k++] = "--";
    for (int i = 0; i < count; i++) argv[k++] = (char *)rel_names[i];
    argv[k] = NULL;
    int rc = fs_run_cmd_wait(argv, NULL);
    free(argv);
    if (rc != 0) {
        unlink(out_path);
        if (err) snprintf(err, errlen, "tar failed (exit %d)", rc);
        return false;
    }
    return true;
}

static bool fs_extract_archive(const char *arc_path, const char *dest_dir,
                               int *out_files, char *err, size_t errlen) {
    if (fs_is_zip(arc_path))
        return zip_extract(arc_path, dest_dir, out_files, err, errlen);
    zip_mkdir_p(dest_dir);
    char *argv[] = { "tar", "-xf", (char *)arc_path, "-C", (char *)dest_dir, NULL };
    int rc = fs_run_cmd_wait(argv, NULL);
    if (rc != 0) {
        if (err) snprintf(err, errlen, "extract failed (tar exit %d)", rc);
        return false;
    }
    if (out_files) *out_files = 1;
    return true;
}

#endif

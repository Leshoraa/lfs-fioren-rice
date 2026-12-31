#ifndef FIOREN_FM_IMG_OPS_H
#define FIOREN_FM_IMG_OPS_H

#include <math.h>
#include <png.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if FIOREN_HAVE_JPEG
#include <jpeglib.h>
#endif

#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

enum {
    IMG_FMT_JPEG = 0,
    IMG_FMT_PNG = 1,
};

static unsigned char *img_box_resize(const unsigned char *src, int w, int h, int ch, int nw, int nh) {
    if (!src || w <= 0 || h <= 0 || nw <= 0 || nh <= 0 || ch <= 0 || ch > 4)
        return NULL;
    if ((uint64_t)nw * (uint64_t)nh > (uint64_t)32767 * 32767)
        return NULL;
    unsigned char *dst = malloc((size_t)nw * (size_t)nh * (size_t)ch);
    int *xs0 = malloc((size_t)nw * sizeof(int));
    int *xs1 = malloc((size_t)nw * sizeof(int));
    if (!dst || !xs0 || !xs1) {
        free(dst);
        free(xs0);
        free(xs1);
        return NULL;
    }
    for (int x = 0; x < nw; x++) {
        int a = (int)((long long)x * w / nw);
        int b = (int)((long long)(x + 1) * w / nw);
        if (b <= a) b = a + 1;
        if (b > w) b = w;
        xs0[x] = a;
        xs1[x] = b;
    }
    for (int y = 0; y < nh; y++) {
        int y0 = (int)((long long)y * h / nh);
        int y1 = (int)((long long)(y + 1) * h / nh);
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > h) y1 = h;
        unsigned char *orow = dst + (size_t)y * (size_t)nw * (size_t)ch;
        for (int x = 0; x < nw; x++) {
            int bx0 = xs0[x], bx1 = xs1[x];
            uint32_t sum[4] = {0, 0, 0, 0};
            uint32_t cnt = (uint32_t)((y1 - y0) * (bx1 - bx0));
            for (int yy = y0; yy < y1; yy++) {
                const unsigned char *row = src + (size_t)yy * (size_t)w * (size_t)ch;
                for (int xx = bx0; xx < bx1; xx++) {
                    const unsigned char *p = row + (size_t)xx * (size_t)ch;
                    for (int c = 0; c < ch; c++) sum[c] += p[c];
                }
            }
            for (int c = 0; c < ch; c++) orow[(size_t)x * (size_t)ch + c] = (unsigned char)(sum[c] / cnt);
        }
    }
    free(xs0);
    free(xs1);
    return dst;
}

static bool img_write_png(const char *path, const unsigned char *px, int w, int h, int ch) {
    if (!path || !px || w <= 0 || h <= 0 || (ch != 3 && ch != 4)) return false;
    FILE *fp = fopen(path, "wbe");
    if (!fp) return false;
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    if (!png) { fclose(fp); return false; }
    png_infop info = png_create_info_struct(png);
    if (!info) { png_destroy_write_struct(&png, NULL); fclose(fp); return false; }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(fp);
        return false;
    }
    png_init_io(png, fp);
    png_set_compression_level(png, 9);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8,
                 ch == 4 ? PNG_COLOR_TYPE_RGBA : PNG_COLOR_TYPE_RGB,
                 PNG_INTERLACE_NONE, PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_write_info(png, info);
    for (int y = 0; y < h; y++)
        png_write_row(png, (png_const_bytep)(px + (size_t)y * (size_t)w * (size_t)ch));
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    bool ok = (fflush(fp) == 0 && !ferror(fp));
    if (fclose(fp) != 0) ok = false;
    return ok;
}

#if FIOREN_HAVE_JPEG
typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf jb;
} ImgJpgErr;

static void img_jpg_error_exit(j_common_ptr cinfo) {
    ImgJpgErr *err = (ImgJpgErr *)cinfo->err;
    longjmp(err->jb, 1);
}

static bool img_write_jpeg(const char *path, const unsigned char *rgb, int w, int h, int quality) {
    if (!path || !rgb || w <= 0 || h <= 0) return false;
    FILE *fp = fopen(path, "wbe");
    if (!fp) return false;
    struct jpeg_compress_struct cinfo;
    ImgJpgErr jerr;
    memset(&cinfo, 0, sizeof(cinfo));
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = img_jpg_error_exit;
    /* Catch libjpeg fatal errors via setjmp so encoding failures never exit(1) the process. */
    if (setjmp(jerr.jb)) {
        jpeg_destroy_compress(&cinfo);
        fclose(fp);
        return false;
    }
    jpeg_create_compress(&cinfo);
    jpeg_stdio_dest(&cinfo, fp);
    cinfo.image_width = (JDIMENSION)w;
    cinfo.image_height = (JDIMENSION)h;
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, quality, TRUE);
    cinfo.optimize_coding = TRUE;
    jpeg_start_compress(&cinfo, TRUE);
    while (cinfo.next_scanline < cinfo.image_height) {
        JSAMPROW row = (JSAMPROW)(rgb + (size_t)cinfo.next_scanline * (size_t)w * 3u);
        jpeg_write_scanlines(&cinfo, &row, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    bool ok = (fflush(fp) == 0 && !ferror(fp));
    if (fclose(fp) != 0) ok = false;
    return ok;
}
#endif

static bool img_compress_file(const char *src_path, const char *dst_path,
                              int fmt, int quality, int max_side,
                              off_t *out_old_sz, off_t *out_new_sz,
                              char *err, size_t errlen) {
    struct stat st;
    if (stat(src_path, &st) != 0) {
        if (err) snprintf(err, errlen, "cannot read image");
        return false;
    }
    if (out_old_sz) *out_old_sz = st.st_size;
    if (quality < 15) quality = 15;
    if (quality > 95) quality = 95;

    int w = 0, h = 0, comp = 0;
    int ch = (fmt == IMG_FMT_JPEG) ? 3 : 4;
#if !FIOREN_HAVE_JPEG
    if (fmt == IMG_FMT_JPEG) {
        if (err) snprintf(err, errlen, "JPEG encoder unavailable (use PNG)");
        return false;
    }
#endif
    unsigned char *src = stbi_load(src_path, &w, &h, &comp, ch);
    if (!src || w <= 0 || h <= 0 || w > 32767 || h > 32767) {
        if (src) stbi_image_free(src);
        if (err) snprintf(err, errlen, "failed to decode image");
        return false;
    }
    if (fmt == IMG_FMT_PNG && comp == 3) {
        unsigned char *rgb = malloc((size_t)w * (size_t)h * 3u);
        if (rgb) {
            for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
                rgb[i * 3 + 0] = src[i * 4 + 0];
                rgb[i * 3 + 1] = src[i * 4 + 1];
                rgb[i * 3 + 2] = src[i * 4 + 2];
            }
            stbi_image_free(src);
            src = rgb;
            ch = 3;
        }
    }

    unsigned char *use = src;
    bool free_use = false;
    if (max_side >= 64 && (w > max_side || h > max_side)) {
        double f = (double)max_side / (double)(w > h ? w : h);
        int nw = (int)fmax(1.0, lround(w * f));
        int nh = (int)fmax(1.0, lround(h * f));
        unsigned char *rs = img_box_resize(src, w, h, ch, nw, nh);
        if (rs) {
            use = rs;
            free_use = true;
            w = nw;
            h = nh;
        }
    }

    bool ok = false;
#if FIOREN_HAVE_JPEG
    if (fmt == IMG_FMT_JPEG) ok = img_write_jpeg(dst_path, use, w, h, quality);
    else ok = img_write_png(dst_path, use, w, h, ch);
#else
    ok = img_write_png(dst_path, use, w, h, ch);
#endif
    if (free_use) free(use);
    if (ch == 3 && fmt == IMG_FMT_PNG) free(src);
    else stbi_image_free(src);

    if (!ok) {
        unlink(dst_path);
        if (err) snprintf(err, errlen, "failed to write compressed image");
        return false;
    }
    if (stat(dst_path, &st) == 0 && out_new_sz) *out_new_sz = st.st_size;
    return true;
}

#endif

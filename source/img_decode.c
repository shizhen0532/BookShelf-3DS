/*
 * img_decode.c - JPEG/PNG -> RGB565 for BookShelf 3DS.
 *
 * JPEG: libjpeg(-turbo) DCT-scaled decode (1/1, 1/2, 1/4, 1/8) chosen so the
 *       long edge is >= max_dim but as close as possible, then box-downscaled
 *       to exactly fit max_dim preserving aspect ratio.
 * PNG : libpng classic API with setjmp error handling; palette/gray/16-bit/
 *       alpha expanded to RGB888 (alpha composited on white), then downscaled.
 *
 * Hard limits: source side <= 5000 px, allocations <= 64 MiB.
 */
#include "img_decode.h"

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <jpeglib.h>
#include <png.h>

#define IMG_MAX_SIDE       5000
#define IMG_MAX_ALLOC      (64u * 1024u * 1024u)
#define IMG_MAX_PIXELS     (IMG_MAX_ALLOC / 3u)

/* ------------------------------------------------------------------------- */
/* shared helpers                                                           */
/* ------------------------------------------------------------------------- */

static inline uint16_t rgb565(uint32_t r, uint32_t g, uint32_t b)
{
    if (r > 255)
        r = 255;
    if (g > 255)
        g = 255;
    if (b > 255)
        b = 255;
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

static inline uint32_t expand5(uint32_t v)
{
    return (v << 3) | (v >> 2);
}

static inline uint32_t expand6(uint32_t v)
{
    return (v << 2) | (v >> 4);
}

static void targetSize(int w, int h, int max_dim, int *out_w, int *out_h)
{
    int ow = w, oh = h;
    if (w > max_dim || h > max_dim) {
        if ((long long)max_dim * h <= (long long)max_dim * w) {
            ow = max_dim;
            oh = (int)(((long long)h * max_dim + w / 2) / w);
            if (oh < 1)
                oh = 1;
            if (oh > max_dim)
                oh = max_dim;
        } else {
            oh = max_dim;
            ow = (int)(((long long)w * max_dim + h / 2) / h);
            if (ow < 1)
                ow = 1;
            if (ow > max_dim)
                ow = max_dim;
        }
    }
    *out_w = ow;
    *out_h = oh;
}

/* Box-filter an RGB888 image down to fit max_dim, output RGB565. */
static bool rgbToRgb565Scaled(const uint8_t *rgb, int w, int h, int max_dim,
                              Rgb565Image *out)
{
    if (!rgb || w <= 0 || h <= 0 || !out)
        return false;
    int ow, oh;
    targetSize(w, h, max_dim, &ow, &oh);
    if ((uint64_t)ow * (uint64_t)oh > IMG_MAX_PIXELS)
        return false;
    uint16_t *dst = (uint16_t *)malloc((size_t)ow * (size_t)oh * 2);
    if (!dst)
        return false;

    if (ow == w && oh == h) {
        for (int y = 0; y < h; y++) {
            const uint8_t *row = rgb + (size_t)y * (size_t)w * 3;
            for (int x = 0; x < w; x++) {
                dst[(size_t)y * (size_t)w + x] =
                    rgb565(row[x * 3], row[x * 3 + 1], row[x * 3 + 2]);
            }
        }
    } else {
        for (int dy = 0; dy < oh; dy++) {
            int sy0 = (int)(((long long)dy * h) / oh);
            int sy1 = (int)(((long long)(dy + 1) * h) / oh);
            if (sy1 <= sy0)
                sy1 = sy0 + 1;
            for (int dx = 0; dx < ow; dx++) {
                int sx0 = (int)(((long long)dx * w) / ow);
                int sx1 = (int)(((long long)(dx + 1) * w) / ow);
                if (sx1 <= sx0)
                    sx1 = sx0 + 1;
                uint32_t sr = 0, sg = 0, sb = 0, n = 0;
                for (int sy = sy0; sy < sy1; sy++) {
                    const uint8_t *row = rgb + ((size_t)sy * (size_t)w +
                                                (size_t)sx0) * 3;
                    for (int sx = sx0; sx < sx1; sx++) {
                        sr += row[0];
                        sg += row[1];
                        sb += row[2];
                        row += 3;
                        n++;
                    }
                }
                dst[(size_t)dy * (size_t)ow + dx] =
                    rgb565(sr / n, sg / n, sb / n);
            }
        }
    }
    out->pixels = dst;
    out->w = ow;
    out->h = oh;
    return true;
}

/* ------------------------------------------------------------------------- */
/* JPEG                                                                     */
/* ------------------------------------------------------------------------- */

typedef struct {
    struct jpeg_error_mgr pub;
    jmp_buf               jump;
} JpegError;

static struct jpeg_decompress_struct s_jpeg;

static void jpegErrorExit(j_common_ptr cinfo)
{
    JpegError *err = (JpegError *)cinfo->err;
    char message[JMSG_LENGTH_MAX];
    (*cinfo->err->format_message)(cinfo, message);
    printf("[img] jpeg: %s\n", message);
    longjmp(err->jump, 1);
}

static bool decodeJpeg(const uint8_t *data, size_t len, int max_dim,
                       Rgb565Image *out)
{
    static JpegError jerr;
    memset(&s_jpeg, 0, sizeof(s_jpeg));
    memset(&jerr, 0, sizeof(jerr));
    s_jpeg.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = jpegErrorExit;

    uint8_t *volatile rgb = NULL;
    if (setjmp(jerr.jump) != 0) {
        free((void *)rgb);
        jpeg_destroy_decompress(&s_jpeg);
        return false;
    }

    jpeg_create_decompress(&s_jpeg);
    jpeg_mem_src(&s_jpeg, data, (unsigned long)len);
    jpeg_read_header(&s_jpeg, TRUE);

    if (s_jpeg.image_width == 0 || s_jpeg.image_height == 0 ||
        s_jpeg.image_width > IMG_MAX_SIDE || s_jpeg.image_height > IMG_MAX_SIDE) {
        jpeg_destroy_decompress(&s_jpeg);
        return false;
    }

    /* DCT scaling: smallest decode that is still >= max_dim on the long edge */
    long long longEdge = (long long)(s_jpeg.image_width > s_jpeg.image_height
                                         ? s_jpeg.image_width
                                         : s_jpeg.image_height);
    int num = 8; /* 1/1 */
    for (int cand = 1; cand <= 8; cand *= 2) {
        long long decoded = (longEdge * cand + 7) / 8;
        if (decoded >= max_dim) {
            num = cand;
            break;
        }
    }
    s_jpeg.scale_num = (unsigned int)num;
    s_jpeg.scale_denom = 8;
    s_jpeg.out_color_space = JCS_RGB;
    jpeg_start_decompress(&s_jpeg);

    int w = (int)s_jpeg.output_width;
    int h = (int)s_jpeg.output_height;
    if (w <= 0 || h <= 0 || (uint64_t)w * (uint64_t)h > IMG_MAX_PIXELS ||
        (uint64_t)w * (uint64_t)h * 3u > IMG_MAX_ALLOC) {
        jpeg_destroy_decompress(&s_jpeg);
        return false;
    }

    size_t stride = (size_t)w * 3u;
    rgb = (uint8_t *)malloc(stride * (size_t)h);
    if (!rgb) {
        jpeg_destroy_decompress(&s_jpeg);
        return false;
    }
    while (s_jpeg.output_scanline < s_jpeg.output_height) {
        JSAMPROW row = (uint8_t *)rgb + (size_t)s_jpeg.output_scanline * stride;
        (void)jpeg_read_scanlines(&s_jpeg, &row, 1);
    }
    jpeg_finish_decompress(&s_jpeg);
    jpeg_destroy_decompress(&s_jpeg);

    bool ok = rgbToRgb565Scaled((const uint8_t *)rgb, w, h, max_dim, out);
    free((void *)rgb);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* PNG                                                                      */
/* ------------------------------------------------------------------------- */

typedef struct {
    const uint8_t *data;
    size_t         len;
    size_t         pos;
} PngSource;

static void pngReadFn(png_structp png, png_bytep dst, png_size_t count)
{
    PngSource *src = (PngSource *)png_get_io_ptr(png);
    if (!src || src->pos + count > src->len)
        png_error(png, "truncated PNG");
    memcpy(dst, src->data + src->pos, count);
    src->pos += count;
}

static void pngErrorFn(png_structp png, png_const_charp message)
{
    (void)png;
    printf("[img] png: %s\n", message ? message : "decode error");
    longjmp(png_jmpbuf(png), 1);
}

static void pngWarnFn(png_structp png, png_const_charp message)
{
    (void)png;
    (void)message;
}

static bool decodePng(const uint8_t *data, size_t len, int max_dim,
                      Rgb565Image *out)
{
    png_structp png =
        png_create_read_struct(PNG_LIBPNG_VER_STRING, NULL, pngErrorFn,
                               pngWarnFn);
    if (!png)
        return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, NULL, NULL);
        return false;
    }

    uint8_t *volatile raw = NULL;
    uint8_t *volatile flat = NULL;
    png_bytep *volatile rows = NULL;

    if (setjmp(png_jmpbuf(png))) {
        free((void *)rows);
        free((void *)raw);
        free((void *)flat);
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }

    PngSource src;
    src.data = data;
    src.len = len;
    src.pos = 0;
    png_set_read_fn(png, &src, pngReadFn);
    png_read_info(png, info);

    png_uint_32 width = png_get_image_width(png, info);
    png_uint_32 height = png_get_image_height(png, info);
    int bit_depth = png_get_bit_depth(png, info);
    int color_type = png_get_color_type(png, info);

    if (width == 0 || height == 0 || width > IMG_MAX_SIDE ||
        height > IMG_MAX_SIDE)
        png_error(png, "image too large");
    if ((uint64_t)width * (uint64_t)height > IMG_MAX_PIXELS)
        png_error(png, "image too large");

    if (bit_depth == 16)
        png_set_strip_16(png);
    if (color_type == PNG_COLOR_TYPE_PALETTE)
        png_set_palette_to_rgb(png);
    if (color_type == PNG_COLOR_TYPE_GRAY && bit_depth < 8)
        png_set_expand_gray_1_2_4_to_8(png);
    if (png_get_valid(png, info, PNG_INFO_tRNS))
        png_set_tRNS_to_alpha(png);
    if (color_type == PNG_COLOR_TYPE_GRAY ||
        color_type == PNG_COLOR_TYPE_GRAY_ALPHA)
        png_set_gray_to_rgb(png);
    (void)png_set_interlace_handling(png);
    png_read_update_info(png, info);

    int channels = png_get_channels(png, info);
    size_t rowbytes = png_get_rowbytes(png, info);
    if ((channels != 3 && channels != 4) ||
        (uint64_t)rowbytes * (uint64_t)height > IMG_MAX_ALLOC)
        png_error(png, "unsupported PNG layout");

    raw = (uint8_t *)malloc(rowbytes * (size_t)height);
    rows = (png_bytep *)malloc(sizeof(png_bytep) * (size_t)height);
    if (!raw || !rows) {
        free((void *)rows);
        free((void *)raw);
        png_destroy_read_struct(&png, &info, NULL);
        return false;
    }
    for (png_uint_32 y = 0; y < height; y++)
        rows[y] = (png_bytep)(raw + (size_t)y * rowbytes);
    png_read_image(png, rows);
    png_read_end(png, NULL);
    png_destroy_read_struct(&png, &info, NULL);

    int w = (int)width;
    int h = (int)height;
    flat = (uint8_t *)malloc((size_t)w * (size_t)h * 3u);
    if (!flat) {
        free((void *)rows);
        free((void *)raw);
        return false;
    }
    for (int y = 0; y < h; y++) {
        const uint8_t *srcRow = raw + (size_t)y * rowbytes;
        uint8_t *dstRow = flat + (size_t)y * (size_t)w * 3u;
        for (int x = 0; x < w; x++) {
            uint32_t r, g, b;
            if (channels == 4) {
                uint32_t a = srcRow[x * 4 + 3];
                uint32_t inv = 255u - a;
                r = (srcRow[x * 4 + 0] * a + 255u * inv) / 255u;
                g = (srcRow[x * 4 + 1] * a + 255u * inv) / 255u;
                b = (srcRow[x * 4 + 2] * a + 255u * inv) / 255u;
            } else {
                r = srcRow[x * 3 + 0];
                g = srcRow[x * 3 + 1];
                b = srcRow[x * 3 + 2];
            }
            dstRow[x * 3 + 0] = (uint8_t)r;
            dstRow[x * 3 + 1] = (uint8_t)g;
            dstRow[x * 3 + 2] = (uint8_t)b;
        }
    }
    free((void *)rows);
    free((void *)raw);

    bool ok = rgbToRgb565Scaled((const uint8_t *)flat, w, h, max_dim, out);
    free((void *)flat);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* public API                                                               */
/* ------------------------------------------------------------------------- */

bool imgDecodeRgb565(const uint8_t *data, size_t len, int max_dim,
                     Rgb565Image *out)
{
    if (out) {
        out->pixels = NULL;
        out->w = 0;
        out->h = 0;
    }
    if (!data || len < 8 || !out)
        return false;
    if (max_dim < 64)
        max_dim = 64;
    if (max_dim > 1024)
        max_dim = 1024;

    if (data[0] == 0xFF && data[1] == 0xD8)
        return decodeJpeg(data, len, max_dim, out);
    if (data[0] == 0x89 && data[1] == 'P' && data[2] == 'N' && data[3] == 'G')
        return decodePng(data, len, max_dim, out);
    printf("[img] unknown image format (%u bytes)\n", (unsigned)len);
    return false;
}

bool imgScaleRgb565(const Rgb565Image *src, int max_w, int max_h,
                    Rgb565Image *out)
{
    if (out) {
        out->pixels = NULL;
        out->w = 0;
        out->h = 0;
    }
    if (!src || !src->pixels || src->w <= 0 || src->h <= 0 || !out ||
        max_w <= 0 || max_h <= 0)
        return false;

    int w = src->w;
    int h = src->h;
    int ow = w;
    int oh = h;
    if (w > max_w || h > max_h) {
        if ((long long)max_w * h <= (long long)max_h * w) {
            ow = max_w;
            oh = (int)(((long long)h * max_w + w / 2) / w);
            if (oh < 1)
                oh = 1;
            if (oh > max_h)
                oh = max_h;
        } else {
            oh = max_h;
            ow = (int)(((long long)w * max_h + h / 2) / h);
            if (ow < 1)
                ow = 1;
            if (ow > max_w)
                ow = max_w;
        }
    }
    if ((uint64_t)ow * (uint64_t)oh * 2u > IMG_MAX_ALLOC)
        return false;

    uint16_t *dst = (uint16_t *)malloc((size_t)ow * (size_t)oh * 2u);
    if (!dst)
        return false;

    for (int dy = 0; dy < oh; dy++) {
        int sy0 = (int)(((long long)dy * h) / oh);
        int sy1 = (int)(((long long)(dy + 1) * h) / oh);
        if (sy1 <= sy0)
            sy1 = sy0 + 1;
        for (int dx = 0; dx < ow; dx++) {
            int sx0 = (int)(((long long)dx * w) / ow);
            int sx1 = (int)(((long long)(dx + 1) * w) / ow);
            if (sx1 <= sx0)
                sx1 = sx0 + 1;
            uint32_t sr = 0, sg = 0, sb = 0, n = 0;
            for (int sy = sy0; sy < sy1; sy++) {
                const uint16_t *row = src->pixels + (size_t)sy * (size_t)w;
                for (int sx = sx0; sx < sx1; sx++) {
                    uint16_t p = row[sx];
                    sr += expand5((p >> 11) & 0x1F);
                    sg += expand6((p >> 5) & 0x3F);
                    sb += expand5(p & 0x1F);
                    n++;
                }
            }
            dst[(size_t)dy * (size_t)ow + dx] = rgb565(sr / n, sg / n, sb / n);
        }
    }
    out->pixels = dst;
    out->w = ow;
    out->h = oh;
    return true;
}

void imgFree(Rgb565Image *img)
{
    if (!img)
        return;
    free(img->pixels);
    img->pixels = NULL;
    img->w = 0;
    img->h = 0;
}

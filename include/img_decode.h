#pragma once
/*
 * img_decode.h - JPEG/PNG decode + downscale to RGB565 for BookShelf 3DS.
 * Ownership: formats teammate (source/img_decode.c). Contract frozen.
 */
#include <3ds.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint16_t *pixels;   /* w*h RGB565 (native little-endian) */
    int       w, h;
} Rgb565Image;

/* Decode JPEG (libjpeg DCT scaled) or PNG (libpng) from memory. The result is
 * downscaled so that max(w,h) <= max_dim (max_dim is clamped to 64..1024) and
 * still keeps the aspect ratio. Returns false on unsupported/corrupt input. */
bool imgDecodeRgb565(const uint8_t *data, size_t len, int max_dim, Rgb565Image *out);

/* Box-filter downscale of an existing image into (max_w x max_h), preserving
 * aspect ratio, never upscaling. */
bool imgScaleRgb565(const Rgb565Image *src, int max_w, int max_h, Rgb565Image *out);

void imgFree(Rgb565Image *img);

#ifdef __cplusplus
}
#endif

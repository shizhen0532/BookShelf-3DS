/*
 * thumb.c - cover thumbnail cache for the bookshelf.
 *
 * Thumbnails are decoded lazily, ONLY for the selected book (this is a hard
 * performance requirement on the old 3DS: never render/decode the whole
 * library). Results are cached as raw RGB565 so revisiting is instant.
 *
 * Cache file: sdmc:/3ds/Reader/thumbs/<fnv1a64 path>.thb
 *   "THB1" | u16 w | u16 h | w*h u16 RGB565 (native LE)
 */
#include "app.h"
#include "img_decode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define THUMB_CACHE_W 92
#define THUMB_CACHE_H 128
#define THUMB_HDR_LEN 8

static void thumbPath(const char *book_path, char *out, size_t cap)
{
    const uint64_t h = bookPathHash(book_path);
    snprintf(out, cap, APP_THUMB_DIR "/%016llx.thb", (unsigned long long)h);
}

void thumbFree(Thumb *t)
{
    if (!t) return;
    if (t->ok) rdTextureFree(&t->tex);
    memset(t, 0, sizeof(*t));
}

bool thumbLoadCached(const char *book_path, Thumb *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    char path[256];
    thumbPath(book_path, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint8_t hdr[THUMB_HDR_LEN];
    if (fread(hdr, 1, sizeof(hdr), f) != sizeof(hdr) || memcmp(hdr, "THB1", 4)) {
        fclose(f);
        return false;
    }
    const int w = hdr[4] | (hdr[5] << 8);
    const int h = hdr[6] | (hdr[7] << 8);
    if (w <= 0 || h <= 0 || w > 256 || h > 256) { fclose(f); return false; }
    const size_t bytes = (size_t)w * (size_t)h * 2;
    uint16_t *px = (uint16_t *)malloc(bytes);
    if (!px) { fclose(f); return false; }
    if (fread(px, 1, bytes, f) != bytes) {
        free(px);
        fclose(f);
        return false;
    }
    fclose(f);
    const bool ok = rdTextureFromRgb565(px, w, h, &out->tex);
    free(px);
    if (!ok) return false;
    out->ok = true;
    out->src_w = w;
    out->src_h = h;
    return true;
}

static bool saveCache(const char *book_path, const Rgb565Image *img)
{
    char path[256];
    thumbPath(book_path, path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (!f) return false;
    uint8_t hdr[THUMB_HDR_LEN] = {'T', 'H', 'B', '1',
                                  (uint8_t)(img->w & 0xFF), (uint8_t)((img->w >> 8) & 0xFF),
                                  (uint8_t)(img->h & 0xFF), (uint8_t)((img->h >> 8) & 0xFF)};
    bool ok = fwrite(hdr, 1, sizeof(hdr), f) == sizeof(hdr);
    ok = ok && fwrite(img->pixels, 2, (size_t)img->w * (size_t)img->h, f)
                   == (size_t)img->w * (size_t)img->h;
    fclose(f);
    return ok;
}

bool thumbDecode(const char *book_path, Thumb *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    size_t size = 0;
    uint8_t *bytes = bookReadCoverFile(book_path, &size);
    if (!bytes || size == 0) { free(bytes); return false; }
    Rgb565Image big;
    memset(&big, 0, sizeof(big));
    uint64_t t0 = svcGetSystemTick();
    bool ok = imgDecodeRgb565(bytes, size, 192, &big);
    free(bytes);
    if (!ok || !big.pixels) { imgFree(&big); return false; }
    Rgb565Image small;
    memset(&small, 0, sizeof(small));
    ok = imgScaleRgb565(&big, THUMB_CACHE_W, THUMB_CACHE_H, &small);
    imgFree(&big);
    if (!ok || !small.pixels) { imgFree(&small); return false; }
    ok = rdTextureFromRgb565(small.pixels, small.w, small.h, &out->tex);
    if (ok) {
        out->ok = true;
        out->src_w = small.w;
        out->src_h = small.h;
        saveCache(book_path, &small);
    }
    imgFree(&small);
    appLog("thumb: %s -> %dx%d %s in %llums", book_path, out->src_w, out->src_h,
           ok ? "ok" : "fail",
           (unsigned long long)((svcGetSystemTick() - t0) / (SYSCLOCK_ARM11 / 1000)));
    return ok;
}

/* ---------------- procedural cover (books without cover art) ---------------- */
void thumbDrawPlaceholder(float x, float y, float w, float h, const char *title,
                          const char *author, const char *kind)
{
    static const uint32_t palette[6] = {
        TH_RGBA(214, 168, 168, 255), TH_RGBA(168, 190, 214, 255),
        TH_RGBA(178, 208, 178, 255), TH_RGBA(226, 200, 152, 255),
        TH_RGBA(196, 176, 214, 255), TH_RGBA(152, 204, 200, 255)};
    uint32_t acc = 2166136261u;
    if (title)
        for (const char *s = title; *s; s++) acc = (acc ^ (uint8_t)*s) * 16777619u;
    const uint32_t base = palette[acc % 6];
    const uint32_t light = TH_PAPER;

    rdVGradient(x, y, w, h, base, light);
    rdRect(x, y, 3.0f, h, TH_ACCENT);
    rdRect(x + 3.0f, y, 1.0f, h, TH_CARD_LINE);

    textSetSize(14);
    const float pad = 8.0f;
    const float maxw = w - pad * 2.0f;
    /* wrap the title into at most 4 lines by hand */
    char line[64];
    int li = 0;
    float ty = y + 12.0f;
    const char *s = title ? title : "无题";
    while (*s && li < 4) {
        int n = 0;
        line[0] = 0;
        while (*s) {
            int bl = textUtf8Len((unsigned char)*s);
            if (bl <= 0) bl = 1;
            if (textWidth(line) + bl * 14.0f > maxw && n > 0) break;
            int k = 0;
            while (k < bl) { line[n++] = *s++; k++; }
            line[n] = 0;
        }
        if (n == 0) break;
        textDraw(line, x + pad, ty, TH_INK);
        ty += 17.0f;
        li++;
    }
    textSetSize(12);
    if (author && author[0]) {
        textDraw(author, x + pad, y + h - 30.0f, TH_INK_DIM);
    }
    if (kind) textDraw(kind, x + pad, y + h - 16.0f, TH_ACCENT);
}

/*
 * render.c - citro2d renderer core for BookShelf 3DS (see include/render.h).
 *
 * The reading rotation is implemented exactly like the proven iPhone Duo
 * project: after C2D_SceneBegin() a 2D view matrix rotates the whole logical
 * coordinate system for the target.  This makes every primitive (rect, glyph,
 * image) rotate for free, so no per-quad angle math is needed.
 *
 * Logical -> physical mapping (W/H = physical target size):
 *   rot   0 : px = x,        py = y
 *   rot  90 : px = W - y,    py = x
 *   rot 180 : px = W - x,    py = H - y
 *   rot 270 : px = y,        py = H - x
 * Logical sizes: rot 0/180 -> (W,H); rot 90/270 -> (H,W).
 *
 * Texture upload uses the PICA200 8x8 tile + Morton swizzle (same helper as
 * the prior project's photos_sd.c), because C3D_Tex data must be tiled.
 */
#include "render.h"

#include <citro2d.h>
#include <citro3d.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef C2D_DEFAULT_MAX_OBJECTS
#define C2D_DEFAULT_MAX_OBJECTS 4096
#endif

static C3D_RenderTarget *s_top;
static C3D_RenderTarget *s_bottom;
static int  s_rot;        /* 0/90/180/270 */
static int  s_scene;      /* 0 = top, 1 = bottom */
static float s_logW, s_logH;
static bool s_ready;

static C3D_Tex          s_whiteTex;
static Tex3DS_SubTexture s_whiteSub;
static C2D_Image        s_whiteImg;
static C3D_Tex          s_gradTex;
static Tex3DS_SubTexture s_gradSub;
static C2D_Image        s_gradImg;

/* ---------------- PICA200 texel tiling ---------------- */
static inline void writeTexel16(u16 *texels, int texWidth, int x, int y, u16 value)
{
    static const u8 xlut[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const u8 ylut[8] = {0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x28, 0x2A};
    const int tile = ((y >> 3) * (texWidth >> 3) + (x >> 3)) * 64;
    texels[tile + ylut[y & 7] + xlut[x & 7]] = value;
}

static inline void writeTexel32(u32 *texels, int texWidth, int x, int y, u32 value)
{
    static const u8 xlut[8] = {0x00, 0x01, 0x04, 0x05, 0x10, 0x11, 0x14, 0x15};
    static const u8 ylut[8] = {0x00, 0x02, 0x08, 0x0A, 0x20, 0x22, 0x28, 0x2A};
    const int tile = ((y >> 3) * (texWidth >> 3) + (x >> 3)) * 64;
    texels[tile + ylut[y & 7] + xlut[x & 7]] = value;
}

static int nextPow2(int v)
{
    int p = 8;
    while (p < v) p <<= 1;
    return p;
}

/* ---------------- scene / rotation ---------------- */
static void applyView(void)
{
    if (s_rot == 0) {
        C2D_ViewReset();
        return;
    }
    const float W = (s_scene == 0) ? 400.0f : 320.0f;
    const float H = 240.0f;
    C3D_Mtx m;
    Mtx_Identity(&m);
    switch (s_rot) {
    case 90:
        m.r[0].x = 0.0f; m.r[0].y = -1.0f; m.r[0].w = W;
        m.r[1].x = 1.0f; m.r[1].y = 0.0f;  m.r[1].w = 0.0f;
        break;
    case 180:
        m.r[0].x = -1.0f; m.r[0].y = 0.0f;  m.r[0].w = W;
        m.r[1].x = 0.0f;  m.r[1].y = -1.0f; m.r[1].w = H;
        break;
    default: /* 270 */
        m.r[0].x = 0.0f;  m.r[0].y = 1.0f; m.r[0].w = 0.0f;
        m.r[1].x = -1.0f; m.r[1].y = 0.0f; m.r[1].w = H;
        break;
    }
    C2D_ViewRestore(&m);
}

static void sceneBegin(C3D_RenderTarget *target, int which, uint32_t clearColor)
{
    C2D_TargetClear(target, clearColor);
    C2D_SceneBegin(target);
    s_scene = which;
    if (s_rot % 180 == 0) {
        s_logW = (which == 0) ? 400.0f : 320.0f;
        s_logH = 240.0f;
    } else {
        s_logW = 240.0f;
        s_logH = (which == 0) ? 400.0f : 320.0f;
    }
    applyView();
}

/* ---------------- lifecycle ---------------- */
bool rdInit(void)
{
    if (s_ready) return true;

    if (!C3D_Init(C3D_DEFAULT_CMDBUF_SIZE)) return false;
    if (!C2D_Init(C2D_DEFAULT_MAX_OBJECTS)) { C3D_Fini(); return false; }
    C2D_Prepare();

    s_top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    s_bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    if (!s_top || !s_bottom) {
        if (s_top) C3D_RenderTargetDelete(s_top);
        if (s_bottom) C3D_RenderTargetDelete(s_bottom);
        C2D_Fini(); C3D_Fini();
        return false;
    }

    /* 1x1 white texture (8x8POT) used for all solid rectangles */
    memset(&s_whiteTex, 0, sizeof(s_whiteTex));
    if (!C3D_TexInit(&s_whiteTex, 8, 8, GPU_RGB565)) {
        C2D_Fini(); C3D_Fini();
        return false;
    }
    {
        u16 *px = (u16 *)s_whiteTex.data;
        for (int y = 0; y < 8; y++)
            for (int x = 0; x < 8; x++)
                writeTexel16(px, 8, x, y, 0xFFFF);
    }
    C3D_TexFlush(&s_whiteTex);
    C3D_TexSetFilter(&s_whiteTex, GPU_NEAREST, GPU_NEAREST);
    C3D_TexSetWrap(&s_whiteTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    s_whiteSub.width = 8; s_whiteSub.height = 8;
    s_whiteSub.left = 0.0f; s_whiteSub.top = 1.0f;
    s_whiteSub.right = 1.0f; s_whiteSub.bottom = 0.0f;
    s_whiteImg.tex = &s_whiteTex;
    s_whiteImg.subtex = &s_whiteSub;

    /* vertical alpha ramp: white RGB, alpha 255 at the top -> 0 at the bottom */
    memset(&s_gradTex, 0, sizeof(s_gradTex));
    if (!C3D_TexInit(&s_gradTex, 8, 256, GPU_RGBA8)) {
        C3D_TexDelete(&s_whiteTex);
        C2D_Fini(); C3D_Fini();
        return false;
    }
    {
        u32 *px = (u32 *)s_gradTex.data;
        for (int y = 0; y < 256; y++) {
            const u32 a = (u32)(255u * (255u - (u32)y) / 255u);
            const u32 v = (a << 24) | 0x00FFFFFFu;
            for (int x = 0; x < 8; x++) writeTexel32(px, 8, x, y, v);
        }
    }
    C3D_TexFlush(&s_gradTex);
    C3D_TexSetFilter(&s_gradTex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&s_gradTex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);
    s_gradSub.width = 8; s_gradSub.height = 256;
    s_gradSub.left = 0.0f; s_gradSub.top = 1.0f;
    s_gradSub.right = 1.0f; s_gradSub.bottom = 0.0f;
    s_gradImg.tex = &s_gradTex;
    s_gradImg.subtex = &s_gradSub;

    s_rot = 0;
    s_scene = 0;
    s_logW = 400.0f;
    s_logH = 240.0f;
    s_ready = true;
    C2D_Prepare();
    return true;
}

void rdExit(void)
{
    if (!s_ready) return;
    if (s_whiteTex.data) C3D_TexDelete(&s_whiteTex);
    if (s_gradTex.data) C3D_TexDelete(&s_gradTex);
    if (s_top) { C3D_RenderTargetDelete(s_top); s_top = NULL; }
    if (s_bottom) { C3D_RenderTargetDelete(s_bottom); s_bottom = NULL; }
    s_ready = false;
    C2D_Fini();
    C3D_Fini();
}

bool rdReady(void) { return s_ready; }

void rdSetRotation(int degrees)
{
    int d = degrees % 360;
    if (d < 0) d += 360;
    d = ((d + 45) / 90) * 90 % 360;
    s_rot = d;
}

int rdRotation(void) { return s_rot; }
float rdLogW(void) { return s_logW; }
float rdLogH(void) { return s_logH; }

void rdFrameBegin(void) { C3D_FrameBegin(C3D_FRAME_SYNCDRAW); }
void rdFrameEnd(void) { C3D_FrameEnd(0); }
void rdSceneTop(uint32_t clearColor) { sceneBegin(s_top, 0, clearColor); }
void rdSceneBottom(uint32_t clearColor) { sceneBegin(s_bottom, 1, clearColor); }

/* ---------------- primitives ---------------- */
static inline void drawSolid(float x, float y, float w, float h, uint32_t color,
                             float alpha)
{
    if (w <= 0.0f || h <= 0.0f || alpha <= 0.0f) return;
    C2D_ImageTint tint;
    u32 c = color;
    if (alpha < 1.0f) {
        const u32 a = (c >> 24) & 0xFF;
        const u32 na = (u32)((float)a * alpha);
        c = (c & 0x00FFFFFFu) | (na << 24);
    }
    C2D_PlainImageTint(&tint, c, 1.0f);
    C2D_DrawImageAt(s_whiteImg, x, y, 0.0f, &tint, w / 8.0f, h / 8.0f);
}

void rdRect(float x, float y, float w, float h, uint32_t color)
{
    drawSolid(x, y, w, h, color, 1.0f);
}

void rdHLine(float x, float y, float w, uint32_t color)
{
    drawSolid(x, y, w, 1.0f, color, 1.0f);
}

void rdVLine(float x, float y, float h, uint32_t color)
{
    drawSolid(x, y, 1.0f, h, color, 1.0f);
}

void rdVGradient(float x, float y, float w, float h, uint32_t topColor,
                 uint32_t bottomColor)
{
    if (w <= 0.0f || h <= 0.0f) return;
    drawSolid(x, y, w, h, bottomColor, 1.0f);
    C2D_ImageTint tint;
    C2D_PlainImageTint(&tint, topColor, 1.0f);
    C2D_DrawImageAt(s_gradImg, x, y, 0.0f, &tint, w / 8.0f, h / 256.0f);
}

/* solidColor: true  -> tint RGB replaces the texture RGB (font glyphs on a
 *                      white/luma atlas, and the 1x1 white texture)
 *               false -> keep the texture RGB, only modulate alpha (photos)
 * This distinction matters: citro2d's PlainImageTint(color, 1.0f) is a solid
 * tint, which would paint a whole RGB565 photo in one flat colour. */
static void drawImageTinted(C2D_Image img, float x, float y, float w, float h,
                            uint32_t tintColor, float alpha, bool solidColor)
{
    if (!img.tex || !img.subtex || w <= 0.0f || h <= 0.0f || alpha <= 0.0f) return;
    const float sx = w / (float)img.subtex->width;
    const float sy = h / (float)img.subtex->height;
    C2D_ImageTint tint;
    if (solidColor) {
        u32 c = tintColor;
        const u32 a = (u32)((float)((c >> 24) & 0xFF) * alpha);
        c = (c & 0x00FFFFFFu) | (a << 24);
        C2D_PlainImageTint(&tint, c, 1.0f);
        C2D_DrawImageAt(img, x, y, 0.0f, &tint, sx, sy);
    } else if (alpha < 1.0f) {
        C2D_AlphaImageTint(&tint, alpha);
        C2D_DrawImageAt(img, x, y, 0.0f, &tint, sx, sy);
    } else {
        C2D_DrawImageAt(img, x, y, 0.0f, NULL, sx, sy);
    }
}

void rdImage(C2D_Image img, float x, float y, float w, float h, uint32_t tintColor,
             float alpha)
{
    drawImageTinted(img, x, y, w, h, tintColor, alpha, true);
}

void rdImageColor(C2D_Image img, float x, float y, float w, float h, float alpha)
{
    drawImageTinted(img, x, y, w, h, 0xFFFFFFFFu, alpha, false);
}

static void imageContain(C2D_Image img, float x, float y, float w, float h,
                         uint32_t tintColor, float alpha, bool solidColor)
{
    if (!img.tex || !img.subtex) return;
    const float iw = (float)img.subtex->width;
    const float ih = (float)img.subtex->height;
    const float s = fminf(w / iw, h / ih);
    const float dw = iw * s, dh = ih * s;
    drawImageTinted(img, x + (w - dw) * 0.5f, y + (h - dh) * 0.5f, dw, dh,
                    tintColor, alpha, solidColor);
}

void rdImageContain(C2D_Image img, float x, float y, float w, float h,
                    uint32_t tintColor, float alpha)
{
    imageContain(img, x, y, w, h, tintColor, alpha, true);
}

void rdImageColorContain(C2D_Image img, float x, float y, float w, float h, float alpha)
{
    imageContain(img, x, y, w, h, 0xFFFFFFFFu, alpha, false);
}

static void imageCover(C2D_Image img, float x, float y, float w, float h,
                       uint32_t tintColor, float alpha, bool solidColor)
{
    if (!img.tex || !img.subtex || w <= 0.0f || h <= 0.0f) return;
    const float iw = (float)img.subtex->width;
    const float ih = (float)img.subtex->height;
    const float s = fmaxf(w / iw, h / ih);
    const float dw = iw * s, dh = ih * s;        /* full scaled size */
    const float fx = w / dw, fy = h / dh;        /* visible source fraction */
    Tex3DS_SubTexture sub = *img.subtex;
    const float du = sub.right - sub.left;
    const float dv = sub.top - sub.bottom;
    /* crop centered: shrink the sampled region, keep the drawn size at dw x dh
       (the target rect is then exactly filled by the visible part) */
    sub.left   += du * (1.0f - fx) * 0.5f;
    sub.right  -= du * (1.0f - fx) * 0.5f;
    sub.top    -= dv * (1.0f - fy) * 0.5f;
    sub.bottom += dv * (1.0f - fy) * 0.5f;
    sub.width  = (u16)fmaxf(1.0f, (float)img.subtex->width * fx);
    sub.height = (u16)fmaxf(1.0f, (float)img.subtex->height * fy);
    C2D_Image cropped = { img.tex, &sub };
    drawImageTinted(cropped, x, y, dw, dh, tintColor, alpha, solidColor);
}

void rdImageCover(C2D_Image img, float x, float y, float w, float h,
                  uint32_t tintColor, float alpha)
{
    imageCover(img, x, y, w, h, tintColor, alpha, true);
}

void rdImageColorCover(C2D_Image img, float x, float y, float w, float h, float alpha)
{
    imageCover(img, x, y, w, h, 0xFFFFFFFFu, alpha, false);
}

/* ---------------- CPU textures ---------------- */
bool rdTextureFromRgb565(const uint16_t *pixels, int w, int h, RdTexture *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!pixels || w <= 0 || h <= 0) return false;
    if (w > 1024 || h > 1024) return false;
    const int tw = nextPow2(w);
    const int th = nextPow2(h);
    if (tw > 1024 || th > 1024) return false;

    memset(&out->tex, 0, sizeof(out->tex));
    if (!C3D_TexInit(&out->tex, (u16)tw, (u16)th, GPU_RGB565)) return false;
    C3D_TexSetFilter(&out->tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetWrap(&out->tex, GPU_CLAMP_TO_EDGE, GPU_CLAMP_TO_EDGE);

    u16 *dst = (u16 *)out->tex.data;
    memset(dst, 0, (size_t)tw * (size_t)th * sizeof(u16));
    for (int y = 0; y < h; y++) {
        const u16 *src = pixels + (size_t)y * (size_t)w;
        for (int x = 0; x < w; x++) writeTexel16(dst, tw, x, y, src[x]);
    }
    C3D_TexFlush(&out->tex);

    out->sub.width = (u16)w;
    out->sub.height = (u16)h;
    out->sub.left = 0.0f;
    out->sub.right = (float)w / (float)tw;
    out->sub.top = 1.0f;
    out->sub.bottom = 1.0f - (float)h / (float)th;
    out->ok = true;
    C2D_Prepare();
    return true;
}

void rdTextureFree(RdTexture *t)
{
    if (!t) return;
    if (t->ok) {
        C3D_TexDelete(&t->tex);
        C2D_Prepare();
    }
    memset(t, 0, sizeof(*t));
}

C2D_Image rdTextureImage(RdTexture *t)
{
    C2D_Image img = { NULL, NULL };
    if (t && t->ok) {
        img.tex = &t->tex;
        img.subtex = &t->sub;
    }
    return img;
}

/* ---------------- touch mapping ---------------- */
bool rdTouchToLogical(const touchPosition *touch, float *lx, float *ly)
{
    if (!touch || touch->px == 0) return false;
    const float px = (float)touch->px, py = (float)touch->py;
    switch (s_rot) {
    case 90:
        *lx = py;
        *ly = 320.0f - px;
        break;
    case 180:
        *lx = 320.0f - px;
        *ly = 240.0f - py;
        break;
    case 270:
        *lx = 240.0f - py;
        *ly = px;
        break;
    default:
        *lx = px;
        *ly = py;
        break;
    }
    return true;
}

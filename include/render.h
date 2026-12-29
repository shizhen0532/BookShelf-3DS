#pragma once
/*
 * render.h - citro2d/citro3d renderer core for BookShelf 3DS.
 *
 * All application drawing is done through this module so that a single
 * "reading rotation" (0/90/180/270 deg clockwise) can be applied to the whole
 * logical page by simply calling rdSetRotation().
 *
 * Logical screen sizes (what the UI code sees):
 *   rotation 0/180 : top 400x240, bottom 320x240
 *   rotation 90/270: top 240x400, bottom 240x320
 *
 * Ownership: Lead (source/render.c). Do not change this contract.
 */
#include <3ds.h>
#include <citro2d.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- lifecycle (call after gfxInitDefault / romfsInit) ---- */
bool rdInit(void);              /* C3D + C2D + targets + 1x1 white texture   */
void rdExit(void);              /* before gfxExit()                          */
bool rdReady(void);

/* ---- rotation ---- */
void rdSetRotation(int degrees); /* snaps to 0/90/180/270; negative allowed  */
int  rdRotation(void);
float rdLogW(void);              /* logical width of the CURRENT scene       */
float rdLogH(void);              /* logical height of the CURRENT scene      */

/* ---- frame / scene ---- */
void rdFrameBegin(void);                 /* C3D_FrameBegin(C3D_FRAME_SYNCDRAW) */
void rdFrameEnd(void);                   /* C3D_FrameEnd(0)                    */
void rdSceneTop(uint32_t clearColor);    /* clear + begin 2D scene on top      */
void rdSceneBottom(uint32_t clearColor); /* clear + begin 2D scene on bottom   */

/* ---- logical drawing primitives (rotation aware) ---- */
void rdRect(float x, float y, float w, float h, uint32_t color);
void rdHLine(float x, float y, float w, uint32_t color);
void rdVLine(float x, float y, float h, uint32_t color);
/* alpha 0..1 multiplies the tint alpha; color is RGBA8 (C2D_Color32).
 * rdImage() applies the colour as a *solid* tint (right for font glyphs and
 * for the 1x1 white texture); rdImageColor() keeps the texture RGB and only
 * modulates alpha (right for photos / illustrations / covers). */
void rdImage(C2D_Image img, float x, float y, float w, float h, uint32_t tint, float alpha);
void rdImageColor(C2D_Image img, float x, float y, float w, float h, float alpha);
/* preserve aspect ratio inside the rect */
void rdImageContain(C2D_Image img, float x, float y, float w, float h, uint32_t tint, float alpha);
void rdImageColorContain(C2D_Image img, float x, float y, float w, float h, float alpha);
/* fill the rect, center-cropping */
void rdImageCover(C2D_Image img, float x, float y, float w, float h, uint32_t tint, float alpha);
void rdImageColorCover(C2D_Image img, float x, float y, float w, float h, float alpha);

/* Vertical gradient fill: topColor at y, bottomColor at y+h (both opaque).
 * Implemented as a solid bottom fill plus a white-alpha ramp overlay. */
void rdVGradient(float x, float y, float w, float h, uint32_t topColor, uint32_t bottomColor);

/* ---- CPU RGB565 -> GPU texture (POT padded) ---- */
typedef struct {
    C3D_Tex          tex;
    Tex3DS_SubTexture sub;
    bool             ok;
} RdTexture;

/* pixels: w*h uint16 little-endian, row major. Texture is POT padded. */
bool rdTextureFromRgb565(const uint16_t *pixels, int w, int h, RdTexture *out);
void rdTextureFree(RdTexture *t);
C2D_Image rdTextureImage(RdTexture *t);

/* ---- input mapping ---- */
/* Convert a physical bottom-screen touch to logical bottom coords for the
 * current rotation. Returns false if the touch is invalid. */
bool rdTouchToLogical(const touchPosition *touch, float *lx, float *ly);

#ifdef __cplusplus
}
#endif

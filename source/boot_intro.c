/*
 * boot_intro.c - v1.7 boot animation: the DSH-wallpaper "eye opening" intro on
 * the top screen + the wallpaper poster on the bottom screen.
 *
 * Art is pre-rendered from the local wallpaper video by
 * tools/make_boot_art.py (see include/boot_intro.h for the file list):
 *   top 400x240: boot_eye_closed / boot_eye_half / boot_eye_open (RGB565)
 *   bottom 320x240: boot_poster (RGB565)
 * Each big texture lives in its own sprite sheet (no POT atlas holes):
 * 4 x 512x256 RGB565 = 1.0 MB VRAM, released again by bootIntroExit().
 *
 * Everything here is drawn through render.h/textdraw.h so the animation works
 * in both the emulator and the old 3DS (a handful of quads per frame, no
 * allocations, no decoding).
 *
 * Ownership: art. Contract: include/boot_intro.h (frozen).
 */
#include "boot_intro.h"
#include "app.h"          /* appRequestQuit(), appLog(), appNowMs()      */
#include "render.h"
#include "textdraw.h"
#include "theme.h"

#include <3ds.h>
#include <citro2d.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

#define BI_TOP_W      400.0f
#define BI_TOP_H      240.0f
#define BI_BOT_W      320.0f
#define BI_BOT_H      240.0f
#define BI_STATUS_H   36.0f

/* ---- timeline (milliseconds) ------------------------------------------- */
#define BI_T_FADEIN   320.0f      /* black -> closed eye                 */
#define BI_T_CLOSED   700.0f      /* closed eye hold                      */
#define BI_T_HALF     250.0f      /* half-open eye (and its cross-fade)   */
#define BI_T_OPEN     900.0f      /* open eye hold                        */
#define BI_T_FADEOUT  300.0f      /* fade out to the dark scan screen     */
#define BI_T_MIDOPEN  (BI_T_FADEIN + BI_T_CLOSED + BI_T_HALF)
#define BI_T_OPENCROSS 140.0f     /* half -> open cross-fade inside OPEN  */
#define BI_T_TOTAL    (BI_T_FADEIN + BI_T_CLOSED + BI_T_HALF + BI_T_OPEN + \
                       BI_T_FADEOUT)

/* ---- static colours (TH_RGBA: C2D_Color32 is not a constant expr) ------- */
#define BI_BLACK      TH_RGBA(2, 5, 11, 255)
#define BI_SCANLINE   TH_RGBA(0, 0, 0, 26)
#define BI_VIGNETTE   TH_RGBA(0, 0, 0, 96)
#define BI_TEXT_BRIGHT TH_RGBA(214, 240, 250, 255)
#define BI_TEXT_CYAN  TH_RGBA(126, 206, 232, 255)
#define BI_STATUS_INK TH_RGBA(202, 229, 242, 255)

/* ---- loaded art -------------------------------------------------------- */
static C2D_SpriteSheet s_sheet_closed;
static C2D_SpriteSheet s_sheet_half;
static C2D_SpriteSheet s_sheet_open;
static C2D_SpriteSheet s_sheet_poster;
static C2D_Image s_img_closed;
static C2D_Image s_img_half;
static C2D_Image s_img_open;
static C2D_Image s_img_poster;
static bool s_ready;

/* ---- skip keys --------------------------------------------------------- */
#define BI_SKIP_KEYS \
    (KEY_A | KEY_B | KEY_X | KEY_Y | KEY_START | KEY_SELECT | KEY_L | KEY_R | \
     KEY_TOUCH)

/* ------------------------------------------------------------------------- */
/* loading                                                                   */
/* ------------------------------------------------------------------------- */
static bool sheetLoad(const char *path, C2D_SpriteSheet *out_sheet,
                      C2D_Image *out_img)
{
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (!sheet) {
        printf("bootIntro: cannot load %s\n", path);
        return false;
    }
    if (C2D_SpriteSheetCount(sheet) < 1) {
        printf("bootIntro: %s has no images\n", path);
        C2D_SpriteSheetFree(sheet);
        return false;
    }
    C2D_Image img = C2D_SpriteSheetGetImage(sheet, 0);
    if (!img.tex || !img.subtex || img.subtex->width == 0 ||
        img.subtex->height == 0) {
        printf("bootIntro: %s has no texture\n", path);
        C2D_SpriteSheetFree(sheet);
        return false;
    }
    *out_sheet = sheet;
    *out_img = img;
    return true;
}

bool bootIntroInit(void)
{
    if (s_ready)
        return true;

    bool ok = sheetLoad("romfs:/gfx/boot_eye_closed.t3x", &s_sheet_closed,
                        &s_img_closed);
    ok = ok && sheetLoad("romfs:/gfx/boot_eye_half.t3x", &s_sheet_half,
                         &s_img_half);
    ok = ok && sheetLoad("romfs:/gfx/boot_eye_open.t3x", &s_sheet_open,
                         &s_img_open);
    ok = ok && sheetLoad("romfs:/gfx/boot_poster.t3x", &s_sheet_poster,
                         &s_img_poster);
    if (!ok) {
        bootIntroExit();
        appLog("boot: intro art missing (romfs:/gfx/boot_*.t3x)");
        return false;
    }

    /* the big photos are scaled slightly during the push-in: bilinear */
    C3D_TexSetFilter(s_img_closed.tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetFilter(s_img_half.tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetFilter(s_img_open.tex, GPU_LINEAR, GPU_LINEAR);
    C3D_TexSetFilter(s_img_poster.tex, GPU_LINEAR, GPU_LINEAR);
    C2D_Prepare();
    s_ready = true;
    return true;
}

void bootIntroExit(void)
{
    C2D_SpriteSheet *sheets[4] = { &s_sheet_closed, &s_sheet_half,
                                   &s_sheet_open, &s_sheet_poster };
    for (int i = 0; i < 4; i++) {
        if (*sheets[i]) {
            C2D_SpriteSheetFree(*sheets[i]);
            *sheets[i] = NULL;
        }
    }
    memset(&s_img_closed, 0, sizeof(s_img_closed));
    memset(&s_img_half, 0, sizeof(s_img_half));
    memset(&s_img_open, 0, sizeof(s_img_open));
    memset(&s_img_poster, 0, sizeof(s_img_poster));
    if (s_ready)
        C2D_Prepare();
    s_ready = false;
}

/* ------------------------------------------------------------------------- */
/* small drawing helpers                                                     */
/* ------------------------------------------------------------------------- */
static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static float smoothf(float t)
{
    t = clampf(t, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

/* full-screen eye frame with a slow push-in (zoom anchored at the centre) */
static void drawEyeFrame(C2D_Image img, float alpha, float zoom, float dy)
{
    if (alpha <= 0.001f)
        return;
    const float w = BI_TOP_W * zoom;
    const float h = BI_TOP_H * zoom;
    const float x = (BI_TOP_W - w) * 0.5f;
    const float y = (BI_TOP_H - h) * 0.5f + dy;
    rdImageColor(img, x, y, w, h, alpha);
}

static void drawScanlines(void)
{
    for (float y = 0.0f; y < BI_TOP_H; y += 3.0f)
        rdRect(0.0f, y, BI_TOP_W, 1.0f, BI_SCANLINE);
}

static void drawVignette(void)
{
    rdRect(0.0f, 0.0f, BI_TOP_W, 26.0f, BI_VIGNETTE);
    rdRect(0.0f, BI_TOP_H - 26.0f, BI_TOP_W, 26.0f, BI_VIGNETTE);
    rdRect(0.0f, 0.0f, 16.0f, BI_TOP_H, TH_RGBA(0, 0, 0, 70));
    rdRect(BI_TOP_W - 16.0f, 0.0f, 16.0f, BI_TOP_H, TH_RGBA(0, 0, 0, 70));
}

/* top-left wordmark / branding overlay, faded in while the eye opens */
static void drawTopBranding(float alpha)
{
    if (alpha <= 0.01f || !textReady())
        return;
    const u32 a = (u32)(alpha * 255.0f);
    const int old = textSize();
    textSetSize(20);
    textDraw("DeepSeek", 20.0f, 14.0f,
             TH_RGBA(236, 246, 252, a));
    textSetSize(12);
    textDraw("轻书架 BookShelf 3DS", 22.0f, 42.0f,
             TH_RGBA(150, 208, 230, (u32)(alpha * 210.0f)));
    /* thin animated scanning line across the eye */
    const float y = 30.0f + 176.0f * alpha;
    rdRect(0.0f, y, BI_TOP_W, 1.0f,
           TH_RGBA(120, 210, 240, (u32)(alpha * 70.0f)));
    textSetSize(old);
}

static void drawQuitSafeTop(void)
{
    rdRect(0.0f, 0.0f, BI_TOP_W, BI_TOP_H, BI_BLACK);
}

/* ------------------------------------------------------------------------- */
/* bottom-screen poster                                                      */
/* ------------------------------------------------------------------------- */
void bootIntroDrawPoster(const char *status)
{
    if (!s_ready) {
        rdRect(0.0f, 0.0f, BI_BOT_W, BI_BOT_H, TH_RGBA(4, 8, 16, 255));
        return;
    }
    rdImageColor(s_img_poster, 0.0f, 0.0f, BI_BOT_W, BI_BOT_H, 1.0f);

    if (status && status[0]) {
        const float top = BI_BOT_H - BI_STATUS_H;
        rdRect(0.0f, top, BI_BOT_W, BI_STATUS_H, TH_RGBA(3, 7, 14, 245));
        rdRect(0.0f, top, BI_BOT_W, 1.0f, TH_RGBA(78, 160, 190, 220));
        rdRect(0.0f, top + 1.0f, 2.0f, BI_STATUS_H - 1.0f,
               TH_RGBA(96, 200, 230, 220));
        if (textReady()) {
            const int old = textSize();
            textSetSize(12);
            textDrawCenter(status, BI_BOT_W * 0.5f, top + 11.0f,
                           BI_STATUS_INK);
            textSetSize(old);
        }
    }
}

/* ------------------------------------------------------------------------- */
/* top-screen scan background                                                */
/* ------------------------------------------------------------------------- */
void bootIntroDrawScanBg(void)
{
    if (!s_ready) {
        rdRect(0.0f, 0.0f, BI_TOP_W, BI_TOP_H, BI_BLACK);
        return;
    }
    rdImageColor(s_img_open, 0.0f, 0.0f, BI_TOP_W, BI_TOP_H, 1.0f);
    /* heavy dark wash: the progress bar / chibi / text must pop */
    rdRect(0.0f, 0.0f, BI_TOP_W, BI_TOP_H, TH_RGBA(4, 9, 18, 214));
    rdRect(0.0f, 0.0f, BI_TOP_W, 24.0f, TH_RGBA(0, 0, 0, 110));
    rdRect(0.0f, BI_TOP_H - 30.0f, BI_TOP_W, 30.0f, TH_RGBA(0, 0, 0, 140));
    rdRect(0.0f, 0.0f, 18.0f, BI_TOP_H, TH_RGBA(0, 0, 0, 90));
    rdRect(BI_TOP_W - 18.0f, 0.0f, 18.0f, BI_TOP_H, TH_RGBA(0, 0, 0, 90));
    drawScanlines();
}

/* ------------------------------------------------------------------------- */
/* intro playback                                                            */
/* ------------------------------------------------------------------------- */
static void drawIntroFrame(float t)
{
    /* alpha values per eye state */
    float a_closed = 0.0f, a_half = 0.0f, a_open = 0.0f;

    if (t < BI_T_FADEIN) {
        a_closed = smoothf(t / BI_T_FADEIN);
    } else if (t < BI_T_FADEIN + BI_T_CLOSED) {
        a_closed = 1.0f;
    } else if (t < BI_T_MIDOPEN) {
        const float k = smoothf((t - (BI_T_FADEIN + BI_T_CLOSED)) /
                                BI_T_HALF);
        a_closed = 1.0f - k;
        a_half = k;
    } else if (t < BI_T_MIDOPEN + BI_T_OPENCROSS) {
        const float k = smoothf((t - BI_T_MIDOPEN) / BI_T_OPENCROSS);
        a_half = 1.0f - k;
        a_open = k;
    } else {
        a_open = 1.0f;
    }

    /* slow cinematic push-in + tiny vertical drift */
    const float prog = clampf(t / BI_T_TOTAL, 0.0f, 1.0f);
    const float zoom = 1.0f + 0.045f * prog;
    const float dy = -1.8f * prog;

    drawEyeFrame(s_img_closed, a_closed, zoom, dy);
    drawEyeFrame(s_img_half, a_half, zoom * 1.006f, dy);
    drawEyeFrame(s_img_open, a_open, zoom * 1.012f, dy);

    drawScanlines();
    drawVignette();

    /* branding + moving scan line while the eye is open */
    float brand = 0.0f;
    if (t > BI_T_MIDOPEN + BI_T_OPENCROSS * 0.5f) {
        brand = clampf((t - (BI_T_MIDOPEN + BI_T_OPENCROSS * 0.5f)) /
                       420.0f, 0.0f, 1.0f);
        brand = smoothf(brand);
    }
    drawTopBranding(brand);

    /* the last 0.3 s fade to the dark scan screen (seamless with
     * bootIntroDrawScanBg(), which is dark as well) */
    const float fade_start = BI_T_TOTAL - BI_T_FADEOUT;
    if (t > fade_start) {
        const float k = smoothf((t - fade_start) / BI_T_FADEOUT);
        rdRect(0.0f, 0.0f, BI_TOP_W, BI_TOP_H,
               TH_RGBA(3, 6, 13, (u32)(255.0f * k)));
    }
}

bool bootIntroPlay(void)
{
    const u64 t0 = osGetTime();
    bool skipping = false;
    u64 skip_start = 0;

    appLog("boot: intro begin (art=%d)", s_ready ? 1 : 0);

    for (;;) {
        if (!aptMainLoop()) {
            appRequestQuit();
            return false;
        }

        hidScanInput();
        const u32 kDown = hidKeysDown();
        if (!skipping && (kDown & BI_SKIP_KEYS)) {
            skipping = true;
            skip_start = osGetTime();
        }

        /* effective animation time (a skip jumps to the fade-out) */
        const u64 now = osGetTime();
        float t;
        if (skipping) {
            t = (float)(BI_T_TOTAL - BI_T_FADEOUT) +
                (float)(now - skip_start);
        } else {
            t = (float)(now - t0);
        }
        if (t >= BI_T_TOTAL) {
            appLog("boot: intro %s", skipping ? "skipped" : "done");
            return true;
        }

        rdSetRotation(0);
        rdFrameBegin();

        /* ---- top screen ---- */
        rdSceneTop(BI_BLACK);
        if (s_ready) {
            drawIntroFrame(t);
        } else {
            drawQuitSafeTop();
            if (textReady()) {
                const int old = textSize();
                textSetSize(20);
                textDrawCenter("轻书架 BookShelf 3DS", BI_TOP_W * 0.5f,
                               106.0f, BI_TEXT_BRIGHT);
                textSetSize(12);
                textDrawCenter("正在准备…", BI_TOP_W * 0.5f, 138.0f,
                               BI_TEXT_CYAN);
                textSetSize(old);
            }
        }

        /* ---- bottom screen: the wallpaper poster stays for the intro --- */
        rdSceneBottom(TH_RGBA(3, 6, 13, 255));
        bootIntroDrawPoster(NULL);

        rdFrameEnd();
        gspWaitForVBlank();
    }
}

/*
 * chibi.c - v1.8 pixel-art chibi-maid sprite for the boot-scan animation.
 *
 * The art (blue-gradient long hair + ahoge + white frilled maid headdress +
 * whale ear-fins + navy maid dress + white apron + big blue eyes, matching the
 * user's three-view reference; pixel-art style + limited palette matching the
 * user's pixel reference) is generated with the local ComfyUI
 * (tools/comfy_v18/: OpenPose run-cycle sheet + ControlNet Union + IPAdapter)
 * and post-processed into a 64x58 native pixel grid, then integer 2x upscaled:
 *
 *   frames 0..7  right-facing RUN cycle (8 frames, seamless loop)
 *   frame  8     fallen / asleep pose (shown when the SD scan finishes)
 *   frame  9     front-facing IDLE pose
 *
 * 10 frames x 128x116 px, RGBA4444, loaded once as romfs:/gfx/chibi.t3x.
 * Drawing is a single textured quad per frame through render.h - no
 * allocations, no decoding, old-3DS friendly.
 * Ownership: art. Contract: include/chibi.h (frozen).
 */
#include "chibi.h"
#include "render.h"

#include <3ds.h>
#include <citro2d.h>
#include <stddef.h>
#include <stdio.h>

#define CHIBI_FRAME_COUNT   10
#define CHIBI_RUN_FRAMES    8
#define CHIBI_FALLEN_FRAME  8
#define CHIBI_IDLE_FRAME    9
/* 2x-integer-upscaled texture height of the 58 px native sprite.  app.c draws
 * every frame with scale = 116.0f / chibiNaturalHeight() == 1.0, so the pixel
 * grid stays exact. */
#define CHIBI_NATURAL_H     116.0f

static C2D_SpriteSheet s_sheet;
static int  s_frames;
static bool s_ready;

bool chibiInit(void)
{
    if (s_ready)
        return true;
    s_sheet = C2D_SpriteSheetLoad("romfs:/gfx/chibi.t3x");
    if (!s_sheet) {
        printf("chibi: cannot load romfs:/gfx/chibi.t3x\n");
        return false;
    }
    const size_t n = C2D_SpriteSheetCount(s_sheet);
    if (n < 1) {
        C2D_SpriteSheetFree(s_sheet);
        s_sheet = NULL;
        printf("chibi: empty sprite sheet\n");
        return false;
    }
    s_frames = (n < CHIBI_FRAME_COUNT) ? (int)n : CHIBI_FRAME_COUNT;
    if (s_frames > 0)
        printf("chibi: sprite sheet loaded (%d frames)\n", s_frames);
    C2D_Prepare();
    s_ready = true;
    return true;
}

void chibiExit(void)
{
    if (s_sheet) {
        C2D_SpriteSheetFree(s_sheet);
        s_sheet = NULL;
        C2D_Prepare();
    }
    s_frames = 0;
    s_ready = false;
}

int chibiRunFrameCount(void)
{
    return CHIBI_RUN_FRAMES;
}

int chibiFallenFrame(void)
{
    return CHIBI_FALLEN_FRAME;
}

int chibiIdleFrame(void)
{
    return CHIBI_IDLE_FRAME;
}

float chibiNaturalHeight(void)
{
    return CHIBI_NATURAL_H;
}

void chibiDraw(int frame, float cx, float bottomY, float scale)
{
    if (!s_ready || s_frames <= 0 || scale <= 0.0f)
        return;
    if (frame < 0)
        frame = 0;
    frame %= s_frames;

    C2D_Image img = C2D_SpriteSheetGetImage(s_sheet, (size_t)frame);
    if (!img.tex || !img.subtex || img.subtex->width == 0 ||
        img.subtex->height == 0)
        return;

    const float w = (float)img.subtex->width * scale;
    const float h = (float)img.subtex->height * scale;
    rdImageColor(img, cx - w * 0.5f, bottomY - h, w, h, 1.0f);
}

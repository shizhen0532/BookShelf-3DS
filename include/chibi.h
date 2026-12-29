#pragma once
/*
 * chibi.h - v1.8 pixel-art chibi-maid sprite for the boot-scan animation.
 *
 * The sprite is a texture atlas (romfs:/gfx/chibi.t3x, RGBA4444, 10 frames,
 * 128x116 px each = 2x integer upscale of the 64x58 native pixel art, so one
 * sprite pixel is exactly 2x2 screen pixels at scale 1.0):
 *   frames 0..7  right-facing RUN cycle (8 frames, seamless loop)
 *   frame  8     fallen / asleep pose (shown when the SD scan finishes)
 *   frame  9     front-facing IDLE pose
 *
 * Art pipeline: tools/comfy_v18/ (local ComfyUI + OpenPose/ControlNet +
 * IPAdapter, then deterministic palette/pixel post-processing).  The character
 * is the user's blue-haired whale-maid chibi: blue gradient long hair + ahoge,
 * white frilled maid headdress, whale ear-fins, navy maid dress, white apron,
 * big blue eyes, dark navy outline, 20-colour limited palette.
 *
 * Ownership: art (source/chibi.c). This header is the frozen app contract.
 */
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Load romfs:/gfx/chibi.t3x (multi-frame sprite sheet). Call after
 * romfsInit()/rdInit(). Returns false when the texture is missing; every
 * later draw becomes a no-op (the app must never crash on missing art). */
bool chibiInit(void);
void chibiExit(void);

/* Number of running-cycle frames (>= 4). Frame numbers are taken modulo this
 * when drawing the run animation. */
int chibiRunFrameCount(void);
/* Frame number of the fallen/asleep pose; -1 when there is none. */
int chibiFallenFrame(void);
/* Frame number of the standing idle pose; -1 when there is none. */
int chibiIdleFrame(void);

/* Draw one frame in logical coordinates (rotation 0, top screen):
 *   cx      = horizontal centre of the sprite
 *   bottomY = y of the sprite's feet (bottom edge)
 *   scale   = 1.0 draws at the natural size (see chibiNaturalHeight()).
 * Frames without a valid image draw nothing. */
void chibiDraw(int frame, float cx, float bottomY, float scale);

/* Natural sprite height in logical pixels at scale 1.0 (116.0 px = the 2x
 * texture height; every frame PNG's feet sit on the bottom edge).
 * app.c converts: scale = 116.0f / chibiNaturalHeight(). */
float chibiNaturalHeight(void);

#ifdef __cplusplus
}
#endif

/*
 * textdraw.c - fixed bitmap atlas text renderer for BookShelf 3DS.
 *
 * The font is NOT rasterised on the device: tools/make_font_atlas.py bakes
 * Noto Sans SC 400 into two 1024x1024 atlas textures of 16x16 px cells
 * (romfs:/gfx/cjk_0.t3x, cjk_1.t3x) plus include/cjk_font_map.h.  This module
 * only decodes UTF-8 and emits one textured quad per glyph through the
 * rotation-aware renderer (render.h: rdImage), so a page of ca. 400 glyphs is
 * a few hundred batched citro2d quads and a page turn stays within one frame.
 *
 * Atlas layout:
 *   * one cell is CJK_ATLAS_CELL (16) px tall; full-width glyphs are 16 px
 *     wide, ASCII/Latin glyphs are stored left-aligned in the cell and the
 *     quad only shows the first `adv` px (proportional advance).
 *   * the map is sorted by codepoint; cjkMapFind() is a binary search.
 *   * glyph colour comes from the citro2d tint, so the same texture works for
 *     every theme colour; a missing glyph draws a hollow square.
 *
 * Contract: include/textdraw.h (frozen).  No allocation happens while drawing
 * and no state changes besides the selected size and the loaded sheets.
 */

#include "textdraw.h"

#include "cjk_font_map.h"
#include "render.h"

#include <citro2d.h>
#include <math.h>
#include <stddef.h>
#include <stdio.h>

#define TEXT_LINE_RATIO   1.38f   /* textLineHeight = size * 1.38     */
#define TEXT_SPINE_RATIO  1.15f   /* vertical spine pitch = size*1.15 */
#define TEXT_SHEETS       2
#define TEXT_FALLBACK_BOX 14.0f   /* hollow square size (atlas px)    */

/* ---- loaded atlas state (written once by textInit) ---- */
static C2D_SpriteSheet s_sheet[TEXT_SHEETS];
static C3D_Tex        *s_tex[TEXT_SHEETS];
static float           s_texW[TEXT_SHEETS];
static float           s_texH[TEXT_SHEETS];
static int             s_sheets;
static bool            s_ready;

/* ---- only mutable state besides the sheets: the selected size ---- */
static int s_size = TEXT_DEFAULT_SIZE;

/* ------------------------------------------------------------------------- */
/* init / lifecycle                                                          */
/* ------------------------------------------------------------------------- */

static bool sheetLoad(int index, const char *path)
{
    C2D_SpriteSheet sheet = C2D_SpriteSheetLoad(path);
    if (!sheet) {
        printf("textdraw: cannot load %s\n", path);
        return false;
    }
    if (C2D_SpriteSheetCount(sheet) < 1) {
        C2D_SpriteSheetFree(sheet);
        printf("textdraw: %s has no images\n", path);
        return false;
    }
    C2D_Image img = C2D_SpriteSheetGetImage(sheet, 0);
    if (!img.tex || !img.subtex) {
        C2D_SpriteSheetFree(sheet);
        printf("textdraw: %s has no texture\n", path);
        return false;
    }
    s_sheet[index] = sheet;
    s_tex[index] = img.tex;
    /* texture dimensions drive the atlas UVs (POT sheets, usually 1024) */
    s_texW[index] = (float)img.tex->width;
    s_texH[index] = (float)img.tex->height;
    if (s_texW[index] < (float)CJK_ATLAS_CELL ||
        s_texH[index] < (float)CJK_ATLAS_CELL) {
        s_texW[index] = (float)(CJK_ATLAS_COLS * CJK_ATLAS_CELL);
        s_texH[index] = (float)(CJK_ATLAS_COLS * CJK_ATLAS_CELL);
    }
    /* bilinear: sizes 12/14/18/20 scale the 16 px atlas, and even at 16 px
       fractional rect coordinates otherwise produce single-pixel gaps */
    C3D_TexSetFilter(img.tex, GPU_LINEAR, GPU_LINEAR);
    s_sheets = index + 1;
    return true;
}

bool textInit(void)
{
    if (s_ready) return true;
    if (!sheetLoad(0, "romfs:/gfx/cjk_0.t3x")) {
        textExit();
        return false;
    }
    if (!sheetLoad(1, "romfs:/gfx/cjk_1.t3x")) {
        textExit();
        return false;
    }
    C2D_Prepare();
    s_ready = true;
    return true;
}

void textExit(void)
{
    for (int i = 0; i < TEXT_SHEETS; i++) {
        if (s_sheet[i]) {
            C2D_SpriteSheetFree(s_sheet[i]);
            s_sheet[i] = NULL;
        }
        s_tex[i] = NULL;
        s_texW[i] = 0.0f;
        s_texH[i] = 0.0f;
    }
    s_sheets = 0;
    if (s_ready) C2D_Prepare();
    s_ready = false;
}

bool textReady(void) { return s_ready; }

/* ------------------------------------------------------------------------- */
/* size                                                                      */
/* ------------------------------------------------------------------------- */

int textSetSize(int px)
{
    if (px < TEXT_MIN_SIZE) px = TEXT_MIN_SIZE;
    if (px > TEXT_MAX_SIZE) px = TEXT_MAX_SIZE;
    s_size = px;
    return s_size;
}

int textSize(void) { return s_size; }

float textLineHeight(void)
{
    return (float)s_size * TEXT_LINE_RATIO;
}

static float currentScale(void)
{
    return (float)s_size / (float)CJK_ATLAS_CELL;
}

static float scaleForSize(int size)
{
    return (float)size / (float)CJK_ATLAS_CELL;
}

/* ------------------------------------------------------------------------- */
/* UTF-8                                                                     */
/* ------------------------------------------------------------------------- */

int textUtf8Len(unsigned char lead)
{
    if (lead < 0x80) return 1;
    if ((lead & 0xE0) == 0xC0) return 2;
    if ((lead & 0xF0) == 0xE0) return 3;
    if ((lead & 0xF8) == 0xF0) return 4;
    return 1;   /* continuation/lead byte of an invalid sequence */
}

/* Decode one codepoint.  remaining < 0 means "NUL terminated"; otherwise at
 * most `remaining` bytes may be read.  Invalid input yields U+FFFD and a
 * one-byte advance so a draw loop can never stall. */
static uint32_t decodeCp(const unsigned char *p, int remaining, int *out_len)
{
    const unsigned char c = p[0];
    if (c < 0x80) {
        *out_len = 1;
        return (uint32_t)c;
    }
    int n = textUtf8Len(c);
    if (n == 1 || (remaining >= 0 && n > remaining)) {
        *out_len = 1;
        return 0xFFFDu;
    }
    for (int i = 1; i < n; i++) {
        if (p[i] == 0 || (p[i] & 0xC0) != 0x80) {
            *out_len = 1;
            return 0xFFFDu;
        }
    }
    uint32_t cp;
    if (n == 2) {
        cp = ((uint32_t)(c & 0x1Fu) << 6) | (p[1] & 0x3Fu);
        if (cp < 0x80u) { *out_len = 1; return 0xFFFDu; }
    } else if (n == 3) {
        cp = ((uint32_t)(c & 0x0Fu) << 12) |
             ((uint32_t)(p[1] & 0x3Fu) << 6) | (p[2] & 0x3Fu);
        if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) {
            *out_len = 1;
            return 0xFFFDu;
        }
    } else {
        cp = ((uint32_t)(c & 0x07u) << 18) |
             ((uint32_t)(p[1] & 0x3Fu) << 12) |
             ((uint32_t)(p[2] & 0x3Fu) << 6) | (p[3] & 0x3Fu);
        if (cp < 0x10000u || cp > 0x10FFFFu) {
            *out_len = 1;
            return 0xFFFDu;
        }
    }
    *out_len = n;
    return cp;
}

uint32_t textDecodeUtf8(const char *s, int *out_len)
{
    if (!s) {
        if (out_len) *out_len = 0;
        return 0;
    }
    int len = 0;
    const uint32_t cp = decodeCp((const unsigned char *)s, -1, &len);
    if (out_len) *out_len = len;
    return cp;
}

int textUtf8Count(const char *s)
{
    if (!s) return 0;
    const unsigned char *p = (const unsigned char *)s;
    int count = 0;
    while (*p) {
        int len = 0;
        (void)decodeCp(p, -1, &len);
        if (len < 1) len = 1;
        p += len;
        count++;
    }
    return count;
}

/* ------------------------------------------------------------------------- */
/* glyph metrics                                                             */
/* ------------------------------------------------------------------------- */

bool textHasGlyph(uint32_t codepoint)
{
    if (codepoint > 0xFFFFu) return false;
    return cjkMapFind(codepoint) != NULL;
}

/* glyph entry or the '?' entry as the renderer fallback */
static const CjkGlyphMap *mapOrQuestion(uint32_t cp)
{
    const CjkGlyphMap *g = NULL;
    if (cp <= 0xFFFFu) g = cjkMapFind(cp);
    if (!g) g = cjkMapFind('?');
    return g;
}

static float spaceWidth(float scale)
{
    const CjkGlyphMap *g = cjkMapFind(' ');
    if (g) return (float)g->adv * scale;
    return 4.0f * scale;
}

/* advance of one codepoint in px at the given scale */
static float advanceScaled(uint32_t cp, float scale)
{
    if (cp == '\n') return (float)CJK_ATLAS_CELL * scale;
    if (cp == '\r') return 0.0f;
    if (cp == '\t') return 4.0f * spaceWidth(scale);
    if (cp < 0x20u) return 0.0f;
    const CjkGlyphMap *g = mapOrQuestion(cp);
    if (g) return (float)g->adv * scale;
    return (float)CJK_ATLAS_CELL * scale;   /* fallback square cell */
}

float textCharWidth(uint32_t codepoint)
{
    return advanceScaled(codepoint, currentScale());
}

static float measureScaled(const char *utf8, int bytes, float scale)
{
    if (!utf8) return 0.0f;
    const unsigned char *p = (const unsigned char *)utf8;
    float total = 0.0f;
    int i = 0;
    while (bytes < 0 ? p[i] != 0 : i < bytes) {
        int len = 0;
        const uint32_t cp = decodeCp(p + i, bytes < 0 ? -1 : bytes - i, &len);
        if (len < 1) break;
        i += len;
        total += advanceScaled(cp, scale);
    }
    return total;
}

float textWidth(const char *utf8)
{
    return measureScaled(utf8, -1, currentScale());
}

float textWidthN(const char *utf8, int bytes)
{
    if (bytes <= 0) return 0.0f;
    return measureScaled(utf8, bytes, currentScale());
}

/* ------------------------------------------------------------------------- */
/* drawing                                                                   */
/* ------------------------------------------------------------------------- */

static void drawFallbackBox(float x, float y, float scale, uint32_t color)
{
    const float cell = (float)CJK_ATLAS_CELL * scale;
    const float box = TEXT_FALLBACK_BOX * scale;
    const float th = scale < 1.0f ? 1.0f : scale;
    const float bx = x + (cell - box) * 0.5f;
    const float by = y + (cell - box) * 0.5f;
    rdRect(bx, by, box, th, color);                 /* top    */
    rdRect(bx, by + box - th, box, th, color);      /* bottom */
    rdRect(bx, by, th, box, color);                 /* left   */
    rdRect(bx + box - th, by, th, box, color);      /* right  */
}

static void drawGlyphScaled(uint32_t cp, float x, float y, uint32_t color,
                            float scale)
{
    const CjkGlyphMap *g = mapOrQuestion(cp);
    if (!g) {
        drawFallbackBox(x, y, scale, color);
        return;
    }
    const int sheet = g->sheet;
    if (!s_ready || sheet < 0 || sheet >= s_sheets || !s_tex[sheet]) {
        drawFallbackBox(x, y, scale, color);
        return;
    }
    const int col = (int)g->cell % CJK_ATLAS_COLS;
    const int row = (int)g->cell / CJK_ATLAS_COLS;
    Tex3DS_SubTexture sub;
    sub.width = (u16)g->adv;
    sub.height = (u16)CJK_ATLAS_CELL;
    sub.left = (float)(col * CJK_ATLAS_CELL) / s_texW[sheet];
    sub.right = (float)(col * CJK_ATLAS_CELL + (int)g->adv) / s_texW[sheet];
    sub.top = 1.0f - (float)(row * CJK_ATLAS_CELL) / s_texH[sheet];
    sub.bottom = 1.0f - (float)((row + 1) * CJK_ATLAS_CELL) / s_texH[sheet];
    C2D_Image img;
    img.tex = s_tex[sheet];
    img.subtex = &sub;
    rdImage(img, x, y, (float)g->adv * scale,
            (float)CJK_ATLAS_CELL * scale, color, 1.0f);
}

/* draws one run (handles '\n' as one full-width cell, like textWidth) */
static void drawRunScaled(const char *utf8, int bytes, float x, float y,
                          uint32_t color, float scale)
{
    const unsigned char *p = (const unsigned char *)utf8;
    float pen = x;
    int i = 0;
    while (bytes < 0 ? p[i] != 0 : i < bytes) {
        int len = 0;
        const uint32_t cp = decodeCp(p + i, bytes < 0 ? -1 : bytes - i, &len);
        if (len < 1) break;
        i += len;
        pen += advanceScaled(cp, scale);   /* advance is 0 for control chars */
        if (cp < 0x20u && cp != '\t') continue;
        drawGlyphScaled(cp, pen - advanceScaled(cp, scale), y, color, scale);
    }
}

void textDraw(const char *utf8, float x, float y, uint32_t color)
{
    if (!utf8 || !s_ready) return;
    drawRunScaled(utf8, -1, x, y, color, currentScale());
}

void textDrawN(const char *utf8, int bytes, float x, float y, uint32_t color)
{
    if (!utf8 || bytes <= 0 || !s_ready) return;
    drawRunScaled(utf8, bytes, x, y, color, currentScale());
}

void textDrawRight(const char *utf8, float right, float y, uint32_t color)
{
    if (!utf8 || !s_ready) return;
    const float scale = currentScale();
    drawRunScaled(utf8, -1, right - measureScaled(utf8, -1, scale), y, color,
                  scale);
}

void textDrawCenter(const char *utf8, float cx, float y, uint32_t color)
{
    if (!utf8 || !s_ready) return;
    const float scale = currentScale();
    drawRunScaled(utf8, -1, cx - measureScaled(utf8, -1, scale) * 0.5f, y,
                  color, scale);
}

void textDrawFit(const char *utf8, float x, float y, float width,
                 uint32_t color)
{
    if (!utf8 || !s_ready || width <= 0.0f) return;
    int size = s_size;
    float scale = currentScale();
    if (measureScaled(utf8, -1, scale) > width) {
        for (size = s_size - 1; size >= TEXT_MIN_SIZE; size--) {
            const float s = scaleForSize(size);
            if (measureScaled(utf8, -1, s) <= width) {
                scale = s;
                break;
            }
        }
        if (size < TEXT_MIN_SIZE) scale = scaleForSize(TEXT_MIN_SIZE);
    }
    drawRunScaled(utf8, -1, x, y, color, scale);
}

void textDrawVertical(const char *utf8, float x, float y, uint32_t color,
                      int maxChars)
{
    if (!utf8 || !s_ready) return;
    const float scale = currentScale();
    const float pitch = (float)s_size * TEXT_SPINE_RATIO;
    const unsigned char *p = (const unsigned char *)utf8;
    float penX = x;
    float penY = y;
    int drawn = 0;
    while (*p) {
        int len = 0;
        const uint32_t cp = decodeCp(p, -1, &len);
        if (len < 1) break;
        p += len;
        if (cp == '\n') {           /* explicit column break for spines */
            penX += (float)CJK_ATLAS_CELL * scale;
            penY = y;
            continue;
        }
        if (cp < 0x20u) continue;
        if (maxChars > 0 && drawn >= maxChars) break;
        drawGlyphScaled(cp, penX, penY, color, scale);
        penY += pitch;
        drawn++;
    }
}

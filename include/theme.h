#pragma once
/*
 * theme.h - BookShelf 3DS visual language (palette, metrics, fonts).
 * Ownership: Lead. Shared by shelf/reader UI only (not by engine/formats).
 *
 * v1.6: light "cozy library" theme inspired by the reference reader app
 * (cream paper, white cards, soft lavender-blue accent matching the wallaper
 * chibi character). Old 3DS friendly: flat fills, no per-frame effects.
 */
#include <3ds.h>
#include <citro2d.h>

/* Compile-time color macro: C2D_Color32() is a constexpr function in citro2d
 * and therefore cannot be used in static initializers. TH_RGBA can. */
#define TH_RGBA(r, g, b, a) \
    ((uint32_t)((uint32_t)(r) | ((uint32_t)(g) << 8) | ((uint32_t)(b) << 16) | ((uint32_t)(a) << 24)))

/* ---- backgrounds (warm cream / paper) ---- */
#define TH_BG_DEEP     C2D_Color32(240, 234, 223, 255)  /* page backdrop        */
#define TH_BG          C2D_Color32(248, 244, 236, 255)  /* panel backdrop       */
#define TH_PAPER       C2D_Color32(255, 252, 246, 255)  /* reader / card paper  */
#define TH_CARD        C2D_Color32(255, 255, 255, 255)  /* cards, menus         */
#define TH_CARD_LINE   C2D_Color32(228, 221, 209, 255)  /* thin card border     */
#define TH_CARD_SHADOW C2D_Color32(199, 190, 176, 255)  /* 1px soft shadow line */
#define TH_TINT        C2D_Color32(238, 240, 252, 255)  /* selected card tint   */

/* ---- ink ---- */
#define TH_INK         C2D_Color32(58, 52, 72, 255)     /* primary text (dark)  */
#define TH_INK_DIM     C2D_Color32(116, 108, 132, 255)
#define TH_MUTED       C2D_Color32(162, 154, 174, 255)
#define TH_WHITE       C2D_Color32(255, 255, 255, 255)
#define TH_BLACK       C2D_Color32(40, 36, 48, 255)

/* ---- accent (lavender blue, from the wallpaper chibi's hair/dress) ---- */
#define TH_ACCENT      C2D_Color32(96, 116, 196, 255)
#define TH_ACCENT_DIM  C2D_Color32(166, 178, 232, 255)
#define TH_TOAST_BG    C2D_Color32(96, 116, 196, 255)
#define TH_TOAST_INK   C2D_Color32(255, 255, 255, 255)

/* ---- shelf wood (light) ---- */
#define TH_SHELF_WOOD  C2D_Color32(235, 228, 216, 255)
#define TH_SHELF_LIGHT C2D_Color32(255, 255, 255, 255)
#define TH_SHELF_DARK  C2D_Color32(213, 204, 190, 255)

#define TH_OK          C2D_Color32(96, 178, 128, 255)
#define TH_WARN        C2D_Color32(222, 122, 98, 255)

#define TH_TOPBAR_H    20.0f
#define TH_MARGIN      12.0f

/* shelf geometry (landscape top screen 400x240) */
#define SHELF_ROWS      3
#define SHELF_SPINE_MIN 15.0f
#define SHELF_SPINE_MAX 24.0f
#define SHELF_ROW_H     64.0f

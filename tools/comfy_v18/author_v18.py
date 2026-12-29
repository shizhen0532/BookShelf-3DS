#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""author_v18.py - final v1.8 BookShelf 3DS chibi pixel-art frames.

Why this script exists
----------------------
The local ComfyUI pipeline (see gen_v18.py) produced the character design +
pose sheets in `assets/comfy/v18/raw/` (4 sheets archived with their exact
workflow JSONs) and those were used as the design/colour reference.  A one-shot
SDXL sprite sheet cannot guarantee a seamless 8-frame cycle, an exact 2x pixel
grid and readable facial features at 58 px, so the *final* sprite frames are
authored here on the native pixel grid:

  * 64x58 native grid -> integer 2x -> 128x116 RGBA4444 texture
    (chibiNaturalHeight()==116.0f => app.c scale == 1.0 => every art pixel is
    exactly 2x2 screen pixels),
  * 20-colour palette sampled from the user's references (same palette as
    postprocess_v18.PALETTE): navy / blue / white / skin + deep navy outline,
  * blue gradient long hair + ahoge, white frilled maid headdress, whale
    ear-fins, navy maid dress, white apron with whale motif, big blue eye,
    blush, white socks + navy shoes,
  * 8-frame seamless right-facing run cycle (frame 8 == frame 0),
  * fallen/asleep frame (scan-done pose) + front-facing idle frame,
  * all frames same canvas, feet on the bottom edge, body centred.

Output:
    assets/comfy/v18/frames_native/chibi_0..9.png   native 64x58 RGBA
    assets/comfy/v18/work/author_contact_6x.png     6x review sheet
"""
from __future__ import annotations

import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from postprocess_v18 import (PALETTE, NATIVE_W, NATIVE_H, WORK,  # noqa: E402
                             save_frame)

W, H = NATIVE_W, NATIVE_H          # 64 x 58 native art pixels

P = {name: (rgb[0], rgb[1], rgb[2], 255) for name, rgb in PALETTE}
OUTLINE = P["outline"]

GROUND = H - 1                     # 57
HIP_X, HIP_Y = 31, 41              # hip pivot
SHOULDER_Y = 31
HEAD_X, HEAD_Y = 31, 17            # head centre
HEAD_R = 11


# ---------------------------------------------------------------------------
# tiny pixel canvas helpers (aliased drawing -> true pixel art)
# ---------------------------------------------------------------------------
class Canvas:
    def __init__(self):
        self.im = Image.new("RGBA", (W, H), (0, 0, 0, 0))
        self.d = ImageDraw.Draw(self.im)

    def px(self, x, y, c):
        if 0 <= x < W and 0 <= y < H and c is not None:
            self.im.putpixel((int(x), int(y)), c)

    def rect(self, x, y, w, h, c):
        for yy in range(int(y), int(y + h)):
            for xx in range(int(x), int(x + w)):
                self.px(xx, yy, c)

    def hline(self, x, y, w, c):
        self.rect(x, y, w, 1, c)

    def vline(self, x, y, h, c):
        self.rect(x, y, 1, h, c)

    def ellipse(self, cx, cy, rx, ry, c):
        if rx <= 0 or ry <= 0:
            return
        for y in range(-int(ry), int(ry) + 1):
            for x in range(-int(rx), int(rx) + 1):
                if (x * x) / float(rx * rx) + (y * y) / float(ry * ry) <= 1.0:
                    self.px(cx + x, cy + y, c)

    def poly(self, pts, c):
        if len(pts) >= 3:
            self.d.polygon([(int(x), int(y)) for x, y in pts], fill=c)

    def limb(self, p0, p1, width, c):
        x0, y0 = p0
        x1, y1 = p1
        dx, dy = x1 - x0, y1 - y0
        ln = math.hypot(dx, dy) or 1.0
        nx, ny = -dy / ln * (width / 2.0), dx / ln * (width / 2.0)
        self.poly([(x0 + nx, y0 + ny), (x1 + nx, y1 + ny),
                   (x1 - nx, y1 - ny), (x0 - nx, y0 - ny)], c)

    def line(self, pts, width, c):
        for a, b in zip(pts, pts[1:]):
            self.limb(a, b, width, c)

    def outlined(self):
        arr = np.array(self.im)
        a = arr[:, :, 3] > 0
        dil = a.copy()
        dil[1:, :] |= a[:-1, :]
        dil[:-1, :] |= a[1:, :]
        dil[:, 1:] |= a[:, :-1]
        dil[:, :-1] |= a[:, 1:]
        edge = dil & ~a
        arr[edge] = (OUTLINE[0], OUTLINE[1], OUTLINE[2], 255)
        return Image.fromarray(arr, "RGBA")


# ---------------------------------------------------------------------------
# head (side view, facing right)
# ---------------------------------------------------------------------------
def draw_head_side(cv, hx=HEAD_X, hy=HEAD_Y, hair_sway=0, bob=0):
    hy = hy + bob
    sway = hair_sway

    # ---- long trailing hair behind the body ------------------------------
    tail = [(hx - 7, hy - 9), (hx - 13 + sway, hy + 1),
            (hx - 14 + sway, hy + 12), (hx - 12 + sway, hy + 22),
            (hx - 8 + sway, hy + 26), (hx - 5 + sway, hy + 20),
            (hx - 6, hy + 10), (hx - 3, hy + 2)]
    cv.poly(tail, P["blue_dark"])
    for i in range(3):
        cv.line([(hx - 10 + i * 2 + sway, hy + 6),
                 (hx - 10 + i + sway, hy + 23)], 1,
                (P["blue"], P["blue_mid"], P["blue_light"])[i])
    cv.px(hx - 9 + sway, hy + 25, P["lav"])
    cv.px(hx - 7 + sway, hy + 26, P["lav2"])

    # ---- hair cap with blue gradient -------------------------------------
    cv.ellipse(hx, hy, HEAD_R + 1, HEAD_R, P["deep"])
    cv.ellipse(hx - 1, hy - 2, HEAD_R - 1, HEAD_R - 2, P["blue_dark"])
    cv.ellipse(hx - 2, hy - 4, 8, 7, P["blue"])
    cv.ellipse(hx - 3, hy - 6, 5, 4, P["blue_mid"])
    cv.ellipse(hx - 5, hy - 8, 2, 1, P["blue_light"])
    cv.px(hx - 6, hy - 9, P["pale"])

    # ---- face (profile, front = right) -----------------------------------
    face = [(hx + 2, hy - 6), (hx + 9, hy - 4), (hx + 11, hy + 2),
            (hx + 9, hy + 8), (hx + 5, hy + 10), (hx + 2, hy + 8)]
    cv.poly(face, P["skin"])
    cv.px(hx + 8, hy + 9, P["skin2"])
    cv.px(hx + 5, hy + 9, P["skin2"])
    cv.px(hx + 11, hy + 3, P["skin2"])         # nose
    cv.px(hx + 11, hy + 4, P["skin2"])

    # ---- bangs over the forehead -----------------------------------------
    bangs = [(hx - 3, hy - 10), (hx + 10, hy - 6), (hx + 11, hy - 2),
             (hx + 6, hy - 4), (hx + 4, hy), (hx + 1, hy - 3),
             (hx - 2, hy - 2)]
    cv.poly(bangs, P["blue"])
    cv.line([(hx + 10, hy - 6), (hx + 11, hy - 3)], 1, P["blue_mid"])
    cv.line([(hx + 4, hy - 7), (hx + 5, hy - 3)], 1, P["blue_mid"])
    # side lock in front of the ear
    cv.line([(hx - 2, hy - 6), (hx - 2, hy + 4)], 2, P["blue_dark"])
    cv.px(hx - 1, hy + 6, P["blue"])

    # ---- big blue eye -----------------------------------------------------
    ex = hx + 6
    ey = hy + 1
    cv.rect(ex, ey, 4, 5, P["white2"])
    cv.rect(ex + 1, ey + 1, 2, 3, P["eye"])
    cv.px(ex + 1, ey + 2, P["pupil"])
    cv.px(ex + 1, ey + 1, P["pale"])
    cv.hline(ex - 1, ey - 1, 5, P["outline"])
    cv.px(ex + 3, ey, P["pale2"])
    cv.hline(ex - 1, ey - 3, 5, P["blue_dark"])       # eyebrow
    cv.hline(ex + 1, ey + 6, 2, P["blush"])           # blush
    cv.px(hx + 10, hy + 8, P["outline"])              # mouth

    # ---- white frilled maid headdress ------------------------------------
    # chunky lace band hugging the crown, with scalloped lace on the outer edge
    cy_band = hy - 1
    n_arc = 26
    for i in range(n_arc + 1):
        t = math.pi * (0.16 + 0.68 * i / n_arc)
        c, s = math.cos(t), math.sin(t)
        for r in range(8, 14):
            cv.px(hx - r * c, cy_band - r * s, P["white"])
        cv.px(hx - 8 * c, cy_band - 8 * s, P["pale2"])
        if i % 2 == 0:
            cv.px(hx - 14.2 * c, cy_band - 14.2 * s, P["white"])
            cv.px(hx - 14.2 * c, cy_band - 14.2 * s + 1, P["pale2"])
    # small blue bow at the back of the headdress
    cv.rect(hx - 10, hy - 8, 2, 2, P["blue_mid"])
    cv.px(hx - 11, hy - 7, P["blue"])
    cv.px(hx - 8, hy - 7, P["blue"])

    # ---- whale ear-fins ---------------------------------------------------
    cv.poly([(hx - 8, hy), (hx - 15, hy + 3), (hx - 13, hy + 6),
             (hx - 7, hy + 4)], P["pale"])
    cv.line([(hx - 13, hy + 3), (hx - 8, hy + 3)], 1, P["lav2"])
    cv.px(hx - 12, hy + 4, P["white2"])
    # far ear-fin silhouette behind
    cv.poly([(hx + 1, hy + 2), (hx - 3, hy + 4), (hx + 1, hy + 5)],
            P["lav2"])

    # ---- ahoge ------------------------------------------------------------
    cv.line([(hx - 1, hy - 11), (hx - 4, hy - 14), (hx - 2, hy - 16),
             (hx + 1, hy - 16)], 1, P["blue"])
    cv.px(hx, hy - 15, P["blue_light"])


# ---------------------------------------------------------------------------
# body (side view)
# ---------------------------------------------------------------------------
def draw_leg(cv, hip, foot, near=True, thigh=7.0, shin=9.0):
    """Two-bone leg: thigh skin -> white knee sock -> navy shoe."""
    hx, hy = hip
    fx, fy = foot
    dx, dy = fx - hx, fy - hy
    d = math.hypot(dx, dy)
    d = max(abs(thigh - shin) + 0.01, min(thigh + shin - 0.01, d))
    ux, uy = dx / (d or 1), dy / (d or 1)
    a = (thigh * thigh - shin * shin + d * d) / (2.0 * d)
    hh = math.sqrt(max(0.0, thigh * thigh - a * a))
    mx, my = hx + ux * a, hy + uy * a
    px, py = uy, -ux
    if px < 0:
        px, py = -px, -py
    knee = (mx + px * hh, my + py * hh)
    skin = P["skin"] if near else P["skin2"]
    sock = P["white"] if near else P["pale2"]
    shoe = P["navy"] if near else P["navy2"]
    cv.line([(hx, hy), knee], 3, skin)
    cv.line([knee, (fx, fy - 2)], 3, sock)
    # shoe (toe pointing right)
    cv.rect(fx - 1, fy - 2, 4, 2, shoe)
    cv.rect(fx - 2, fy - 1, 5, 1, shoe)
    cv.px(fx - 2, fy - 2, shoe)
    return knee


def draw_arm(cv, shoulder, hand, near=True):
    skin = P["skin"] if near else P["skin2"]
    hx, hy = shoulder
    wx, wy = hand
    ex = (hx + wx) / 2.0 + 1.0
    ey = (hy + wy) / 2.0 + 1.5
    cv.line([(hx, hy), (ex, ey)], 2, skin)
    cv.line([(ex, ey), (wx, wy)], 2, skin)
    cv.rect(wx - 1, wy - 1, 2, 2, skin)
    return (ex, ey)


def draw_torso_side(cv, hx, bob=0):
    """Navy maid bodice + white apron with whale motif + white collar."""
    y0 = SHOULDER_Y + bob
    cv.rect(hx - 1, y0 - 2, 3, 2, P["skin2"])                  # neck
    cv.poly([(hx - 6, y0), (hx + 6, y0), (hx + 7, y0 + 11),
             (hx - 6, y0 + 11)], P["navy"])
    cv.line([(hx + 5, y0 + 1), (hx + 6, y0 + 10)], 1, P["navy2"])
    cv.hline(hx - 4, y0, 9, P["white"])                        # collar
    cv.px(hx - 4, y0 + 1, P["pale2"])
    # apron front
    cv.poly([(hx + 1, y0 + 2), (hx + 6, y0 + 2), (hx + 7, y0 + 12),
             (hx + 1, y0 + 12)], P["white"])
    cv.vline(hx + 1, y0 + 3, 8, P["pale2"])
    # whale motif (blue whale + tail on the apron)
    cv.rect(hx + 3, y0 + 6, 2, 1, P["blue"])
    cv.px(hx + 3, y0 + 7, P["blue"])
    cv.px(hx + 5, y0 + 5, P["blue_mid"])
    cv.px(hx + 6, y0 + 6, P["blue_mid"])


def draw_skirt_side(cv, hx, y0, sway=0):
    """Flared navy skirt with white lace hem + whale tail fin behind."""
    cv.poly([(hx - 7, y0 + 1), (hx - 12 + sway, y0 + 1),
             (hx - 11 + sway, y0 + 4), (hx - 7, y0 + 4)], P["blue_mid"])
    cv.px(hx - 11 + sway, y0 + 2, P["blue_light"])
    cv.poly([(hx - 6, y0), (hx + 6, y0), (hx + 10 + sway, y0 + 5),
             (hx + 9 + sway, y0 + 6), (hx - 10 + sway, y0 + 6),
             (hx - 11 + sway, y0 + 5)], P["navy"])
    for dx in (-5, -1, 3):
        cv.line([(hx + dx, y0 + 1), (hx + dx + 1 + sway, y0 + 5)], 1,
                P["navy2"])
    # white lace hem
    for i in range(-10, 11):
        cv.px(hx + i + sway, y0 + 6, P["white"] if i % 2 == 0 else P["pale2"])


def draw_puff_sleeve(cv, x, y, near=True):
    cv.ellipse(x, y, 2, 2, P["white"] if near else P["pale2"])
    cv.px(x - 1, y + 1, P["pale2"])


# ---------------------------------------------------------------------------
# run cycle
# ---------------------------------------------------------------------------
# Hand-tuned 8-frame run cycle.  `foot` = (x offset from hip, y lift above the
# ground row) per frame; the near leg uses frame i, the far leg frame (i+4)%8,
# so frame 8 == frame 0.  Every frame keeps exactly one foot with lift 0 so the
# lowest pixel is always on the bottom row (no vertical jumping in-game).
#
# v1 = shipped frames.  v2 = optional "more dynamic run" variant following the
# AI pixel-sheet poses (bigger stride, higher knee/heel lift, +-2 px body bob).
RUN_VARIANTS = {
    "v1": dict(
        foot=[(8, 0), (4, 0), (-2, 0), (-6, -1), (-8, -2), (-4, -2),
              (2, -1), (6, 0)],
        bob=[1, 0, -1, 0, 1, 0, -1, 0],
        hand=[(5, 3), (4, 4), (2, 5), (0, 5), (-1, 4), (1, 3), (4, 3),
              (6, 2)],
        sway=[0, 1, 1, 0, -1, -1, 0, 0],
        thigh=7.0, shin=9.0,
    ),
    "v2": dict(
        # bigger stride (+11/-11 vs +8/-6), higher swing lift (-6 vs -2)
        foot=[(11, 0), (3, 0), (-6, 0), (-11, -2), (-7, -6), (-1, -6),
              (6, -4), (9, 0)],
        bob=[2, 0, -2, 0, 2, 0, -2, 0],
        # arm swing opposite to the same-side leg (contralateral run arms)
        hand=[(-4, 4), (-1, 4), (3, 5), (6, 5), (6, 4), (2, 4), (-2, 4),
              (-5, 3)],
        sway=[0, 2, 2, 1, 0, -2, -2, -1],
        thigh=9.0, shin=11.0,
    ),
}
FOOT = RUN_VARIANTS["v1"]["foot"]
BOB = RUN_VARIANTS["v1"]["bob"]
HAND = RUN_VARIANTS["v1"]["hand"]
SWAY = RUN_VARIANTS["v1"]["sway"]


def draw_run_frame(i, variant="v1"):
    v = RUN_VARIANTS[variant]
    FOOT, BOB, HAND, SWAY = v["foot"], v["bob"], v["hand"], v["sway"]
    thigh, shin = v["thigh"], v["shin"]
    cv = Canvas()
    bob = BOB[i]
    hip = (HIP_X, HIP_Y + bob)
    sh = (hip[0] + 3, SHOULDER_Y + bob)
    sway = SWAY[i]

    # far arm (behind the torso)
    fi = (i + 4) % 8
    draw_arm(cv, (sh[0] - 3, sh[1] + 1),
             (hip[0] + HAND[fi][0] - 3, sh[1] + HAND[fi][1]), near=False)
    # far leg
    draw_leg(cv, (hip[0] - 3, hip[1]),
             (hip[0] + FOOT[fi][0] - 3, GROUND + FOOT[fi][1]), near=False,
             thigh=thigh, shin=shin)
    # head + long hair (behind the torso)
    draw_head_side(cv, HEAD_X, HEAD_Y, hair_sway=sway, bob=bob)
    # near leg
    draw_leg(cv, (hip[0] + 1, hip[1]),
             (hip[0] + FOOT[i][0] + 1, GROUND + FOOT[i][1]),
             thigh=thigh, shin=shin)
    # skirt, torso, near arm
    draw_skirt_side(cv, hip[0], hip[1] + 1, sway=sway)
    draw_torso_side(cv, hip[0], bob=bob)
    draw_puff_sleeve(cv, sh[0], sh[1] + 1)
    draw_arm(cv, sh, (hip[0] + HAND[i][0], sh[1] + HAND[i][1]))
    return cv.outlined()


# ---------------------------------------------------------------------------
# front-facing idle
# ---------------------------------------------------------------------------
def draw_idle():
    cv = Canvas()
    cx = 32
    hip_y = HIP_Y + 1
    sh_y = SHOULDER_Y + 1
    hcy = HEAD_Y

    # long hair both sides
    for side in (-1, 1):
        cv.poly([(cx + side * 8, hcy - 8),
                 (cx + side * 14, hcy + 6),
                 (cx + side * 13, hip_y + 2),
                 (cx + side * 9, hip_y + 6),
                 (cx + side * 7, hip_y),
                 (cx + side * 7, hcy + 2)], P["blue_dark"])
        cv.line([(cx + side * 10, hcy + 4),
                 (cx + side * 11, hip_y + 3)], 1, P["blue"])
        cv.line([(cx + side * 12, hcy + 8),
                 (cx + side * 12, hip_y - 1)], 1, P["blue_mid"])
    # hair cap
    cv.ellipse(cx, hcy, HEAD_R + 1, HEAD_R, P["deep"])
    cv.ellipse(cx, hcy - 2, HEAD_R - 1, HEAD_R - 2, P["blue_dark"])
    cv.ellipse(cx, hcy - 4, 8, 7, P["blue"])
    cv.ellipse(cx - 1, hcy - 6, 5, 4, P["blue_mid"])
    cv.ellipse(cx - 3, hcy - 8, 3, 2, P["lav2"])
    # face
    cv.ellipse(cx, hcy + 3, 8, 7, P["skin"])
    cv.ellipse(cx, hcy + 5, 6, 5, P["skin"])
    # bangs
    cv.poly([(cx - 9, hcy - 6), (cx + 9, hcy - 6), (cx + 9, hcy - 1),
             (cx + 5, hcy - 4), (cx + 2, hcy - 1), (cx - 2, hcy - 4),
             (cx - 5, hcy - 1), (cx - 9, hcy - 2)], P["blue"])
    cv.px(cx - 5, hcy - 5, P["blue_mid"])
    cv.px(cx + 4, hcy - 6, P["blue_mid"])
    # eyes
    for ex in (cx - 6, cx + 3):
        cv.rect(ex, hcy + 2, 4, 5, P["white2"])
        cv.rect(ex + 1, hcy + 3, 2, 3, P["eye"])
        cv.px(ex + 1, hcy + 4, P["pupil"])
        cv.px(ex + 1, hcy + 3, P["pale"])
        cv.hline(ex - 1, hcy + 1, 6, P["outline"])
        cv.hline(ex - 1, hcy - 1, 5, P["blue_dark"])
    cv.hline(cx - 8, hcy + 8, 2, P["blush"])
    cv.hline(cx + 7, hcy + 8, 2, P["blush"])
    cv.px(cx, hcy + 9, P["outline"])
    # headdress: chunky lace band hugging the crown
    cy_band = hcy - 1
    n_arc = 26
    for i in range(n_arc + 1):
        t = math.pi * (0.16 + 0.68 * i / n_arc)
        c, s = math.cos(t), math.sin(t)
        for r in range(8, 14):
            cv.px(cx - r * c, cy_band - r * s, P["white"])
        cv.px(cx - 8 * c, cy_band - 8 * s, P["pale2"])
        if i % 2 == 0:
            cv.px(cx - 14.2 * c, cy_band - 14.2 * s, P["white"])
            cv.px(cx - 14.2 * c, cy_band - 14.2 * s + 1, P["pale2"])
    # ear fins both sides
    for side in (-1, 1):
        cv.poly([(cx + side * 9, hcy + 1), (cx + side * 15, hcy + 4),
                 (cx + side * 14, hcy + 7), (cx + side * 9, hcy + 6)],
                P["pale"])
        cv.line([(cx + side * 14, hcy + 5), (cx + side * 10, hcy + 4)], 1,
                P["lav2"])
    # ahoge
    cv.line([(cx - 1, hcy - 12), (cx - 4, hcy - 15), (cx - 1, hcy - 17),
             (cx + 2, hcy - 16)], 1, P["blue"])
    cv.px(cx + 1, hcy - 15, P["blue_light"])

    # body
    cv.rect(cx - 1, sh_y - 2, 3, 2, P["skin2"])
    cv.poly([(cx - 7, sh_y + 1), (cx + 7, sh_y + 1), (cx + 6, hip_y),
             (cx - 6, hip_y)], P["navy"])
    cv.hline(cx - 5, sh_y + 1, 11, P["white"])
    cv.poly([(cx - 4, sh_y + 3), (cx + 4, sh_y + 3), (cx + 4, hip_y + 1),
             (cx - 4, hip_y + 1)], P["white"])
    cv.vline(cx - 4, sh_y + 4, hip_y - sh_y - 2, P["pale2"])
    cv.vline(cx + 3, sh_y + 4, hip_y - sh_y - 2, P["pale2"])
    cv.rect(cx - 2, hip_y - 5, 2, 2, P["blue"])
    cv.px(cx, hip_y - 4, P["blue_mid"])
    cv.px(cx + 1, hip_y - 6, P["blue_mid"])
    # arms
    for side in (-1, 1):
        draw_puff_sleeve(cv, cx + side * 8, sh_y + 2)
        cv.line([(cx + side * 8, sh_y + 3), (cx + side * 9, hip_y - 1)], 2,
                P["skin"])
        cv.rect(cx + side * 9 - 1, hip_y - 2, 2, 2, P["skin"])
    # skirt
    cv.poly([(cx - 7, hip_y), (cx + 7, hip_y), (cx + 11, hip_y + 7),
             (cx + 9, hip_y + 8), (cx - 9, hip_y + 8),
             (cx - 11, hip_y + 7)], P["navy"])
    for dx in (-6, -2, 2, 6):
        cv.line([(cx + dx, hip_y + 1), (cx + dx * 1.3, hip_y + 6)], 1,
                P["navy2"])
    for i in range(-10, 11):
        cv.px(cx + i, hip_y + 8, P["white"] if i % 2 == 0 else P["pale2"])
    # legs + shoes (feet reach the bottom row, same baseline as the run frames)
    for side in (-1, 1):
        cv.rect(cx + side * 4 - 1, hip_y + 8, 2, 6, P["white"])
        cv.rect(cx + side * 4 - 2, hip_y + 14, 3, 2, P["navy"])
        cv.px(cx + side * 4 - 3, hip_y + 15, P["navy"])
    return cv.outlined()


# ---------------------------------------------------------------------------
# fallen / asleep (scan finished)
# ---------------------------------------------------------------------------
def draw_fallen():
    cv = Canvas()
    gy = GROUND
    # hair spread on the floor behind the head
    cv.poly([(36, gy - 12), (26, gy - 16), (14, gy - 12), (8, gy - 6),
             (14, gy - 2), (26, gy - 4), (36, gy - 6)], P["blue_dark"])
    for i in range(3):
        cv.line([(32 - i * 7, gy - 12), (11 + i * 2, gy - 6)], 1,
                (P["blue"], P["blue_mid"], P["blue_light"])[i])
    cv.px(10, gy - 7, P["lav"])
    cv.px(13, gy - 5, P["lav2"])
    # head lying on the ground (round hair cap, face right)
    hcx, hcy = 45, gy - 9
    cv.ellipse(hcx, hcy, 11, 9, P["deep"])
    cv.ellipse(hcx - 1, hcy - 1, 9, 8, P["blue_dark"])
    cv.ellipse(hcx - 2, hcy - 2, 7, 6, P["blue"])
    cv.ellipse(hcx - 3, hcy - 3, 4, 3, P["blue_mid"])
    cv.ellipse(hcx - 4, hcy - 4, 2, 2, P["lav2"])
    # face (front = right)
    cv.ellipse(hcx + 5, hcy + 3, 6, 6, P["skin"])
    cv.px(hcx + 10, hcy + 2, P["skin2"])
    # closed sleeping eyes + blush + mouth
    cv.hline(hcx + 5, hcy + 1, 3, P["outline"])
    cv.hline(hcx + 8, hcy + 3, 3, P["outline"])
    cv.hline(hcx + 6, hcy + 5, 2, P["blush"])
    cv.px(hcx + 8, hcy + 6, P["outline"])
    # bangs
    cv.poly([(hcx - 3, hcy - 6), (hcx + 9, hcy - 4), (hcx + 10, hcy - 1),
             (hcx + 5, hcy - 2), (hcx + 1, hcy - 1), (hcx - 3, hcy - 2)],
            P["blue"])
    # white headdress band
    cv.poly([(hcx - 9, hcy - 7), (hcx + 7, hcy - 7),
             (hcx + 8, hcy - 4), (hcx - 8, hcy - 4)], P["white"])
    for i in range(-7, 8, 2):
        cv.px(hcx + i, hcy - 3, P["pale2"])
    # ear fin
    cv.poly([(hcx - 9, hcy + 2), (hcx - 14, hcy + 4),
             (hcx - 13, hcy + 6), (hcx - 8, hcy + 6)], P["pale"])
    # body lying to the left: navy dress + white apron
    cv.poly([(33, gy - 7), (21, gy - 8), (14, gy - 4), (22, gy - 1),
             (34, gy - 2)], P["navy"])
    cv.poly([(25, gy - 6), (17, gy - 6), (16, gy - 3), (25, gy - 2)],
            P["white"])
    cv.px(20, gy - 4, P["blue"])
    cv.px(21, gy - 4, P["blue_mid"])
    # bent legs, white socks + navy shoes
    cv.line([(29, gy - 4), (31, gy - 1)], 3, P["white"])
    cv.rect(31, gy - 2, 4, 2, P["navy"])
    cv.line([(33, gy - 6), (35, gy - 3)], 3, P["white"])
    cv.rect(35, gy - 4, 4, 2, P["navy"])
    # arms tucked
    cv.line([(37, gy - 8), (34, gy - 5)], 2, P["skin"])
    cv.line([(39, gy - 7), (36, gy - 4)], 2, P["skin2"])
    # Zzz (kept left of x=59 so the whole sprite stays inside the 400 px
    # top screen when app.c draws it at the end of the progress bar)
    for i, (zx, zy) in enumerate(((48, gy - 16), (51, gy - 22),
                                  (53, gy - 27))):
        col = (P["white"], P["pale"], P["lav2"])[i]
        cv.hline(zx, zy, 3, col)
        cv.px(zx + 2, zy + 1, col)
        cv.px(zx + 1, zy + 2, col)
        cv.px(zx, zy + 3, col)
    return cv.outlined()


# ---------------------------------------------------------------------------
# main
# ---------------------------------------------------------------------------
def main():
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--variant", default="v1", choices=sorted(RUN_VARIANTS),
                    help="v1 = shipped run cycle; v2 = optional more dynamic run")
    ap.add_argument("--out-dir", default=None,
                    help="texture (2x) output dir; default work/frames_native")
    ap.add_argument("--native-dir", default=None,
                    help="1:1 native output dir; default work/frames_native_1x")
    ap.add_argument("--contact", default=None,
                    help="6x contact sheet path; default work/author_contact_6x.png")
    args = ap.parse_args()

    out = args.out_dir or os.path.join(WORK, "frames_native")
    os.makedirs(out, exist_ok=True)
    # also keep true 1:1 native copies for debugging / GIF previews
    nat_out = args.native_dir or os.path.join(WORK, "frames_native_1x")
    os.makedirs(nat_out, exist_ok=True)
    frames = []

    def add(fr, idx):
        frames.append(fr)
        save_frame(fr, os.path.join(out, "chibi_%d.png" % idx))
        fr.save(os.path.join(nat_out, "chibi_%d.png" % idx))

    for i in range(8):
        add(draw_run_frame(i, variant=args.variant), i)
    add(draw_fallen(), 8)
    add(draw_idle(), 9)

    k = 6
    pad = 6
    Wt = pad + len(frames) * (W * k + pad)
    Ht = pad + H * k + 16
    sheet = Image.new("RGB", (Wt, Ht), (236, 240, 247))
    d = ImageDraw.Draw(sheet)
    for n, fr in enumerate(frames):
        big = fr.resize((W * k, H * k), Image.NEAREST)
        x = pad + n * (W * k + pad)
        sheet.paste(big, (x, pad + 16), big)
        d.text((x + 2, pad + 2), str(n), fill=(60, 70, 100))
    p = args.contact or os.path.join(WORK, "author_contact_6x.png")
    sheet.save(p)
    # frame layout contract for make_preview.py / t3s generation
    import json
    with open(os.path.join(WORK, "frames.json"), "w", encoding="utf-8") as f:
        json.dump({"run": 8, "fallen": 8, "idle": 9,
                   "native": [W, H], "texture": [W * 2, H * 2],
                   "note": "authored pixel frames (see tools/comfy_v18/); "
                           "ComfyUI design sheets in assets/comfy/v18/raw/"},
                  f, ensure_ascii=False, indent=1)
    print("authored %d frames (run variant %s) -> %s\ncontact sheet: %s"
          % (len(frames), args.variant, out, p))


if __name__ == "__main__":
    main()

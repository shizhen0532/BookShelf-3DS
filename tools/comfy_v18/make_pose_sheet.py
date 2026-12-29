#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""make_pose_sheet.py - programmatic OpenPose skeleton sheet for the v1.8
right-facing run cycle.

Why draw the skeleton ourselves: the local ComfyUI install has no OpenPose
preprocessor custom node (the Impact/Aux packs are disabled), but the core
ControlNet Union model accepts *raw OpenPose images*.  Drawing the COCO-18
skeleton with the canonical OpenPose limb colours gives exact control over the
run-cycle phases and the sprite-sheet layout, so one sampling produces all 8
poses with a consistent character.

Layout: 4 cols x 2 rows on a 1024x1024 canvas -> each pose gets a 256x512
portrait cell (a chibi is a portrait figure), the character fills ~68% of the
cell height with head-room + foot-room, and both feet are on the ground line in
the stance phase (2-bone IK, so the AI never draws a floating/crouching pose).

Output:
    assets/comfy/v18/work/v18_pose_run_8f.png          1024x1024 control image
    assets/comfy/v18/work/v18_pose_run_8f_preview.png  half-size preview
"""
from __future__ import annotations

import argparse
import math
import os

from PIL import Image, ImageDraw

# ---------------------------------------------------------------------------
# OpenPose COCO-18 canonical colours / limb list (same table as
# controlnet_aux.util.draw_bodypose so the union ControlNet sees a familiar
# input).
# ---------------------------------------------------------------------------
COLORS = [
    (255, 0, 0), (255, 85, 0), (255, 170, 0), (255, 255, 0),
    (170, 255, 0), (85, 255, 0), (0, 255, 0), (0, 255, 85),
    (0, 255, 170), (0, 255, 255), (0, 170, 255), (0, 85, 255),
    (0, 0, 255), (85, 0, 255), (170, 0, 255), (255, 0, 255),
    (255, 0, 170), (255, 0, 85),
]
# 1-based index pairs exactly as controlnet_aux
LIMBS = [
    (2, 3), (2, 6), (3, 4), (4, 5), (6, 7), (7, 8),
    (2, 9), (9, 10), (10, 11), (2, 12), (12, 13), (13, 14),
    (2, 1), (1, 15), (15, 17), (1, 16), (16, 18),
]
# keypoint order: 0 nose, 1 neck, 2 Rshoulder, 3 Relbow, 4 Rwrist,
# 5 Lshoulder, 6 Lelbow, 7 Lwrist, 8 Rhip, 9 Rknee, 10 Rankle,
# 11 Lhip, 12 Lknee, 13 Lknee, 14 Reye, 15 Leye, 16 Rear, 17 Lear
COLS, ROWS = 4, 2
CELL_W, CELL_H = 256, 512


# ---------------------------------------------------------------------------
# 2-bone IK: place the knee between the hip and the ankle, bending forward
# ---------------------------------------------------------------------------
def _leg_ik(hip, ankle, l1, l2, bow=1.0):
    hx, hy = hip
    ax, ay = ankle
    dx, dy = ax - hx, ay - hy
    d = math.hypot(dx, dy)
    d = max(abs(l1 - l2) + 1e-3, min(l1 + l2 - 1e-3, d))
    if d < 1e-6:
        return (hx, hy + l1)
    # normalise the hip->ankle direction and re-derive the clamped ankle
    ux, uy = dx / max(1e-6, math.hypot(dx, dy)), dy / max(1e-6, math.hypot(dx, dy))
    ax2, ay2 = hx + ux * d, hy + uy * d
    a = (l1 * l1 - l2 * l2 + d * d) / (2.0 * d)
    h = math.sqrt(max(0.0, l1 * l1 - a * a))
    mx, my = hx + ux * a, hy + uy * a
    # perpendicular; choose the side that bends the knee towards +x (forward)
    px, py = uy, -ux
    if px < 0:
        px, py = -px, -py
    return (mx + px * h * bow, my + py * h * bow)


def _leg_ankle(phase: float, hip_x: float, ground_y: float, stride: float,
               lift: float):
    """Desired ankle position for a run-cycle phase 0..1.

    Stance 0..0.45: foot on the ground sliding from front to back.
    Swing 0.45..1.0: foot lifts and swings forward again.
    """
    phase %= 1.0
    if phase < 0.45:
        u = phase / 0.45
        x = hip_x + stride * (1.0 - 2.0 * u)
        y = ground_y - (lift * 0.06 * max(0.0, (u - 0.82) / 0.18))
    else:
        s = (phase - 0.45) / 0.55
        ease = 0.5 - 0.5 * math.cos(math.pi * s)      # smooth 0..1
        x = hip_x - stride + 2.0 * stride * ease
        y = ground_y - lift * math.sin(math.pi * s)
    return (x, y)


def _arm(phase: float, shoulder, upper: float, fore: float, amp=1.0):
    """Bent running arm, hand up near the chest (classic 90deg elbow)."""
    a = 2.0 * math.pi * (phase % 1.0)
    swing = math.sin(a) * amp                       # forward/back
    ang = math.radians(48.0 * swing)                # upper arm from vertical
    ex = shoulder[0] + math.sin(ang) * upper
    ey = shoulder[1] + math.cos(ang) * upper
    # forearm flexed ~95 deg, hand rides high in front when the arm is forward
    flex = math.radians(95.0)
    fang = ang + flex
    wx = ex + math.sin(fang) * fore * (0.55 + 0.45 * max(0.0, swing))
    wy = ey + math.cos(fang) * fore * (0.55 + 0.45 * max(0.0, swing))
    return (ex, ey), (wx, wy)


def pose_keypoints(frame: int, nframes: int = 8, cw: int = CELL_W,
                   ch: int = CELL_H):
    """COCO-18 keypoints for run-cycle frame `frame` of `nframes`.

    Coordinate origin = cell top-left, y grows downwards.  The character faces
    +x (right).
    """
    t = frame / nframes
    ground = 0.90 * ch
    stride = 0.250 * cw                 # +-64 px at 256x512 (bigger stride)
    lift = 0.120 * ch                   # swing foot lift
    l1, l2 = 0.140 * ch, 0.190 * ch     # thigh / shin (sum 0.33*512 = 169)
    upper, fore = 0.075 * ch, 0.070 * ch

    # 2 bounces per cycle: lowest at contact, highest mid-flight
    bob = 0.022 * ch * math.cos(2.0 * math.pi * (2.0 * t))
    hip_y = ground - 0.297 * ch + bob
    hip_x = cw * 0.5 + 0.010 * cw * math.cos(2.0 * math.pi * t)
    neck_x = hip_x + 0.045 * cw
    neck_y = hip_y - 0.150 * ch
    nose_x = neck_x + 0.115 * cw
    nose_y = neck_y - 0.100 * ch
    reye = (nose_x + 2.0, nose_y - 6.0)
    leye = (nose_x - 14.0, nose_y - 6.0)
    rear = (nose_x - 12.0, nose_y + 3.0)
    lear = (nose_x - 22.0, nose_y + 4.0)

    near_hip = (hip_x + 0.012 * cw, hip_y)
    far_hip = (hip_x - 0.012 * cw, hip_y)
    near_sh = (neck_x - 0.008 * cw, neck_y + 0.020 * ch)
    far_sh = (neck_x - 0.035 * cw, neck_y + 0.017 * ch)

    p_near = t
    p_far = (t + 0.5) % 1.0

    ank_n = _leg_ankle(p_near, near_hip[0], ground, stride, lift)
    ank_f = _leg_ankle(p_far, far_hip[0], ground, stride, lift)
    kn_n = _leg_ik(near_hip, ank_n, l1, l2)
    kn_f = _leg_ik(far_hip, ank_f, l1, l2, bow=0.92)

    # arms swing opposite to the same-side leg
    el_n, wr_n = _arm((p_near + 0.5) % 1.0, near_sh, upper, fore, 1.0)
    el_f, wr_f = _arm((p_far + 0.5) % 1.0, far_sh, upper, fore, 0.72)

    kp = [
        nose_x, nose_y,          # 0 nose
        neck_x, neck_y,          # 1 neck
        near_sh[0], near_sh[1],  # 2 Rshoulder (viewer-facing side)
        el_n[0], el_n[1],        # 3 Relbow
        wr_n[0], wr_n[1],        # 4 Rwrist
        far_sh[0], far_sh[1],    # 5 Lshoulder
        el_f[0], el_f[1],        # 6 Lelbow
        wr_f[0], wr_f[1],        # 7 Lwrist
        near_hip[0], near_hip[1],   # 8 Rhip
        kn_n[0], kn_n[1],           # 9 Rknee
        ank_n[0], ank_n[1],         # 10 Rankle
        far_hip[0], far_hip[1],     # 11 Lhip
        kn_f[0], kn_f[1],           # 12 Lknee
        ank_f[0], ank_f[1],         # 13 Lankle
        reye[0], reye[1],           # 14 Reye
        leye[0], leye[1],           # 15 Leye
        rear[0], rear[1],           # 16 Rear
        lear[0], lear[1],           # 17 Lear
    ]
    return kp


def draw_skeleton(draw: ImageDraw.ImageDraw, kp, ox: float, oy: float,
                  limb_w: int, joint_r: int):
    """Draw one COCO-18 skeleton in the canonical OpenPose style."""
    pts = [(kp[i * 2] + ox, kp[i * 2 + 1] + oy) for i in range(18)]
    for i, (a, b) in enumerate(LIMBS):
        x0, y0 = pts[a - 1]
        x1, y1 = pts[b - 1]
        draw.line([(x0, y0), (x1, y1)], fill=COLORS[i], width=limb_w)
        draw.ellipse([x0 - limb_w / 2, y0 - limb_w / 2,
                      x0 + limb_w / 2, y0 + limb_w / 2], fill=COLORS[i])
        draw.ellipse([x1 - limb_w / 2, y1 - limb_w / 2,
                      x1 + limb_w / 2, y1 + limb_w / 2], fill=COLORS[i])
    for i in range(18):
        x, y = pts[i]
        draw.ellipse([x - joint_r, y - joint_r, x + joint_r, y + joint_r],
                     fill=COLORS[i])


def build_pose_sheet(nframes: int = 8, cell_w: int = CELL_W,
                     cell_h: int = CELL_H, cols: int = COLS, rows: int = ROWS,
                     limb_w: int = 16, joint_r: int = 9):
    W, H = cell_w * cols, cell_h * rows
    canvas = Image.new("RGB", (W, H), (0, 0, 0))
    draw = ImageDraw.Draw(canvas)
    for f in range(nframes):
        cx = (f % cols) * cell_w
        cy = (f // cols) * cell_h
        kp = pose_keypoints(f, nframes, cw=cell_w, ch=cell_h)
        draw_skeleton(draw, kp, cx, cy, limb_w, joint_r)
    return canvas


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=r".\assets\comfy\v18\work")
    ap.add_argument("--nframes", type=int, default=8)
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    sheet = build_pose_sheet(args.nframes)
    p = os.path.join(args.out, "v18_pose_run_8f.png")
    sheet.save(p)
    print("wrote", p, sheet.size)
    sheet.resize((sheet.width // 2, sheet.height // 2),
                 Image.LANCZOS).save(p.replace(".png", "_preview.png"))


if __name__ == "__main__":
    main()

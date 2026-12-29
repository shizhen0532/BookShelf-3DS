#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""gen_v18.py - v1.8 BookShelf 3DS chibi art generation via the LOCAL ComfyUI.

Pipeline (all local, 8 GB VRAM friendly):
  1. prepare  : crop the user's three-view reference (front + side view) and the
                reconstructed 47x61 pixel-art reference, copy them into the
                ComfyUI input dir.
  2. pose     : make_pose_sheet.py draws a 4x2 OpenPose run cycle.
  3. sample   : one SDXL sampling of Animagine XL 4.0 with
                - ControlNet Union (openpose, promax)  -> pose/layout
                - IPAdapter (reconstructed pixel art)  -> pixel-art style/palette
                - IPAdapter (side-view character crop) -> character identity
                producing a 1024x512 sheet with all 8 run poses at once.
  4. post     : postprocess_v18.py turns the sheet into RGBA4444-ready PNG
                frames (palette quantise, native pixel grid, dark outline, 2x).

The script submits the API-format workflow, polls /history and downloads the
results with /view, then archives the exact workflow JSON next to the images so
the result is reproducible:
    assets/comfy/v18/raw/<name>.png
    assets/comfy/v18/workflow/<name>.json

Usage:
    python tools/comfy_v18/gen_v18.py --job run_sheet
    python tools/comfy_v18/gen_v18.py --job fallen
    python tools/comfy_v18/gen_v18.py --job idle
    python tools/comfy_v18/gen_v18.py --job all
"""
from __future__ import annotations

import argparse
import json
import os
import shutil
import time
import urllib.error
import urllib.parse
import urllib.request

from PIL import Image

HOST = "http://127.0.0.1:8188"
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
ASSETS = os.path.join(ROOT, "assets", "comfy", "v18")
RAW = os.path.join(ASSETS, "raw")
WORK = os.path.join(ASSETS, "work")
WF = os.path.join(ASSETS, "workflow")
COMFY_INPUT = r"G:\Comfy-Desktop\ComfyUI-Shared\input"

CKPT = "animagine-xl-4.0.safetensors"
CN_UNION = "controlnet-union-sdxl-promax.safetensors"
IPADAPTER = "ip-adapter-plus_sdxl_vit-h.safetensors"
CLIP_VISION = "CLIP-ViT-H-14-laion2B-s32B-b79K.safetensors"
VAE = "sdxl_vae.safetensors"

REF_THREEVIEW = r"cache\v18-auto\refs\ref-threeview-chibi.jpg"
REF_PIXEL = r"cache\v18-auto\refs\ref-pixel-style-reconstructed-47x61.png"

POS_PREFIX = (
    "masterpiece, best quality, character sheet, full body, whole body, "
    "feet on the ground, dynamic running pose, mid-stride, arms swinging, "
    "side view, chibi, 1girl, solo, dark blue hair, navy blue hair, "
    "blue gradient long hair, ahoge, white frilled maid headdress, lace trim, "
    "whale ear fins, big blue eyes, blush, navy blue maid dress, "
    "white apron, whale print, maid, dark shoes, white socks, "
    "flat color, cel shading, limited palette, dark outline, white background, "
    "simple background, 8 frames in a 4 by 2 grid, each frame a different "
    "running pose, identical character, same size, wide shot"
)
NEG = (
    "lowres, bad anatomy, bad hands, missing fingers, extra digits, text, "
    "watermark, signature, username, 3d, realistic, photo, blurry, "
    "multiple views, front view, back view, extra characters, inconsistent, "
    "asymmetric eyes, scenery, gradient background, detailed background, "
    "pale hair, silver hair, white hair, grey hair, lavender hair, blond hair, "
    "cropped, out of frame, close-up, cut off feet, cut off head, kneeling, "
    "sitting, crouching, white blobs, thick painting, brush strokes, "
    "messy lines, worst quality, low quality, low score, bad score, "
    "average score, chromatic aberration"
)

# pixel-art style prompt (v1.8 optional round): Animagine is an anime model, so
# asking for flat 16-bit sprite art gives much flatter shading that survives the
# 58 px native-grid downscale than the regular painterly prompt.
PIXEL_PREFIX = (
    "pixel art, 16-bit, sprite, flat color, thick black outline, "
    "2-tone shading, limited palette, character sheet, full body, whole body, "
    "feet on the ground, dynamic running pose, mid-stride, side view, chibi, "
    "1girl, solo, dark blue hair, blue gradient long hair, ahoge, "
    "white frilled maid headdress, lace trim, whale ear fins, big blue eyes, "
    "blush, navy blue maid dress, white apron, whale print, maid, dark shoes, "
    "white background, simple background, 8 frames in a 4 by 2 grid, "
    "each frame a different running pose, identical character, same size, "
    "wide shot"
)
NEG_PIXEL = (
    NEG + ", soft shading, gradient shading, anti-aliased, painterly, "
             "brushwork, semi realistic, detail, noise, dither"
)


# ---------------------------------------------------------------------------
# ComfyUI HTTP helpers
# ---------------------------------------------------------------------------
def api(path, data=None, timeout=60):
    url = HOST + path
    body = None
    headers = {}
    if data is not None:
        body = json.dumps(data).encode("utf-8")
        headers["content-type"] = "application/json"
    req = urllib.request.Request(url, data=body, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.load(r)
    except urllib.error.HTTPError as e:
        detail = e.read().decode("utf-8", "replace")
        raise RuntimeError("comfy HTTP %d on %s: %s" % (e.code, path, detail[:4000]))


def submit(workflow, client_id="dsh-v18-art"):
    res = api("/prompt", {"prompt": workflow, "client_id": client_id})
    return res["prompt_id"]


def wait(prompt_id, label, timeout=600):
    t0 = time.time()
    while time.time() - t0 < timeout:
        time.sleep(2.0)
        try:
            h = api("/history/" + prompt_id)
        except Exception:
            continue
        rec = h.get(prompt_id)
        if not rec:
            continue
        st = rec.get("status", {})
        if st.get("status_str") == "error":
            raise RuntimeError("comfy error: " + json.dumps(st)[:1200])
        outs = rec.get("outputs") or {}
        if outs:
            return outs
    raise TimeoutError("comfy timeout for " + label)


def download(outputs, name):
    os.makedirs(RAW, exist_ok=True)
    saved = []
    for node_out in outputs.values():
        for im in node_out.get("images", []):
            q = urllib.parse.urlencode({
                "filename": im["filename"],
                "subfolder": im.get("subfolder", ""),
                "type": im.get("type", "output"),
            })
            with urllib.request.urlopen(HOST + "/view?" + q, timeout=120) as r:
                buf = r.read()
            p = os.path.join(RAW, name + ".png")
            with open(p, "wb") as f:
                f.write(buf)
            saved.append(p)
    return saved


def save_workflow(name, workflow):
    os.makedirs(WF, exist_ok=True)
    p = os.path.join(WF, name + ".json")
    with open(p, "w", encoding="utf-8") as f:
        json.dump({"prompt": workflow,
                   "meta": {"created": time.strftime("%Y-%m-%d %H:%M:%S"),
                            "host": HOST,
                            "note": "API-format workflow for the local ComfyUI; "
                                    "run tools/comfy_v18/gen_v18.py to replay"}},
                  f, ensure_ascii=False, indent=1)
    return p


# ---------------------------------------------------------------------------
# reference preparation
# ---------------------------------------------------------------------------
def _crop_clean(im: Image.Image, box, mirror=False, out_w=512):
    """Crop a figure from the white-background three-view and normalise it onto
    a square white canvas (IPAdapter-friendly)."""
    c = im.crop(box).convert("RGB")
    if mirror:
        c = c.transpose(Image.FLIP_LEFT_RIGHT)
    # keep some breathing room
    c.thumbnail((out_w - 40, out_w - 40), Image.LANCZOS)
    canvas = Image.new("RGB", (out_w, out_w), (255, 255, 255))
    canvas.paste(c, ((out_w - c.width) // 2, (out_w - c.height) // 2))
    return canvas


def prepare_refs(force=False):
    os.makedirs(WORK, exist_ok=True)
    tv = Image.open(REF_THREEVIEW).convert("RGB")
    # figure bboxes measured from the reference (960x536):
    #   front x59..343, side x369..609, back x626..893, y 74..453
    front = _crop_clean(tv, (49, 64, 353, 463))
    side = _crop_clean(tv, (359, 76, 619, 463), mirror=True)   # face right
    pix = Image.open(REF_PIXEL).convert("RGB")
    # the reconstructed art is 470x610 (10x of 47x61): pad to a square
    pw = max(pix.size) + 40
    pc = Image.new("RGB", (pw, pw), (250, 249, 247))
    pc.paste(pix, ((pw - pix.width) // 2, (pw - pix.height) // 2))
    pix_sq = pc.resize((512, 512), Image.LANCZOS)

    outs = {
        "v18_ref_front.png": front,
        "v18_ref_side.png": side,
        "v18_ref_pixel.png": pix_sq,
    }
    made = {}
    for name, img in outs.items():
        local = os.path.join(WORK, name)
        if force or not os.path.isfile(local):
            img.save(local)
        dst = os.path.join(COMFY_INPUT, name)
        if force or not os.path.isfile(dst):
            os.makedirs(COMFY_INPUT, exist_ok=True)
            img.save(dst)
        made[name] = dst
    print("refs ready:", ", ".join(made))
    return made


def copy_input(name):
    """Make sure a generated working image is visible to ComfyUI's LoadImage."""
    src = os.path.join(WORK, name)
    dst = os.path.join(COMFY_INPUT, name)
    if not os.path.isfile(src):
        raise SystemExit("missing working image: " + src)
    os.makedirs(COMFY_INPUT, exist_ok=True)
    if (not os.path.isfile(dst) or
            os.path.getmtime(src) > os.path.getmtime(dst) or
            os.path.getsize(src) != os.path.getsize(dst)):
        shutil.copyfile(src, dst)
    return dst


# ---------------------------------------------------------------------------
# workflow builders
# ---------------------------------------------------------------------------
def common_nodes(seed, w, h, ckpt=CKPT):
    """Checkpoint + text encoders + latent (shared by every job)."""
    return {
        "1": {"class_type": "CheckpointLoaderSimple",
              "inputs": {"ckpt_name": ckpt}},
        "2": {"class_type": "CLIPTextEncode",
              "inputs": {"text": POS_PREFIX, "clip": ["1", 1]}},
        "3": {"class_type": "CLIPTextEncode",
              "inputs": {"text": NEG, "clip": ["1", 1]}},
        "4": {"class_type": "EmptyLatentImage",
              "inputs": {"width": w, "height": h, "batch_size": 1}},
    }


def add_ipadapter(wf, model_ref, image_name, weight, weight_type, tag,
                  end_at=1.0, clip_vision=(True,)):
    """Append a chained IPAdapterAdvanced block, return the new MODEL ref."""
    ip = tag + "_ip"
    cv = tag + "_cv"
    ld = tag + "_img"
    ia = tag + "_node"
    wf[ld] = {"class_type": "LoadImage", "inputs": {"image": image_name}}
    wf[ip] = {"class_type": "IPAdapterModelLoader",
              "inputs": {"ipadapter_file": IPADAPTER}}
    wf[cv] = {"class_type": "CLIPVisionLoader",
              "inputs": {"clip_name": CLIP_VISION}}
    wf[ia] = {"class_type": "IPAdapterAdvanced",
              "inputs": {
                  "model": model_ref, "ipadapter": [ip, 0],
                  "image": [ld, 0], "weight": weight,
                  "weight_type": weight_type,
                  "combine_embeds": "concat",
                  "start_at": 0.0, "end_at": end_at,
                  "embeds_scaling": "V only",
                  "clip_vision": [cv, 0]}}
    return [ia, 0]


def apply_controlnet(wf, pos_ref, neg_ref, pose_image, strength, cn_name=CN_UNION,
                     cn_type="openpose"):
    wf["cn_load"] = {"class_type": "ControlNetLoader",
                     "inputs": {"control_net_name": cn_name}}
    wf["cn_type"] = {"class_type": "SetUnionControlNetType",
                     "inputs": {"control_net": ["cn_load", 0], "type": cn_type}}
    wf["cn_img"] = {"class_type": "LoadImage",
                    "inputs": {"image": pose_image}}
    wf["cn_apply"] = {"class_type": "ControlNetApplyAdvanced",
                      "inputs": {"positive": pos_ref, "negative": neg_ref,
                                 "control_net": ["cn_type", 0],
                                 "image": ["cn_img", 0],
                                 "strength": strength,
                                 "start_percent": 0.0,
                                 "end_percent": 1.0}}
    return ["cn_apply", 0], ["cn_apply", 1]


def add_sampler(wf, model_ref, pos_ref, neg_ref):
    wf["5"] = {"class_type": "KSampler",
               "inputs": {"seed": 0, "steps": 30, "cfg": 5.5,
                          "sampler_name": "euler_ancestral",
                          "scheduler": "normal", "denoise": 1.0,
                          "model": model_ref, "positive": pos_ref,
                          "negative": neg_ref, "latent_image": ["4", 0]}}
    wf["6"] = {"class_type": "VAEDecode",
               "inputs": {"samples": ["5", 0], "vae": ["1", 2]}}
    return ["6", 0]


def build_run_sheet(seed=180180, strength=0.72, style_w=0.0, char_w=0.85,
                    side_ref="v18_ref_side.png", grid=(1024, 1024), steps=26,
                    style="anime", prefix_tag="run_sheet"):
    """8-frame run cycle sprite sheet (4x2 portrait OpenPose grid, one sample)."""
    w, h = grid
    wf = common_nodes(seed, w, h)
    pos_prefix = PIXEL_PREFIX if style == "pixel" else POS_PREFIX
    neg_text = NEG_PIXEL if style == "pixel" else NEG
    wf["2"]["inputs"]["text"] = (
        pos_prefix +
        ", 8 frames in a 4 by 2 grid, each frame a different running pose, "
        "identical character in every frame, same size, same shoes, "
        "full body visible from head to feet, feet on the ground")
    wf["3"]["inputs"]["text"] = neg_text
    wf["5"] = {"class_type": "KSampler",
               "inputs": {"seed": seed, "steps": steps, "cfg": 5.5,
                          "sampler_name": "euler_ancestral",
                          "scheduler": "normal", "denoise": 1.0,
                          "model": ["1", 0], "positive": ["2", 0],
                          "negative": ["3", 0], "latent_image": ["4", 0]}}
    wf["6"] = {"class_type": "VAEDecode",
               "inputs": {"samples": ["5", 0], "vae": ["1", 2]}}
    img = ["6", 0]
    model = ["1", 0]
    # optional extra style adapter (pixel palette/line work); off by default on
    # the 8 GB GPU to keep SDXL + ControlNet within VRAM
    if style_w > 0.0:
        model = add_ipadapter(wf, model, "v18_ref_pixel.png", style_w,
                              "style transfer", "ipa_style", end_at=0.85)
    model = add_ipadapter(wf, model, side_ref, char_w, "linear", "ipa_char")
    pos, neg = apply_controlnet(wf, ["2", 0], ["3", 0], "v18_pose_run_8f.png",
                                strength)
    # rewire sampler to the adapted model + controlnet conditioning
    wf["5"]["inputs"]["model"] = model
    wf["5"]["inputs"]["positive"] = pos
    wf["5"]["inputs"]["negative"] = neg
    wf["7"] = {"class_type": "SaveImage",
               "inputs": {"filename_prefix": "v18/run_sheet_%d" % seed,
                          "images": img}}
    return wf


def build_single(seed, prompt, pose_image=None, strength=0.7, w=768, h=768, name="single"):
    """One-off pose (fallen/asleep, front idle) with the same character refs."""
    wf = common_nodes(seed, w, h)
    wf["2"]["inputs"]["text"] = prompt
    model = ["1", 0]
    model = add_ipadapter(wf, model, "v18_ref_pixel.png", 0.5,
                          "style transfer", "ipa_style", end_at=0.85)
    model = add_ipadapter(wf, model, "v18_ref_front.png", 0.8, "linear", "ipa_char")
    pos, neg = ["2", 0], ["3", 0]
    if pose_image:
        pos, neg = apply_controlnet(wf, pos, neg, pose_image, strength)
    img = add_sampler(wf, model, pos, neg)
    wf["7"] = {"class_type": "SaveImage",
               "inputs": {"filename_prefix": "v18/%s_%d" % (name, seed),
                          "images": img}}
    return wf


# ---------------------------------------------------------------------------
# jobs
# ---------------------------------------------------------------------------
FALLEN_PROMPT = (
    "pixel art, 16-bit, chibi, 1girl, solo, lying on the ground, asleep, "
    "fallen down, closed eyes, zzz, long blue hair, blue gradient hair, ahoge, "
    "white frilled maid headdress, whale ear fins, navy blue maid dress, "
    "white apron, whale print, side view, facing right, flat color, "
    "limited palette, dark outline, solid green background, simple background, "
    "masterpiece, best quality"
)
IDLE_PROMPT = (
    "pixel art, 16-bit, chibi, 1girl, solo, standing, idle, front view, "
    "long blue hair, blue gradient hair, ahoge, white frilled maid headdress, "
    "lace trim, whale ear fins, big blue eyes, blush, navy blue maid dress, "
    "white apron, whale print, maid, looking at viewer, flat color, "
    "limited palette, dark outline, solid green background, simple background, "
    "masterpiece, best quality"
)


def run_job(job, seed, style="anime"):
    prepare_refs()
    if job == "run_sheet":
        copy_input("v18_pose_run_8f.png")
        wf = build_run_sheet(seed=seed, style=style)
        name = ("run_sheet_pixel_%d" % seed) if style == "pixel" \
            else ("run_sheet_%d" % seed)
    elif job == "fallen":
        wf = build_single(seed, FALLEN_PROMPT, name="fallen")
        name = "fallen_%d" % seed
    elif job == "idle":
        wf = build_single(seed, IDLE_PROMPT, name="idle")
        name = "idle_%d" % seed
    else:
        raise SystemExit("unknown job " + job)
    # KSampler seed lives in node 5
    wf["5"]["inputs"]["seed"] = seed
    save_workflow(name, wf)
    t0 = time.time()
    print("[%s] submitting (seed=%d) ..." % (job, seed))
    pid = submit(wf)
    print("[%s] prompt_id=%s" % (job, pid))
    outs = wait(pid, job)
    files = download(outs, name)
    print("[%s] done in %.1fs -> %s" % (job, time.time() - t0, files))
    return files


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--job", default="run_sheet",
                    choices=["run_sheet", "fallen", "idle", "all", "refs"])
    ap.add_argument("--seed", type=int, default=180180)
    ap.add_argument("--style", default="anime", choices=["anime", "pixel"],
                    help="anime = regular painterly prompt (v1.8 default); "
                         "pixel = flat 16-bit pixel-art prompt (optional A/B)")
    args = ap.parse_args()
    for d in (ASSETS, RAW, WORK, WF):
        os.makedirs(d, exist_ok=True)
    if args.job == "refs":
        prepare_refs(force=True)
        return
    jobs = ["run_sheet", "fallen", "idle"] if args.job == "all" else [args.job]
    for i, job in enumerate(jobs):
        run_job(job, args.seed + i * 7, style=args.style)


if __name__ == "__main__":
    main()

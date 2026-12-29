#!/usr/bin/env python3
"""Emulator test harness for BookShelf 3DS (Azahar + RPC)  —  owner: QA.

A single Python process must own the emulator lifetime: it launches Azahar,
waits for the RPC server, drives the app with synthetic input, captures
screenshots/perf, collects logs, and always kills the emulator on the way out
(including on exceptions).  See docs/ARCHITECTURE.md for project layout.

Quick start (import)::

    from harness import EmulatorHarness
    with EmulatorHarness(rom_path=r".\\bookshelf.3dsx") as h:
        h.shot("shelf")
        h.tap(("A",))
        h.wait_frames(1.0)
        h.shot("reader")

CLI (simple scenario)::

    python tests/harness.py --rom .\\_smoke\\build\\smoke.3dsx \\
        --shots .\\tests\\shots\\cli-demo [--script script.json]

script.json format::

    {"actions": [
        {"do": "wait", "seconds": 2.0},
        {"do": "shot", "name": "boot"},
        {"do": "tap", "buttons": ["A"], "hold": 0.14, "settle": 0.45, "repeat": 1},
        {"do": "tap_touch", "x": 160, "y": 120},
        {"do": "perf"},
        {"do": "note", "text": "checkpoint"}
    ]}

Every run creates a directory with full/top/bottom PNGs + metadata.json:
  * rom path + sha256
  * emulator log tail
  * perf samples (system/game fps, emulation speed)
  * screenshots list with non-blank pixel statistics
  * app log copy (sdmc:/3ds/Reader/debug.log) and anomaly scan
  * event timeline + result / error
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import traceback
from datetime import datetime
from pathlib import Path

try:
    import numpy as np
    from PIL import Image
except Exception as exc:  # pragma: no cover - environment problem
    print(f"[harness] FATAL: numpy/PIL required: {exc}", file=sys.stderr)
    raise

# ---------------------------------------------------------------------------
# Fixed environment facts (see docs/ARCHITECTURE.md)
# ---------------------------------------------------------------------------
ROOT = Path(__file__).resolve().parent.parent
EMU_DIR = ROOT / "emulator" / "azahar"
EMU_EXE = EMU_DIR / "azahar.exe"
EMU_USER = EMU_DIR / "user"
SDMC = EMU_USER / "sdmc"
AZAHAR_LOG = EMU_USER / "log" / "azahar_log.txt"
QT_CONFIG = EMU_USER / "config" / "qt-config.ini"
APP_LOG = SDMC / "3ds" / "Reader" / "debug.log"
RPC_SCRIPT_DIR = EMU_DIR / "scripting"
SHOTS_ROOT = ROOT / "tests" / "shots"
RPC_PORT = 45987

# Azahar screenshots are 400x480: top screen 400x240 on top, bottom screen
# 320x240 letterboxed at x=40..360 on the lower half.
FULL_SIZE = (400, 480)
TOP_BOX = (0, 0, 400, 240)
BOTTOM_BOX = (40, 240, 360, 480)

DEFAULT_TIMEOUT = 90.0
BUTTON_NAMES = ("A", "B", "X", "Y", "L", "R", "SELECT", "START",
                "UP", "DOWN", "LEFT", "RIGHT", "ZL", "ZR")

APP_LOG_ANOMALY_PATTERNS = re.compile(
    r"\b(error|panic|fatal|assert|abort|exception|crash)\b", re.IGNORECASE)
EMU_LOG_ANOMALY_PATTERNS = re.compile(
    r"(error|panic|fatal|crash|assert)", re.IGNORECASE)

# ---------------------------------------------------------------------------
# RPC client (from the private emulator copy, so it matches its Azahar build)
# ---------------------------------------------------------------------------
if str(RPC_SCRIPT_DIR) not in sys.path:
    sys.path.insert(0, str(RPC_SCRIPT_DIR))
try:
    from AzaharRPC import AzaharRPC, BUTTONS as RPC_BUTTONS  # noqa: E402
except Exception as exc:  # pragma: no cover
    raise SystemExit(
        f"[harness] FATAL: cannot import AzaharRPC from {RPC_SCRIPT_DIR}: {exc}")


class EmulatorError(RuntimeError):
    """Base class for harness failures."""


class EmulatorCrash(EmulatorError):
    """The Azahar process exited unexpectedly."""


class RpcNotReady(EmulatorError):
    """RPC never became available / the title never booted."""


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------
def _utf8_stdout() -> None:
    for stream in (sys.stdout, sys.stderr):
        try:
            stream.reconfigure(encoding="utf-8", errors="replace")
        except Exception:
            pass


def sha256_file(path: Path, chunk: int = 1 << 20) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(chunk)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def azahar_pids() -> list[int]:
    """PIDs of any running Azahar process (tasklist; named pipes are unreliable)."""
    try:
        out = subprocess.run(
            ["tasklist", "/FI", "IMAGENAME eq azahar.exe", "/FO", "CSV", "/NH"],
            capture_output=True, text=True, timeout=20,
            encoding="utf-8", errors="replace")
    except Exception:
        return []
    pids: list[int] = []
    for line in out.stdout.splitlines():
        line = line.strip()
        if not line.lower().startswith('"azahar.exe"'):
            continue
        parts = [p.strip('"') for p in line.split('","')]
        if len(parts) >= 2:
            try:
                pids.append(int(parts[1]))
            except ValueError:
                pass
    return pids


def rpc_alive(timeout: float = 0.6) -> bool:
    """True if some Azahar RPC server currently answers on the RPC port."""
    try:
        probe = AzaharRPC(timeout=timeout, retries=0)
        probe.process_list()
        return True
    except Exception:
        return False


def image_stats(img: "Image.Image") -> dict:
    """Pixel statistics used for the non-blank assertion and visual checks."""
    rgb = np.asarray(img.convert("RGB"))
    gray = np.asarray(img.convert("L"), dtype=np.float64)
    packed = (rgb[..., 0].astype(np.uint32) << 16) | \
             (rgb[..., 1].astype(np.uint32) << 8) | \
             rgb[..., 2].astype(np.uint32)
    chroma = (rgb.max(axis=2).astype(np.int16) - rgb.min(axis=2).astype(np.int16))
    return {
        "width": int(img.width),
        "height": int(img.height),
        "mean": round(float(gray.mean()), 2),
        "std": round(float(gray.std()), 2),
        "min": int(gray.min()),
        "max": int(gray.max()),
        "gray_levels": int(np.unique(gray.astype(np.uint8)).size),
        "unique_colors": int(np.unique(packed).size),
        "nonblack_fraction": round(float((gray > 8).mean()), 4),
        # colorful pixels => illustration/cover pages vs black-on-white text pages
        "chroma_fraction": round(float((chroma > 24).mean()), 4),
    }


def is_blank(stats: dict, min_std: float = 3.0) -> bool:
    """A screenshot is 'blank' when it has almost no luminance variation."""
    return (stats.get("std", 0.0) < min_std or
            (stats.get("gray_levels", 1) <= 2 and stats.get("std", 0.0) < min_std))


def gray_of(img: "Image.Image") -> np.ndarray:
    return np.asarray(img.convert("L"), dtype=np.int16)


# ---------------------------------------------------------------------------
# Harness
# ---------------------------------------------------------------------------
class EmulatorHarness:
    """Launch an Azahar instance, drive the RPC server, capture evidence."""

    def __init__(self, rom_path: str | Path | None = None,
                 shots_dir: str | Path | None = None,
                 run_name: str | None = None,
                 timeout: float = DEFAULT_TIMEOUT,
                 min_std: float = 3.0,
                 boot_settle: float = 2.5):
        self.rom_path: Path | None = Path(rom_path).resolve() if rom_path else None
        self.timeout = float(timeout)
        self.min_std = float(min_std)
        self.boot_settle = float(boot_settle)
        self.run_name = run_name
        self._explicit_shots_dir = Path(shots_dir).resolve() if shots_dir else None

        self.proc: subprocess.Popen | None = None
        self.client: AzaharRPC | None = None
        self.run_dir: Path | None = None
        self.metadata: dict = {}
        self.events: list[dict] = []
        self.shots: list[dict] = []
        self.perf_samples: list[dict] = []
        self.results: list[dict] = []  # flow-level checks (name, ok, detail)
        self.t0 = 0.0
        self.started = False
        self.finished = False
        self.error: str | None = None
        self._log_fh = None
        self._app_log_offset = 0
        self._shot_index = 0
        self._prev_top_gray: np.ndarray | None = None
        self._rpc_prober: AzaharRPC | None = None
        self._cleanup_qt_checked = False

    # -- lifecycle ----------------------------------------------------------
    def __enter__(self) -> "EmulatorHarness":
        self.start()
        return self

    def __exit__(self, exc_type, exc, tb) -> bool:
        if exc is not None and self.error is None:
            self.error = f"{exc_type.__name__}: {exc}"
        self.stop()
        return False  # never swallow exceptions

    # -- logging / run dir --------------------------------------------------
    def _make_run_dir(self) -> Path:
        if self._explicit_shots_dir is not None:
            run_dir = self._explicit_shots_dir
            run_dir.mkdir(parents=True, exist_ok=True)
            # Reusing an explicit dir => clear artifacts from the previous run so
            # the report never mixes stale screenshots with fresh ones.
            for pattern in ("*.png", "metadata.json", "harness.log",
                            "app_debug.log", "azahar_log_tail.txt"):
                for p in run_dir.glob(pattern):
                    try:
                        p.unlink()
                    except OSError:
                        pass
        else:
            stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
            stem = (self.rom_path.stem if self.rom_path else "rom")
            stem = re.sub(r"[^A-Za-z0-9._-]+", "_", stem) or "rom"
            name = self.run_name or f"{stamp}-{stem}"
            run_dir = SHOTS_ROOT / name
            suffix = 1
            while run_dir.exists():
                suffix += 1
                run_dir = SHOTS_ROOT / f"{name}-{suffix}"
            run_dir.mkdir(parents=True, exist_ok=True)
        self.run_dir = run_dir
        self._log_fh = open(run_dir / "harness.log", "a", encoding="utf-8")
        return run_dir

    def log(self, msg: str, kind: str = "info") -> None:
        rel = round(time.time() - self.t0, 2) if self.t0 else 0.0
        entry = {"t": rel, "event": kind, "msg": msg}
        self.events.append(entry)
        line = f"[{rel:8.2f}s] {kind.upper():5s} {msg}"
        print(line, flush=True)
        if self._log_fh:
            try:
                self._log_fh.write(line + "\n")
                self._log_fh.flush()
            except Exception:
                pass

    def _record_result(self, name: str, ok: bool, detail: str = "") -> dict:
        r = {"name": name, "ok": bool(ok), "detail": detail,
             "t": round(time.time() - self.t0, 2)}
        self.results.append(r)
        self.log(f"{'PASS' if ok else 'FAIL'} {name} {detail}".rstrip())
        return r

    # -- Qt config freebies -------------------------------------------------
    def ensure_rpc_config(self) -> dict:
        """Make sure the copied emulator's qt-config.ini keeps the RPC server on."""
        info = {"config": str(QT_CONFIG), "changed": False, "enabled": None}
        try:
            if not QT_CONFIG.exists():
                info["error"] = "qt-config.ini missing"
                return info
            text = QT_CONFIG.read_text(encoding="utf-8", errors="surrogateescape")
            lines = text.splitlines()
            out: list[str] = []
            in_debug = False
            seen_default = seen_enabled = False
            for line in lines:
                stripped = line.strip()
                if stripped.startswith("[") and stripped.endswith("]"):
                    in_debug = stripped == "[Debugging]"
                if in_debug and stripped.startswith("enable_rpc_server\\default="):
                    seen_default = True
                    if stripped != "enable_rpc_server\\default=false":
                        line = "enable_rpc_server\\default=false"
                        info["changed"] = True
                elif in_debug and stripped.startswith("enable_rpc_server="):
                    seen_enabled = True
                    if stripped != "enable_rpc_server=true":
                        line = "enable_rpc_server=true"
                        info["changed"] = True
                out.append(line)
            if not seen_enabled or not seen_default:
                idx = next((i for i, l in enumerate(out)
                            if l.strip() == "[Debugging]"), None)
                if idx is None:
                    out += ["[Debugging]"]
                    idx = len(out) - 1
                insert = []
                if not seen_default:
                    insert.append("enable_rpc_server\\default=false")
                if not seen_enabled:
                    insert.append("enable_rpc_server=true")
                out[idx + 1:idx + 1] = insert
                info["changed"] = True
            if info["changed"]:
                QT_CONFIG.write_text("\n".join(out) + "\n", encoding="utf-8",
                                     errors="surrogateescape")
                self.log(f"patched qt-config.ini (enable_rpc_server=true)")
            info["enabled"] = any(l.strip() == "enable_rpc_server=true" for l in out)
            self._cleanup_qt_checked = True
        except Exception as exc:  # pragma: no cover - defensive
            info["error"] = str(exc)
            self.log(f"WARN could not verify RPC config: {exc}", "warn")
        return info

    def _app_log_size(self) -> int:
        try:
            return APP_LOG.stat().st_size if APP_LOG.exists() else 0
        except OSError:
            return 0

    # -- launch -------------------------------------------------------------
    def ensure_idle(self, timeout: float = 180.0) -> None:
        """Wait until no other Azahar instance owns the RPC port / user dir."""
        if self.proc is not None and self.proc.poll() is None:
            return
        deadline = time.time() + timeout
        warned = False
        while True:
            pids = azahar_pids()
            alive = rpc_alive(0.5)
            if not pids and not alive:
                return
            if not warned:
                self.log(f"waiting for exclusive emulator access "
                         f"(other azahar pids={pids}, rpc_alive={alive}, "
                         f"limit {timeout:.0f}s)", "warn")
                warned = True
            if time.time() > deadline:
                raise EmulatorError(
                    f"another Azahar instance is still running "
                    f"(pids={pids}, rpc_alive={alive}); refusing to start a "
                    f"second instance on the same RPC port")
            time.sleep(4.0)

    def start(self, rom_path: str | Path | None = None,
              timeout: float | None = None) -> dict:
        if self.started:
            raise EmulatorError("harness already started")
        if rom_path is not None:
            self.rom_path = Path(rom_path).resolve()
        if self.rom_path is None:
            raise EmulatorError("no rom path given")
        if not self.rom_path.exists():
            raise FileNotFoundError(f"rom not found: {self.rom_path}")
        if not EMU_EXE.exists():
            raise FileNotFoundError(f"emulator not found: {EMU_EXE}")

        self.t0 = time.time()
        self._make_run_dir()
        self.log(f"run dir: {self.run_dir}")
        self.log(f"rom: {self.rom_path} ({self.rom_path.stat().st_size} bytes)")

        self.ensure_rpc_config()
        self.ensure_idle(timeout=max(30.0, timeout or self.timeout))

        self.metadata = {
            "run_dir": str(self.run_dir),
            "started_at": datetime.now().isoformat(timespec="seconds"),
            "rom": {
                "path": str(self.rom_path),
                "size": self.rom_path.stat().st_size,
                "sha256": sha256_file(self.rom_path),
            },
            "emulator": {
                "exe": str(EMU_EXE),
                "user_dir": str(EMU_USER),
                "sdmc": str(SDMC),
                "rpc_port": RPC_PORT,
            },
            "events": self.events,
            "shots": self.shots,
            "perf_samples": self.perf_samples,
            "results": self.results,
            "app_log": {"path": str(APP_LOG), "text": "", "anomalies": []},
            "emulator_log_tail": "",
            "result": "running",
            "error": None,
        }
        self._app_log_offset = self._app_log_size()
        self._write_metadata()

        cmd = [str(EMU_EXE), "-w", str(self.rom_path)]
        self.log("launch: " + " ".join(f'"{c}"' if " " in c else c for c in cmd))
        self.proc = subprocess.Popen(
            cmd, cwd=str(EMU_DIR),
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        self.started = True
        try:
            procs = self.wait_ready(timeout or self.timeout)
            self.metadata["boot_processes"] = procs
            self._record_result("emulator_boot", True,
                                f"pid={self.proc.pid}, rpc ready in "
                                f"{time.time() - self.t0:.1f}s, "
                                f"procs={[p['name'] for p in procs]}")
            # let the first real frames render before any screenshot
            self.wait_frames(self.boot_settle)
        except Exception:
            self._snapshot_logs()
            self.stop()
            raise
        return self.metadata

    def wait_ready(self, timeout: float = DEFAULT_TIMEOUT) -> list[dict]:
        """Poll the RPC server until the booted title shows up as a process."""
        deadline = time.time() + timeout
        self._rpc_prober = AzaharRPC(timeout=1.0, retries=0)
        last_procs: dict = {}
        last_err: str | None = None
        while time.time() < deadline:
            self._check_alive()
            try:
                procs = self._rpc_prober.process_list()
                if procs:
                    last_procs = procs
                    self.client = AzaharRPC(timeout=6.0, retries=3)
                    # verify through the long-timeout client (retries hide jitter)
                    if self.client.process_list():
                        return [{"pid": pid, "title_id": f"{tid:016x}",
                                 "name": name}
                                for pid, (tid, name) in last_procs.items()]
                else:
                    last_err = "rpc up, no processes yet"
            except TimeoutError:
                last_err = "rpc timeout"
            except Exception as exc:
                last_err = f"{type(exc).__name__}: {exc}"
            time.sleep(0.75)
        raise RpcNotReady(
            f"RPC/title not ready within {timeout:.0f}s "
            f"(last: {last_err}, proc_alive={self.proc_alive()})")

    def proc_alive(self) -> bool:
        return self.proc is not None and self.proc.poll() is None

    def _check_alive(self) -> None:
        if self.proc is not None and self.proc.poll() is not None:
            tail = self.log_tail(40)
            raise EmulatorCrash(
                f"Azahar exited with code {self.proc.returncode}. "
                f"Emulator log tail:\n{tail}")

    # -- RPC primitives -----------------------------------------------------
    def _client(self) -> AzaharRPC:
        if self.client is None:
            raise EmulatorError("RPC client not ready")
        return self.client

    def wait_frames(self, seconds: float = 1.0) -> None:
        """Wait `seconds` while the emulator renders; detects early crashes."""
        end = time.time() + max(0.0, seconds)
        while time.time() < end:
            self._check_alive()
            time.sleep(min(0.1, end - time.time()))

    def tap(self, buttons: tuple[str, ...] | list[str] | str = ("A",),
            hold: float = 0.14, settle: float = 0.45,
            repeat: int = 1, gap: float = 0.15) -> None:
        """Press+release button(s); proven timing: hold 0.14s, settle 0.45s."""
        if isinstance(buttons, str):
            buttons = (buttons,)
        names = tuple(b.upper() for b in buttons)
        for b in names:
            if b not in RPC_BUTTONS:
                raise EmulatorError(f"unknown button {b!r}")
        c = self._client()
        self.log(f"tap {names} x{repeat} hold={hold}s settle={settle}s", "input")
        for i in range(max(1, repeat)):
            self._check_alive()
            c.set_input(buttons=names)
            time.sleep(hold)
            c.set_input()
            time.sleep(settle if i == repeat - 1 else gap)
        self._check_alive()

    def tap_touch(self, x: int, y: int, hold: float = 0.14,
                  settle: float = 0.5) -> None:
        """Touch the bottom screen at (x, y) in 320x240 coordinates."""
        c = self._client()
        self.log(f"tap_touch ({x},{y}) hold={hold}s settle={settle}s", "input")
        self._check_alive()
        c.set_input(touch=(int(x), int(y)))
        time.sleep(hold)
        c.set_input()
        time.sleep(settle)
        self._check_alive()

    def press(self, buttons: tuple[str, ...] | str,
              settle: float = 0.4) -> None:
        """Set (hold) input without releasing; call release() to clear."""
        names = (buttons,) if isinstance(buttons, str) else tuple(buttons)
        self._client().set_input(buttons=tuple(b.upper() for b in names))
        time.sleep(settle)

    def release(self) -> None:
        self._client().set_input()

    def perf(self) -> dict | None:
        """Read emulator perf stats; always recorded for the report."""
        try:
            stats = self._client().perf_stats()
        except Exception as exc:
            self.log(f"WARN perf_stats failed: {exc}", "warn")
            return None
        if stats is None:
            return None
        sample = {
            "t": round(time.time() - self.t0, 2),
            "system_fps": round(float(stats.get("system_fps", 0.0)), 2),
            "game_fps": round(float(stats.get("game_fps", 0.0)), 2),
            "emulation_speed": round(float(stats.get("emulation_speed", 0.0)), 2),
            "time_gpu": round(float(stats.get("time_gpu", 0.0)), 2),
            "time_vblank_interval": round(float(stats.get("time_vblank_interval", 0.0)), 2),
        }
        self.perf_samples.append(sample)
        self.log(f"perf game_fps={sample['game_fps']} "
                 f"system_fps={sample['system_fps']} "
                 f"speed={sample['emulation_speed']}")
        return sample

    # -- screenshots --------------------------------------------------------
    def _grab_image(self, attempts: int = 3) -> "Image.Image":
        """Grab a 400x480 emulator screenshot through RPC."""
        last_exc: Exception | None = None
        for attempt in range(attempts):
            self._check_alive()
            try:
                raw = self._client().screenshot_raw()
                if raw is None:
                    raise EmulatorError("screenshot_raw returned None")
                width, height, data = raw
                if data[:8] == b"\x89PNG\r\n\x1a\n":
                    img = Image.open(__import__("io").BytesIO(data)).convert("RGB")
                elif len(data) == width * height * 3:
                    img = Image.frombytes("RGB", (width, height), data)
                else:
                    raise EmulatorError(
                        f"unexpected screenshot payload: {width}x{height}, "
                        f"{len(data)} bytes")
                if (img.width, img.height) != FULL_SIZE:
                    self.log(f"WARN screenshot size {img.size} != {FULL_SIZE}", "warn")
                return img
            except Exception as exc:
                last_exc = exc
                time.sleep(0.4 * (attempt + 1))
        # Fallback: ask the emulator to write a PNG itself
        try:
            tmp = self.run_dir / "_tmp_shot.png"
            if self._client().save_screenshot(str(tmp)):
                img = Image.open(tmp).convert("RGB")
                try:
                    tmp.unlink()
                except OSError:
                    pass
                return img
        except Exception as exc:
            last_exc = exc
        raise EmulatorError(f"screenshot failed after {attempts} attempts: {last_exc}")

    @staticmethod
    def _crop_full(img: "Image.Image") -> tuple["Image.Image", "Image.Image"]:
        w, h = img.size
        if (w, h) == FULL_SIZE:
            top = img.crop(TOP_BOX)
            bottom = img.crop(BOTTOM_BOX)
        else:  # defensive: scale boxes proportionally
            sx, sy = w / FULL_SIZE[0], h / FULL_SIZE[1]
            top = img.crop((int(TOP_BOX[0] * sx), int(TOP_BOX[1] * sy),
                            int(TOP_BOX[2] * sx), int(TOP_BOX[3] * sy)))
            bottom = img.crop((int(BOTTOM_BOX[0] * sx), int(BOTTOM_BOX[1] * sy),
                               int(BOTTOM_BOX[2] * sx), int(BOTTOM_BOX[3] * sy)))
        return top, bottom

    def shot(self, name: str = "shot", settle: float = 0.12) -> dict:
        """Capture full/top/bottom PNGs + pixel stats + perf into the run dir."""
        if settle:
            self.wait_frames(settle)
        img = self._grab_image()
        top, bottom = self._crop_full(img)
        self._shot_index += 1
        safe = re.sub(r"[^A-Za-z0-9._-]+", "_", name).strip("_") or "shot"
        prefix = f"{self._shot_index:02d}-{safe}"
        paths = {
            "full": str(self.run_dir / f"{prefix}_full.png"),
            "top": str(self.run_dir / f"{prefix}_top.png"),
            "bottom": str(self.run_dir / f"{prefix}_bottom.png"),
        }
        img.save(paths["full"])
        top.save(paths["top"])
        bottom.save(paths["bottom"])

        stats = image_stats(top)
        stats_bottom = image_stats(bottom)
        diff = None
        gray = gray_of(top)
        if self._prev_top_gray is not None and self._prev_top_gray.shape == gray.shape:
            diff = round(float(np.abs(gray - self._prev_top_gray).mean()), 3)
        self._prev_top_gray = gray
        blank = is_blank(stats, self.min_std)
        record = {
            "index": self._shot_index,
            "name": name,
            "t": round(time.time() - self.t0, 2),
            "files": paths,
            "stats": stats,
            "stats_bottom": stats_bottom,
            "blank": blank,
            "top_diff_vs_prev": diff,
            "perf": self.perf(),
        }
        self.shots.append(record)
        self.log(f"shot #{self._shot_index} '{name}' std={stats['std']} "
                 f"colors={stats['unique_colors']} "
                 f"{'BLANK!' if blank else 'ok'} -> {paths['top']}")
        self._write_metadata()
        return record

    def assert_nonblank(self, shot: dict, min_std: float | None = None) -> None:
        """Raise unless the shot's top screen has visible content."""
        min_std = self.min_std if min_std is None else min_std
        if is_blank(shot["stats"], min_std):
            raise EmulatorError(
                f"screenshot '{shot['name']}' is blank "
                f"(std={shot['stats']['std']}, levels="
                f"{shot['stats']['gray_levels']}): {shot['files']['top']}")

    def wait_until_rendered(self, timeout: float = 20.0,
                            min_std: float | None = None,
                            poll: float = 0.4) -> dict:
        """Poll screenshots until the top screen is non-blank (first frames are black).

        Returns the last top-screen stats; does not save screenshots.
        """
        min_std = self.min_std if min_std is None else min_std
        deadline = time.time() + timeout
        last_stats: dict = {}
        while True:
            self._check_alive()
            try:
                img = self._grab_image(attempts=1)
                top, _ = self._crop_full(img)
                last_stats = image_stats(top)
            except EmulatorError as exc:
                self.log(f"WARN wait_until_rendered grab failed: {exc}", "warn")
                last_stats = {}
            if last_stats and not is_blank(last_stats, min_std):
                elapsed = timeout - max(0.0, deadline - time.time())
                self.log(f"rendered after {elapsed:.1f}s "
                         f"(std={last_stats['std']})")
                return last_stats
            if time.time() > deadline:
                self.log(f"WARN screen still blank after {timeout:.1f}s "
                         f"(std={last_stats.get('std')})", "warn")
                return last_stats
            time.sleep(poll)

    def wait_until_stable(self, timeout: float = 20.0, interval: float = 0.6,
                          threshold: float = 0.6, stable_samples: int = 2) -> dict:
        """Wait until consecutive frames stop changing (e.g. shelf scan finished).

        Returns {'stable': bool, 'elapsed': float, 'last_diff': float}.
        """
        deadline = time.time() + timeout
        prev: np.ndarray | None = None
        stable = 0
        last_diff = 0.0
        t_start = time.time()
        while True:
            self._check_alive()
            try:
                img = self._grab_image(attempts=1)
                top, _ = self._crop_full(img)
                gray = gray_of(top)
            except EmulatorError as exc:
                self.log(f"WARN wait_until_stable grab failed: {exc}", "warn")
                gray = None
            if gray is not None and prev is not None and prev.shape == gray.shape:
                last_diff = float(np.abs(gray - prev).mean())
                if last_diff <= threshold:
                    stable += 1
                else:
                    stable = 0
                if stable >= stable_samples:
                    elapsed = time.time() - t_start
                    self.log(f"frame stable after {elapsed:.1f}s "
                             f"(diff={last_diff:.2f})")
                    return {"stable": True, "elapsed": round(elapsed, 2),
                            "last_diff": round(last_diff, 3)}
            prev = gray
            if time.time() > deadline:
                self.log(f"WARN frame not stable after {timeout:.1f}s "
                         f"(diff={last_diff:.2f})", "warn")
                return {"stable": False, "elapsed": round(timeout, 2),
                        "last_diff": round(last_diff, 3)}
            time.sleep(interval)

    def shot_ready(self, name: str = "shot", timeout: float = 20.0,
                   min_std: float | None = None, screenshot: bool = True) -> dict:
        """Wait for a rendered (non-blank) screen, then capture it."""
        stats = self.wait_until_rendered(timeout=timeout, min_std=min_std)
        if not screenshot:
            return {"stats": stats, "name": name}
        shot = self.shot(name, settle=0.1)
        if is_blank(shot["stats"], self.min_std if min_std is None else min_std):
            self.log(f"WARN shot_ready('{name}') still blank "
                     f"(std={shot['stats']['std']})", "warn")
        return shot

    # -- logs ---------------------------------------------------------------
    def log_tail(self, lines: int = 80) -> str:
        try:
            if not AZAHAR_LOG.exists():
                return "(no azahar log)"
            data = AZAHAR_LOG.read_text(encoding="utf-8", errors="replace")
            return "\n".join(data.splitlines()[-lines:])
        except Exception as exc:
            return f"(cannot read azahar log: {exc})"

    def app_log(self) -> str | None:
        """Reader app log written to sdmc:/3ds/Reader/debug.log (new bytes only)."""
        try:
            if not APP_LOG.exists():
                return None
            raw = APP_LOG.read_bytes()
            chunk = raw[self._app_log_offset:] if len(raw) >= self._app_log_offset \
                else raw
            return chunk.decode("utf-8", errors="replace")
        except Exception as exc:
            self.log(f"WARN cannot read app log: {exc}", "warn")
            return None

    def app_log_anomalies(self, text: str | None = None) -> list[str]:
        text = self.app_log() if text is None else text
        if not text:
            return []
        return [ln for ln in text.splitlines()
                if APP_LOG_ANOMALY_PATTERNS.search(ln)]

    # -- metadata -----------------------------------------------------------
    def _snapshot_logs(self) -> None:
        if not self.run_dir:
            return
        try:
            tail = self.log_tail(120)
            (self.run_dir / "azahar_log_tail.txt").write_text(
                tail, encoding="utf-8", errors="replace")
        except Exception:
            pass
        try:
            app = self.app_log()
            if app is not None:
                (self.run_dir / "app_debug.log").write_text(
                    app, encoding="utf-8", errors="replace")
        except Exception:
            pass

    def _write_metadata(self) -> None:
        if not self.run_dir or not self.metadata:
            return
        meta = dict(self.metadata)
        meta["events"] = self.events
        meta["shots"] = self.shots
        meta["perf_samples"] = self.perf_samples
        meta["results"] = self.results
        meta["updated_at"] = datetime.now().isoformat(timespec="seconds")
        if self.error:
            meta["error"] = self.error
        tmp = self.run_dir / "metadata.json.tmp"
        try:
            tmp.write_text(json.dumps(meta, indent=2, ensure_ascii=False),
                           encoding="utf-8")
            os.replace(tmp, self.run_dir / "metadata.json")
        except Exception:
            pass

    # -- shutdown -----------------------------------------------------------
    def stop(self, result: str | None = None) -> dict:
        """Always kill the emulator, snapshot logs, finalize metadata.json."""
        if self.finished:
            return self.metadata
        self.finished = True
        self.log("stopping emulator")
        try:
            self._snapshot_logs()
            if self.shots:
                try:
                    self.perf()
                except Exception:
                    pass
        except Exception:
            pass

        if self.proc is not None and self.proc.poll() is None:
            try:
                self.proc.terminate()
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                self.log("WARN emulator did not exit in 10s, force killing", "warn")
                try:
                    self.proc.kill()
                    self.proc.wait(timeout=10)
                except Exception:
                    pass
            except Exception as exc:
                self.log(f"WARN stop error: {exc}", "warn")
        self.proc = None
        # Give the RPC server a moment to release the UDP port / user dir.
        time.sleep(1.0)
        try:
            self.ensure_rpc_config()
        except Exception:
            pass

        app_text = self.app_log()
        anomalies = self.app_log_anomalies(app_text) if app_text else []
        if app_text is not None:
            try:
                (self.run_dir / "app_debug.log").write_text(
                    app_text, encoding="utf-8", errors="replace")
            except Exception:
                pass
        if self.metadata:
            self.metadata["finished_at"] = datetime.now().isoformat(timespec="seconds")
            self.metadata["duration_s"] = round(time.time() - self.t0, 2)
            self.metadata["result"] = result or (
                "error" if self.error else "completed")
            self.metadata["error"] = self.error
            self.metadata["emulator_log_tail"] = self.log_tail(120)
            self.metadata["emulator_log_anomalies"] = [
                ln for ln in self.metadata["emulator_log_tail"].splitlines()
                if EMU_LOG_ANOMALY_PATTERNS.search(ln)]
            self.metadata["app_log"] = {
                "path": str(APP_LOG),
                "text_tail": (app_text or "")[-4000:],
                "anomalies": anomalies,
            }
            self.metadata["shots_count"] = len(self.shots)
            self.metadata["blank_shots"] = [
                s["name"] for s in self.shots if s.get("blank")]
            self._write_metadata()
        self.log(f"stopped; shots={len(self.shots)} blank={self.metadata.get('blank_shots')}"
                 if self.metadata else "stopped")
        if self._log_fh:
            try:
                self._log_fh.close()
            except Exception:
                pass
            self._log_fh = None
        if self.client is not None:
            try:
                self.client.socket.close()
            except Exception:
                pass
        return self.metadata

    # -- script runner (CLI) ------------------------------------------------
    def run_script(self, actions: list[dict]) -> list[dict]:
        outcomes = []
        for i, act in enumerate(actions):
            if not isinstance(act, dict):
                raise EmulatorError(f"action #{i} is not an object")
            do = str(act.get("do", "")).lower()
            self.log(f"action #{i}: {do}", "script")
            if do == "wait":
                self.wait_frames(float(act.get("seconds", 1.0)))
            elif do == "shot":
                outcomes.append(self.shot(str(act.get("name", f"shot{i}")),
                                          settle=float(act.get("settle", 0.12))))
            elif do == "shot_ready":
                outcomes.append(self.shot_ready(
                    str(act.get("name", f"shot{i}")),
                    timeout=float(act.get("timeout", 20.0))))
            elif do == "wait_rendered":
                self.wait_until_rendered(
                    timeout=float(act.get("timeout", 20.0)))
                outcomes.append({"rendered": True})
            elif do == "wait_stable":
                outcomes.append(self.wait_until_stable(
                    timeout=float(act.get("timeout", 20.0)),
                    threshold=float(act.get("threshold", 0.6))))
            elif do == "tap":
                btns = act.get("buttons", ["A"])
                if isinstance(btns, str):
                    btns = [btns]
                self.tap(tuple(btns), hold=float(act.get("hold", 0.14)),
                         settle=float(act.get("settle", 0.45)),
                         repeat=int(act.get("repeat", 1)),
                         gap=float(act.get("gap", 0.15)))
            elif do == "tap_touch":
                self.tap_touch(int(act["x"]), int(act["y"]),
                               hold=float(act.get("hold", 0.14)),
                               settle=float(act.get("settle", 0.5)))
            elif do == "perf":
                self.perf()
            elif do == "note":
                self.log(str(act.get("text", "")), "note")
            elif do == "assert_alive":
                self._check_alive()
                self._record_result(f"assert_alive_{i}", True)
            else:
                raise EmulatorError(f"unknown action {do!r} in action #{i}")
        return outcomes


# ---------------------------------------------------------------------------
# CLI
# ---------------------------------------------------------------------------
def main(argv: list[str] | None = None) -> int:
    _utf8_stdout()
    ap = argparse.ArgumentParser(
        description="Boot a 3dsx in the private Azahar copy and drive it by RPC.")
    ap.add_argument("--rom", required=True, help="3dsx to boot")
    ap.add_argument("--shots", default=None,
                    help="output run dir (default: tests/shots/<timestamp>-<rom>)")
    ap.add_argument("--script", default=None, help="scenario JSON file")
    ap.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT,
                    help="RPC boot timeout seconds (default 90)")
    ap.add_argument("--min-std", type=float, default=3.0,
                    help="non-blank std threshold")
    ap.add_argument("--boot-settle", type=float, default=2.5,
                    help="seconds to let first real frames render after RPC ready")
    args = ap.parse_args(argv)

    harness = EmulatorHarness(rom_path=args.rom, shots_dir=args.shots,
                              timeout=args.timeout, min_std=args.min_std,
                              boot_settle=args.boot_settle)
    script = None
    if args.script:
        # utf-8-sig tolerates BOM (PowerShell Set-Content -Encoding UTF8 adds one)
        script = json.loads(Path(args.script).read_text(encoding="utf-8-sig"))
        actions = script.get("actions") if isinstance(script, dict) else script
    else:
        actions = [{"do": "shot", "name": "boot"},
                   {"do": "wait", "seconds": 2.0},
                   {"do": "shot", "name": "boot2"},
                   {"do": "tap", "buttons": ["A"]},
                   {"do": "shot", "name": "after_a"},
                   {"do": "perf"}]
    ok = True
    try:
        harness.start()
        harness.run_script(actions)
        # sanity: record blank shot failures as results
        for s in harness.shots:
            harness._record_result(f"nonblank:{s['name']}", not s["blank"],
                                   f"std={s['stats']['std']}")
            ok &= not s["blank"]
        anomalies = harness.app_log_anomalies()
        if anomalies:
            harness.log(f"app log anomalies: {anomalies}", "warn")
    except Exception as exc:
        ok = False
        harness.error = f"{type(exc).__name__}: {exc}"
        print(f"[harness] ERROR: {exc}", file=sys.stderr)
        traceback.print_exc()
    finally:
        meta = harness.stop(result="passed" if ok else "failed")
    print(f"[harness] run dir: {harness.run_dir}")
    print(f"[harness] result: {'PASS' if ok else 'FAIL'}  "
          f"shots={len(harness.shots)}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

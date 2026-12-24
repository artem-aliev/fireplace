"""Live performance driver for Firelight high-resolution profiling.

Drives the real Win32/D3D11 GUI through the documented posted-message input
path: attach -> Gathering (settled rack) -> pick three pointed spares -> ignite
-> Burning -> BurnedOut -> close.  It never injects synthetic GPU timings; all
FPS / GPU figures come from the executable's FIRELIGHT_PROFILE=1 log.

Usage:
  py -3.12 tests/perf_drive.py --exe bin/Firelight.exe --width 3840 --height 2160 \
      --force-client --burn-scale 24 --outdir ../reports/stage11-perf/run

`--fullscreen` launches with no window argument (the shipping default).
`--force-client` expands an explicit --windowed window to the requested client
size with SetWindowPos after attach; without it, the exe's work-area fit applies.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import subprocess
import sys
import threading
import time
from ctypes import wintypes as wt
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
sys.path.insert(0, str(HERE))
import live_e2e as e2e  # noqa: E402


class PerfLive(e2e.Live):
    """v0.2 Live subclass that can launch the shipping `--fullscreen` default
    (or an explicit windowed size) plus extra CLI arguments."""

    def __init__(self, outdir: Path, logdir: Path, width: int, height: int, seed: float = 7.0, exe: str | None = None,
                 uncapped: bool = False, burn_scale: float = 24.0, cwd: str | None = None, extra_env: dict | None = None,
                 lang: str = "ru", extra_args: list[str] | None = None, fullscreen: bool = False):
        self.outdir, self.logdir = outdir, logdir
        self.exe = str(Path(exe or e2e.EXE).resolve())
        self.uncapped = bool(uncapped)
        self.burn_scale = float(burn_scale)
        self.cwd = str(cwd or e2e.WORKSPACE)
        self.slow = False
        self.strip_env = False
        self.lang = str(lang)
        env = os.environ.copy()
        env["FIRELIGHT_BURN_SCALE"] = format(self.burn_scale, "g")
        env.update({str(k): str(v) for k, v in (extra_env or {}).items()})
        self.child_env = env
        self.log = logdir / "live-e2e-exe.log"
        self.f12 = outdir / "live-f12-current.png"
        for p in (self.log, self.f12):
            if p.exists():
                p.unlink()
        base = [self.exe, "--log", str(self.log), "--f12", str(self.f12), "--seed", str(seed), "--lang", self.lang]
        mode = ["--fullscreen"] if fullscreen else ["--windowed", f"{width}x{height}"]
        self.proc = subprocess.Popen(base + mode + (["--uncapped"] if self.uncapped else []) + list(extra_args or []),
                                     cwd=self.cwd, env=env)
        self.cam = e2e.Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=0.86, offx=46.5396, offy=218.5090)
        self.camHero = e2e.Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=1.24, offx=174.8489, offy=-23.4069)
        self.hwnd = 0
        self.cw = self.ch = 0
        self.scale = 1.0
        self.ox = self.oy = 0.0
        self.steps: list[dict] = []
        self.last_client = (0, 0)
        self.f12_count = 0
        self.last_hero_hover = 0

user32 = ctypes.WinDLL("user32", use_last_error=True)
user32.GetWindowLongW.argtypes = [wt.HWND, ctypes.c_int]
user32.GetWindowLongW.restype = wt.LONG
user32.AdjustWindowRectEx.argtypes = [ctypes.POINTER(wt.RECT), wt.DWORD, wt.BOOL, wt.DWORD]
user32.AdjustWindowRectEx.restype = wt.BOOL
user32.SetWindowPos.argtypes = [wt.HWND, wt.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.UINT]
user32.SetWindowPos.restype = wt.BOOL
GWL_STYLE = -16
SWP_NOMOVE = 0x0002
SWP_NOZORDER = 0x0004
SWP_NOACTIVATE = 0x0010
SWP_FRAMECHANGED = 0x0020


def force_client_size(live: e2e.Live, width: int, height: int) -> tuple[int, int]:
    """Resize this test window's client area; posts a normal WM_SIZE."""
    style = user32.GetWindowLongW(live.hwnd, GWL_STYLE) & 0xFFFFFFFF
    rc = wt.RECT(0, 0, width, height)
    if not user32.AdjustWindowRectEx(ctypes.byref(rc), style, False, 0):
        raise ctypes.WinError(ctypes.get_last_error())
    ow, oh = rc.right - rc.left, rc.bottom - rc.top
    if not user32.SetWindowPos(live.hwnd, None, 0, 0, ow, oh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED):
        raise ctypes.WinError(ctypes.get_last_error())
    end = time.time() + 10.0
    while time.time() < end:
        cr = wt.RECT()
        user32.GetClientRect(live.hwnd, ctypes.byref(cr))
        if (cr.right, cr.bottom) == (width, height):
            break
        time.sleep(0.05)
    cr = wt.RECT()
    user32.GetClientRect(live.hwnd, ctypes.byref(cr))
    live.cw, live.ch = cr.right, cr.bottom
    live.scale = min(live.cw / 1600.0, live.ch / 900.0)
    live.ox = (live.cw - 1600.0 * live.scale) / 2.0
    live.oy = (live.ch - 900.0 * live.scale) / 2.0
    return live.cw, live.ch


class GpuMonitor(threading.Thread):
    def __init__(self, path: Path, period: float = 1.0):
        super().__init__(daemon=True)
        self.path, self.period, self.stop = path, period, threading.Event()
        self.rows: list[list[str]] = []

    def run(self) -> None:
        fields = "timestamp,utilization_gpu,memory_used_mib,memory_total_mib,power_draw_w,clock_graphics_mhz,temperature_c"
        with self.path.open("w", encoding="utf-8") as f:
            f.write(fields + "\n")
            while not self.stop.is_set():
                try:
                    out = subprocess.check_output(
                        ["nvidia-smi", "--query-gpu=utilization.gpu,memory.used,memory.total,power.draw,clocks.gr,temperature.gpu",
                         "--format=csv,noheader,nounits"], text=True, timeout=3.0, stderr=subprocess.DEVNULL)
                    vals = [v.strip() for v in out.strip().splitlines()[0].split(",")]
                    row = [time.strftime("%Y-%m-%dT%H:%M:%S"), *vals]
                    self.rows.append(row)
                    f.write(",".join(row) + "\n")
                    f.flush()
                except Exception as exc:  # noqa: BLE001
                    f.write(f"# nvidia-smi error: {exc}\n")
                self.stop.wait(self.period)


def main() -> int:
    e2e.make_process_dpi_aware()
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "bin" / "Firelight.exe"))
    ap.add_argument("--outdir", required=True)
    ap.add_argument("--logdir", required=True)
    ap.add_argument("--width", type=int, default=3840)
    ap.add_argument("--height", type=int, default=2160)
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--burn-scale", type=float, default=24.0)
    ap.add_argument("--uncapped", action="store_true")
    ap.add_argument("--fullscreen", action="store_true")
    ap.add_argument("--force-client", action="store_true")
    ap.add_argument("--no-play", action="store_true", help="only measure the settled Gathering state")
    ap.add_argument("--gather-seconds", type=float, default=10.0)
    ap.add_argument("--ready-seconds", type=float, default=3.0)
    ap.add_argument("--burn-seconds", type=float, default=16.0)
    ap.add_argument("--burned-seconds", type=float, default=10.0)
    ap.add_argument("--extra-arg", action="append", default=[], help="extra argument passed to the exe")
    ap.add_argument("--screen-captures", action="store_true",
                    help="also save real desktop grabs (Pillow required) during gathering/ready/burning/burned")
    args = ap.parse_args()
    outdir, logdir = Path(args.outdir).resolve(), Path(args.logdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    extra_env = {"FIRELIGHT_PROFILE": "1"}
    live = PerfLive(outdir, logdir, args.width, args.height, args.seed, exe=args.exe, uncapped=args.uncapped,
                    burn_scale=args.burn_scale, cwd=str(WORKSPACE), extra_env=extra_env,
                    extra_args=args.extra_arg, fullscreen=args.fullscreen)
    meta: dict = {"command": [live.exe] + (["--fullscreen"] if args.fullscreen else ["--windowed", f"{args.width}x{args.height}"]) + list(args.extra_arg),
                  "uncapped": args.uncapped, "burn_scale": args.burn_scale, "started": time.time(), "extra_args": args.extra_arg}
    mon_path = outdir / "gpu-monitor.csv"
    mon = GpuMonitor(mon_path, 1.0)
    mon.start()
    rc = -999
    try:
        live.attach(timeout=240.0)
        meta["attach_seconds"] = round(time.time() - live.t0, 3)
        meta["client_initial"] = [live.cw, live.ch]
        print(f"attached client={live.cw}x{live.ch} after {meta['attach_seconds']}s", flush=True)
        if args.force_client and not args.fullscreen and (live.cw, live.ch) != (args.width, args.height):
            got = force_client_size(live, args.width, args.height)
            meta["client_after_force"] = list(got)
            print(f"forced client={got[0]}x{got[1]}", flush=True)
            time.sleep(0.8)
        meta["client_measured"] = [live.cw, live.ch]
        def grab(name: str) -> None:
            if not args.screen_captures:
                return
            try:
                from PIL import ImageGrab
                im = ImageGrab.grab(all_screens=False)
                p = outdir / f"screen-{name}.png"
                im.save(p)
                meta.setdefault("screen_captures", []).append({"name": name, "path": str(p), "size": list(im.size)})
                print(f"screen grab {name}: {p} {im.size}", flush=True)
            except Exception as exc:  # noqa: BLE001
                print(f"screen grab {name} failed: {exc!r}", flush=True)
        if args.no_play:
            time.sleep(args.gather_seconds)
            grab("gathering")
        else:
            time.sleep(args.gather_seconds)
            grab("gathering")
            # Three point-select throws. The aim cells are the ones exercised by
            # the regression E2E; physics determinism keeps them reachable.
            # [stage14 wood niche] top-row wide-camera pixel pins re-derived for
            # the recessed shelves (same values as tests/live_e2e.py).
            throws = [
                ("log11", *e2e.NICHE_TOP11_PX, 0.10, 0.05, "click", 0),
                ("log10", *e2e.NICHE_TOP10_PX, -0.08, 0.05, "space", 2),
                ("log12", *e2e.NICHE_TOP12_PX, -0.08, 0.05, "enter", 3),
            ]
            for i, (name, lx, ly, ax, az, how, ups) in enumerate(throws, 1):
                print(f"throw {i} ({name}): pick logical=({lx},{ly}) aim=({ax},{az})", flush=True)
                hid, hv = live.pick_logical_at(lx, ly)
                live.aim_to(ax, az, timeout=12.0)
                title_before = live.title()
                live.press(e2e.VK_RIGHT, 12)
                if ups:
                    live.press(e2e.VK_UP, ups, pause=0.025)
                else:
                    live.press(e2e.VK_DOWN, 1, pause=0.025)
                time.sleep(0.25)
                live.throw(how)
                live.wait_for(lambda: live.title_fields().get("held") == "0", 8.0, f"release {name}")
                live.wait_title(f"placed={i}/3 | settled={i} |", 30.0, f"{name} settled in hearth")
                print(f"  landed held={hid} hovered={hv} title={live.title()}", flush=True)
            live.wait_title("phase=ReadyToIgnite", 20.0, "ReadyToIgnite")
            print("ReadyToIgnite; measuring ready", flush=True)
            time.sleep(args.ready_seconds)
            grab("ready")
            live.key(e2e.VK_SPACE)
            live.wait_title("phase=Burning", 10.0, "Burning")
            meta["burning_started"] = time.time()
            print("Burning; measuring", flush=True)
            time.sleep(args.burn_seconds)
            grab("burning")
            if args.burn_scale >= 4.0:
                print("waiting for BurnedOut...", flush=True)
                live.wait_title("phase=BurnedOut", 100.0, "BurnedOut")
                meta["burned_started"] = time.time()
                print("BurnedOut; measuring", flush=True)
                time.sleep(args.burned_seconds)
                grab("burned")
            else:
                meta["burned_skipped"] = "burn-scale < 4 at normal speed (600 s horizon)"
        meta["measured_end"] = time.time()
    except Exception as exc:  # noqa: BLE001
        meta["error"] = repr(exc)
        print("ERROR:", repr(exc), flush=True)
        try:
            print("title:", live.title(), flush=True)
            print("log tail:", live.read_log()[-1500:], flush=True)
        except Exception:
            pass
    finally:
        try:
            rc = live.close()
        except Exception as exc:  # noqa: BLE001
            meta["close_error"] = repr(exc)
        meta["exit_code"] = rc
        meta["finished"] = time.time()
        mon.stop.set()
        mon.join(timeout=5.0)
        meta["log_path"] = str(live.log)
        meta["gpu_monitor_rows"] = len(mon.rows)
        (outdir / "drive.json").write_text(json.dumps(meta, indent=2), encoding="utf-8")
        print("meta:", json.dumps(meta, indent=2), flush=True)
    return 0 if meta.get("error") is None and rc == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())

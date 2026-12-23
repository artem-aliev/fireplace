"""Firelight stage7-final вЂ” live native E2E through posted Win32 messages.

Drives the real Firelight.exe window (title prefix "FirelightStage7 |")
with PostMessage only
(WM_MOUSEMOVE / WM_LBUTTONDOWN / WM_KEYDOWN / F12): pick a log from the 3D rack,
move it with the mouse over the horizontal hold plane, rotate it with the arrow
keys, throw it into the hearth, repeat until ReadyToIgnite, ignite with Space,
then exercise the stage7-core ten-minute mechanics in real time:

  * default burn is 600 s; to keep this E2E bounded the exe is started with the
    test-only env FIRELIGHT_BURN_SCALE (default here: 24 -> 600 s of combustion
    clock in ~25 s of real time; physics dt and rendering stay unchanged).
    The native selftest verifies the unaccelerated default 600 s horizon.
  * refuel while Burning: during the hero close-up the rack stays pickable at
    its visible right-edge sliver; picking switches the session back to the wide
    framing for aiming. A spare is thrown into the fire at burn clock ~540 s;
    the session must stay Burning beyond 600 s with the fresh log as the only
    live member and the original six consumed.
  * after the extended batch burns out (~1140 s), the hot ember bed rekindles
    when another spare is thrown in; the burn clock resumes (never resets) and
    the new log burns for its own 600 s horizon.
  * cold-embers non-rekindle and the exact 600 s default are native-selftest
    checks (they need many simulated minutes, not real-time waiting).

Portable additions (stage7-final inherited from stage7-portable): --exe/--cwd select the isolated exe and its
arbitrary start directory; --strip-env/--env control its environment; --slow-software scales the wait
timeouts and tolerances for the slow WARP software rasterizer (set FIRELIGHT_FORCE_WARP=1 with --env).
Those options are launch/harness-only; the 31 check names and conditions of the gameplay suite are kept.

Usage:
    py -3.12 experiments/stage7-final/tests/live_e2e.py [--outdir DIR] [--width 1440 --height 810] [--burn-scale 24]

The camera replica (tools/proj.py) projects world points of the hold plane
(y = 0.30 m) to logical 1600x900 canvas pixels; the script then converts to
client pixels and posts mouse messages.  The aim snaps to a 5 mm grid, so a
small pixel-neighbourhood search is used to hit the exact scripted aim points.
"""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
from ctypes import wintypes as wt
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
sys.path.insert(0, str(ROOT / "tools"))
from proj import Cam  # noqa: E402

EXE = ROOT / "bin" / "Firelight.exe"
TITLE_PREFIX = "FirelightStage9 |"

user32 = ctypes.WinDLL("user32", use_last_error=True)
WM_MOUSEMOVE = 0x0200
WM_LBUTTONDOWN = 0x0201
WM_LBUTTONUP = 0x0202
WM_RBUTTONDOWN = 0x0204
WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_CLOSE = 0x0010
MK_LBUTTON = 0x0001
VK_RETURN = 0x0D
VK_SPACE = 0x20
VK_LEFT = 0x25
VK_UP = 0x26
VK_RIGHT = 0x27
VK_DOWN = 0x28
VK_R = 0x52
VK_F12 = 0x7B

user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.PostMessageW.restype = wt.BOOL
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.restype = ctypes.c_int
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.restype = wt.BOOL
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.IsWindowVisible.restype = wt.BOOL
user32.IsWindow.argtypes = [wt.HWND]
user32.IsWindow.restype = wt.BOOL
ENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [ENUMPROC, wt.LPARAM]
user32.EnumWindows.restype = wt.BOOL


def make_process_dpi_aware() -> None:
    """The game is per-monitor DPI aware; this driver must be too, otherwise
    GetClientRect / posted mouse coordinates are virtualised (e.g. /3 at 300%)."""
    try:
        fn = user32.SetProcessDpiAwarenessContext
        fn.argtypes = [ctypes.c_void_p]
        fn.restype = wt.BOOL
        if fn(ctypes.c_void_p(-4)):
            return
    except Exception:  # noqa: BLE001
        pass
    try:
        user32.SetProcessDPIAware()
    except Exception:  # noqa: BLE001
        pass


def title_of(hwnd: int) -> str:
    buf = ctypes.create_unicode_buffer(1024)
    user32.GetWindowTextW(hwnd, buf, len(buf))
    return buf.value


def find_window(pid: int) -> int | None:
    found: list[int] = []

    def cb(hwnd, _lp):
        p = wt.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd) and title_of(hwnd).startswith(TITLE_PREFIX):
            found.append(int(hwnd))
            return False
        return True

    user32.EnumWindows(ENUMPROC(cb), 0)
    return found[0] if found else None


class Live:
    def __init__(self, outdir: Path, logdir: Path, width: int, height: int, seed: float = 7.0, exe: str | None = None, uncapped: bool = False, burn_scale: float = 24.0,
                 cwd: str | None = None, strip_env: bool = False, extra_env: dict | None = None, slow_software: bool = False):
        self.outdir, self.logdir = outdir, logdir
        self.exe = str(Path(exe or EXE).resolve())
        self.uncapped = bool(uncapped)
        self.burn_scale = float(burn_scale)
        self.cwd = str(cwd or WORKSPACE)
        self.slow = bool(slow_software)
        self.strip_env = bool(strip_env)
        env = os.environ.copy()
        if strip_env:
            # Minimal Windows environment: no FIRELIGHT_*, no LOCALAPPDATA, no TEMP/TMP, no PATH.
            env = {k: os.environ[k] for k in ("SystemRoot", "WINDIR", "SystemDrive") if k in os.environ}
        env["FIRELIGHT_BURN_SCALE"] = format(self.burn_scale, "g")
        env.update({str(k): str(v) for k, v in (extra_env or {}).items()})
        self.child_env = env
        self.log = logdir / "live-e2e-exe.log"
        self.f12 = outdir / "live-f12-current.png"
        for p in (self.log, self.f12):
            if p.exists():
                p.unlink()
        self.proc = subprocess.Popen([self.exe, "--width", str(width), "--height", str(height), "--log", str(self.log), "--f12", str(self.f12), "--seed", str(seed)] + (["--uncapped"] if self.uncapped else []),
                                     cwd=self.cwd, env=env)
        # [stage4-polish] wide framing = FinalRenderer kCamWide (az 2, el 15,
        # zoom 0.86, logical offset 46.5396 / 218.5090).  All picking and aiming
        # happens in this framing; the fire-hero close-up is only used while
        # Burning/BurnedOut (no mouse ray needed there).
        self.cam = Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=0.86, offx=46.5396, offy=218.5090)
        # [stage7-core] fire hero preset (FinalRenderer kCamFireHero): Burning /
        # BurnedOut while not holding.  Only its right-edge rack sliver is on the
        # 1600x900 canvas; picking there returns the session to the wide framing.
        self.camHero = Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=1.24, offx=174.8489, offy=-23.4069)
        self.hwnd = 0
        self.cw = self.ch = 0
        self.scale = 1.0
        self.ox = self.oy = 0.0
        self.steps: list[dict] = []
        self.last_client = (0, 0)
        self.f12_count = 0

    # ---- basic helpers -------------------------------------------------------
    def read_log(self) -> str:
        try:
            return self.log.read_text(encoding="utf-8", errors="replace")
        except FileNotFoundError:
            return ""

    def title(self) -> str:
        return title_of(self.hwnd) if self.hwnd else ""

    def wait_for(self, pred, timeout: float, desc: str):
        end = time.time() + timeout * (8.0 if self.slow else 1.0)
        last = None
        while time.time() < end:
            try:
                last = pred()
                if last:
                    return last
            except Exception as e:  # noqa: BLE001
                last = repr(e)
            time.sleep(0.03)
        raise AssertionError(f"timeout waiting for {desc}; title={self.title()!r}; proc={self.proc.poll()}; log tail={self.read_log()[-1200:]!r}")

    def wait_title(self, needle: str, timeout: float = 12.0, desc: str = "") -> str:
        def pred():
            t = self.title()
            return t if needle in t else None
        return self.wait_for(pred, timeout, desc or f"title contains {needle!r}")

    def wait_title_change(self, prev: str, timeout: float = 3.0, desc: str = "title refresh") -> str:
        """Wait until the next rendered game frame refreshes the title after posted input."""
        return self.wait_for(lambda: self.title() if self.title() != prev else None, timeout, desc)

    def record(self, step: str, **extra) -> None:
        rec = {"step": step, "time": round(time.time() - self.t0, 3), "title": self.title()}
        rec.update(extra)
        self.steps.append(rec)

    # ---- window / coordinate mapping ----------------------------------------
    def attach(self, timeout: float = 240.0) -> None:
        self.t0 = time.time()

        def pred():
            if self.proc.poll() is not None:
                raise RuntimeError(f"process exited early: {self.proc.returncode}")
            h = find_window(self.proc.pid)
            if h:
                rc = wt.RECT()
                user32.GetClientRect(h, ctypes.byref(rc))
                if rc.right >= 320 and title_of(h).startswith(TITLE_PREFIX):
                    return h
            return None
        self.hwnd = self.wait_for(pred, timeout, "main window")
        rc = wt.RECT()
        user32.GetClientRect(self.hwnd, ctypes.byref(rc))
        self.cw, self.ch = rc.right, rc.bottom
        self.scale = min(self.cw / 1600.0, self.ch / 900.0)
        self.ox = (self.cw - 1600.0 * self.scale) / 2.0
        self.oy = (self.ch - 900.0 * self.scale) / 2.0
        self.wait_title("asleep=15/15", 60.0, "initial settle in title")
        self.record("attached", client=[self.cw, self.ch], scale=self.scale)

    def logical_to_client(self, lx: float, ly: float) -> tuple[int, int]:
        return (int(round(self.ox + lx * self.scale)), int(round(self.oy + ly * self.scale)))

    def client_to_logical(self, px: int, py: int) -> tuple[float, float]:
        return ((px - self.ox) / self.scale, (py - self.oy) / self.scale)

    @staticmethod
    def lp(px: int, py: int) -> int:
        return ((py & 0xFFFF) << 16) | (px & 0xFFFF)

    def post(self, msg: int, wp: int = 0, lp: int = 0) -> None:
        if not user32.PostMessageW(self.hwnd, msg, wp, lp):
            raise RuntimeError(f"PostMessageW(0x{msg:x}) failed: {ctypes.get_last_error()}")

    def move_client(self, px: int, py: int) -> None:
        self.post(WM_MOUSEMOVE, 0, self.lp(px, py))
        self.last_client = (px, py)

    def click_client(self, px: int, py: int) -> None:
        self.move_client(px, py)
        self.post(WM_LBUTTONDOWN, MK_LBUTTON, self.lp(px, py))
        self.post(WM_LBUTTONUP, 0, self.lp(px, py))

    def key(self, vk: int) -> None:
        self.post(WM_KEYDOWN, vk, 0)
        self.post(WM_KEYUP, vk, 0)

    def click_logical(self, lx: float, ly: float) -> None:
        px, py = self.logical_to_client(lx, ly)
        self.click_client(px, py)

    def f12_shot(self, name: str, timeout: float = 30.0) -> str:
        before = self.read_log().count("F12 saved:")
        px, py = self.last_client
        self.post(WM_KEYDOWN, VK_F12, 0)
        self.post(WM_KEYUP, VK_F12, 0)
        self.wait_for(lambda: self.read_log().count("F12 saved:") > before, timeout, f"F12 saved ({name})")
        dst = self.outdir / name
        end = time.time() + 10.0
        while True:
            try:
                shutil.copyfile(self.f12, dst)
                data = dst.read_bytes()
                if data[:8] == b"\x89PNG\r\n\x1a\n" and len(data) > 50000:
                    break
            except (OSError, PermissionError):
                pass
            if time.time() > end:
                raise RuntimeError(f"could not copy F12 screenshot {self.f12} -> {dst}")
            time.sleep(0.05)
        sha = hashlib.sha256(data).hexdigest()
        self.record("f12", name=name, sha256=sha, bytes=len(data))
        return sha

    def log_after(self, marker: str) -> str:
        t = self.read_log()
        i = t.rfind(marker)
        return t[i:] if i >= 0 else ""

    def f12_poses(self, name: str) -> dict[int, dict]:
        """Parse the pose lines logged by the F12 handler of the shot just saved."""
        lines = self.read_log().splitlines()
        # find the last 'F12 saved' whose path ends with the f12 file name
        idx = None
        for i in range(len(lines) - 1, -1, -1):
            if "F12 saved:" in lines[i]:
                idx = i
                break
        if idx is None:
            return {}
        poses = {}
        for ln in lines[idx:idx + 20]:
            ln = ln.strip()
            if not ln.startswith("F12 pose id="):
                continue
            m = re.search(r"F12 pose id=\s*(\d+) pos=\(([^)]+)\) quat=\(([^)]+)\) vel=\(([^)]+)\) held=(\d) inWorld=(\d) sleeping=(\d)", ln)
            if not m:
                continue
            poses[int(m.group(1))] = {"pos": [float(v) for v in m.group(2).split(",")], "quat": [float(v) for v in m.group(3).split(",")],
                                      "vel": [float(v) for v in m.group(4).split(",")], "held": m.group(5) == "1", "inWorld": m.group(6) == "1", "sleeping": m.group(7) == "1"}
        return poses

    def title_fields(self) -> dict:
        t = self.title()
        out = {}
        for seg in t.split("|"):
            seg = seg.strip()
            if "=" in seg:
                k, v = seg.split("=", 1)
                out[k.strip()] = v.strip()
        return out

    # ---- gameplay via posted messages --------------------------------------
    def pick_from_rack(self) -> str:
        before = self.title_fields().get("held", "0")
        # world point on the front part of the top rack row (inside the rack hit rectangle)
        lx, ly = self.cam.project(1.10, 0.49, 0.08)
        self.click_logical(lx, ly)
        self.wait_for(lambda: self.title_fields().get("held", "0") not in ("0", before), 6.0, "log picked (held != 0)")
        self.wait_for(lambda: "after pick: phase=" in self.read_log(), 4.0, "pick log line")
        f = self.title_fields()
        self.record("pick", held=f.get("held"), logical=[round(lx, 1), round(ly, 1)])
        return f.get("held", "?")

    def pick_from_rack_hero(self) -> str:
        """[stage7-core] Pick a spare while Burning/BurnedOut (fire-hero framing).
        Only a sliver of the rack is on the canvas at the right edge; the click
        goes to a world point of the rack projected with the hero camera."""
        before = self.title_fields().get("held", "0")
        lx, ly = self.camHero.project(0.82, 0.40, 0.10)
        if not (1470.0 <= lx <= 1599.0):
            raise AssertionError(f"hero rack pick point is off-canvas: logical=({lx:.1f},{ly:.1f})")
        self.click_logical(lx, ly)
        self.wait_for(lambda: self.title_fields().get("held", "0") not in ("0", before), 6.0, "log picked in hero framing (held != 0)")
        self.wait_for(lambda: "after pick: phase=" in self.read_log(), 4.0, "pick log line (hero)")
        f = self.title_fields()
        self.record("pick_hero", held=f.get("held"), phase=f.get("phase"), logical=[round(lx, 1), round(ly, 1)])
        return f.get("held", "?")

    def f12_thermals(self, name: str):
        """[stage7-core] Parse the F12 thermal + fire lines emitted by the shot just saved."""
        lines: list[str] = []
        idx = None
        end = time.time() + 2.0
        while time.time() < end:
            lines = self.read_log().splitlines()
            idx = None
            for i in range(len(lines) - 1, -1, -1):
                if "F12 saved:" in lines[i]:
                    idx = i
                    break
            if idx is not None and any("F12 fire:" in ln for ln in lines[idx:idx + 40]):
                break
            time.sleep(0.03)
        therm: dict[int, dict] = {}
        fire: dict = {}
        if idx is None:
            return therm, fire
        for ln in lines[idx:idx + 60]:
            ln = ln.strip()
            m = re.search(r"F12 thermal id=(\d+) heat=([\d.]+) burn=([\d.]+) weight=([\d.]+) src=(\d+) member=(\d+) consumed=(\d+) ember=([\d.]+) clock=([\d.]+) age=([\d.]+) born=([-\d.]+)", ln)
            if m:
                therm[int(m.group(1))] = {"heat": float(m.group(2)), "burn": float(m.group(3)), "weight": float(m.group(4)), "src": int(m.group(5)),
                                           "member": m.group(6) == "1", "consumed": m.group(7) == "1", "ember": float(m.group(8)),
                                           "clock": float(m.group(9)), "age": float(m.group(10)), "born": float(m.group(11))}
            m = re.search(r"F12 fire: burning=(\d+) meanHeat=([\d.]+) meanBurn=([\d.]+) flames=(\d+) consumed=(\d+) embers=(\d+) emberHeat=([\d.]+) burnClock=([\d.]+) fuelEnd=([\d.]+) roots=(\d+)", ln)
            if m:
                fire = {"burning": int(m.group(1)), "meanHeat": float(m.group(2)), "meanBurn": float(m.group(3)), "flames": int(m.group(4)),
                        "consumed": int(m.group(5)), "embers": int(m.group(6)), "emberHeat": float(m.group(7)), "burnClock": float(m.group(8)),
                        "fuelEnd": float(m.group(9)), "roots": int(m.group(10))}
        return therm, fire

    def aim_to(self, wx: float, wz: float, timeout: float = 3.0, tolerance: float | None = None) -> tuple[float, float]:
        """Move the mouse until the 5 mm-snapped aim matches (wx,wz).

        At 1440x810 the exact snapped target is always reachable and the original
        exact-string check is used.  A reduced WARP resolution quantises mouse
        positions more coarsely than the 5 mm control grid, so in --slow-software
        mode (a) each candidate is held for a software frame, the pixel search
        neighbourhood is widened, and (b) if no pixel maps into the exact cell,
        the nearest reachable snapped aim within 6 mm per axis is accepted and the
        actual snapped aim is returned/recorded (never silently assumed exact).
        """
        if self.slow:
            timeout *= 20.0
        if tolerance is None:
            tolerance = 0.006 if self.slow else 0.0
        target = f"aim=({wx:.3f},{wz:.3f})"
        aim_re = re.compile(r"aim=\((-?[0-9.]+),(-?[0-9.]+)\)")
        lx, ly = self.cam.project(wx, 0.30, wz)
        bx, by = self.logical_to_client(lx, ly)
        radius = 5 if self.slow else 2
        offsets = sorted(((dx, dy) for dx in range(-radius, radius + 1) for dy in range(-radius, radius + 1)),
                         key=lambda d: (d[0] * d[0] + d[1] * d[1], abs(d[0]) + abs(d[1]), abs(d[0]), d[0], d[1]))
        end = time.time() + timeout
        i = 0
        last = ""
        best = None
        while time.time() < end:
            dx, dy = offsets[i % len(offsets)]
            prev_title = self.title()
            self.move_client(bx + dx, by + dy)
            if self.slow:
                # Low WARP frame rate: wait until the title reflects a mouse update (or ~1.5 frames).
                deadline = time.time() + 0.55
                time.sleep(0.10)
                last = self.title()
                while time.time() < deadline and last == prev_title:
                    time.sleep(0.03)
                    last = self.title()
            else:
                time.sleep(0.06)
                last = self.title()
            if target in last:
                f = self.title_fields()
                self.record("aim", target=[wx, wz], title_aim=f.get("aim"), client=[bx + dx, by + dy], exact=True)
                return (wx, wz)
            if tolerance > 0.0 and "held=" in last:
                m = aim_re.search(last)
                if m:
                    ax, az = float(m.group(1)), float(m.group(2))
                    dist = max(abs(ax - wx), abs(az - wz))
                    if best is None or dist < best[0]:
                        best = (dist, ax, az, dx, dy)
                    if dist <= tolerance:
                        f = self.title_fields()
                        self.record("aim", target=[wx, wz], title_aim=f.get("aim"), client=[bx + dx, by + dy], exact=False, snapped_within_m=round(dist, 4))
                        self.last_aim = (ax, az)
                        return (ax, az)
            i += 1
        raise AssertionError(f"could not reach {target}: title={last!r} closest_snapped={best!r}")

    def press(self, vk: int, times: int = 1, pause: float = 0.012) -> None:
        for _ in range(times):
            self.key(vk)
            time.sleep(pause)

    def throw(self, how: str) -> None:
        if how == "click":
            px, py = self.last_client
            self.post(WM_LBUTTONDOWN, MK_LBUTTON, self.lp(px, py))
            self.post(WM_LBUTTONUP, 0, self.lp(px, py))
        else:
            self.key(VK_SPACE if how == "space" else VK_RETURN)

    def close(self) -> int:
        try:
            self.post(WM_CLOSE, 0, 0)
        except Exception:  # noqa: BLE001
            pass
        try:
            return self.proc.wait(timeout=15 * (8 if self.slow else 1))
        except subprocess.TimeoutExpired:
            self.proc.kill()
            return self.proc.wait(timeout=10)


def main() -> int:
    make_process_dpi_aware()
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", default=str(WORKSPACE / "reports" / "stage7-final" / "live" / "scale24-default"))
    ap.add_argument("--logdir", default=str(WORKSPACE / "reports" / "stage7-final" / "logs" / "live" / "scale24-default"))
    ap.add_argument("--width", type=int, default=1440)
    ap.add_argument("--height", type=int, default=810)
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--exe", default="", help="override exe path (default experiments/stage7-final/bin/Firelight.exe)")
    ap.add_argument("--uncapped", action="store_true", help="[stage4-perf] pass --uncapped (Present(0, ALLOW_TEARING)) to the live exe")
    ap.add_argument("--burn-scale", type=float, default=24.0, help="[stage7-core] FIRELIGHT_BURN_SCALE for the exe under test (default 24: one 600 s batch ~25 s real)")
    ap.add_argument("--cwd", default="", help="start directory for the exe (default workspace; QA uses an arbitrary/empty dir)")
    ap.add_argument("--strip-env", action="store_true", help="launch with only SystemRoot/WINDIR/SystemDrive (+ --env KEY=VALUE); no FIRELIGHT_*, LOCALAPPDATA, TEMP, PATH")
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE", help="extra environment variable for the exe (repeatable)")
    ap.add_argument("--slow-software", action="store_true", help="WARP profile: keep all checks, scale wait timeouts/margins for slow software rendering")
    args = ap.parse_args()
    # Absolute paths: the exe is deliberately started with an arbitrary --cwd, so
    # relative --log/--f12/--outdir arguments would otherwise resolve differently
    # for the driver and for the process under test.
    outdir, logdir = Path(args.outdir).resolve(), Path(args.logdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    extra_env = {}
    for item in args.env:
        key, _, value = item.partition("=")
        if not key:
            raise SystemExit(f"bad --env value {item!r}")
        extra_env[key] = value
    slow = bool(args.slow_software)
    live = Live(outdir, logdir, args.width, args.height, args.seed, exe=(args.exe or None), uncapped=args.uncapped, burn_scale=args.burn_scale,
                cwd=(args.cwd or None), strip_env=args.strip_env, extra_env=extra_env, slow_software=slow)
    checks: list[dict] = []
    ok = True

    def check(name: str, cond: bool, detail: str = "") -> None:
        nonlocal ok
        checks.append({"name": name, "pass": bool(cond), "detail": detail})
        print(f"[{'PASS' if cond else 'FAIL'}] {name} {detail}")
        ok = ok and bool(cond)

    try:
        live.attach()
        print("attached:", live.title(), "client", live.cw, live.ch)
        time.sleep(0.6)
        live.f12_shot("live-00-initial.png")
        p0 = live.f12_poses("live-00-initial.png")
        check("initial_15_logs_asleep_rendered", len(p0) == 15 and all(p["sleeping"] and p["inWorld"] for p in p0.values()), f"poses={len(p0)}")
        check("initial_rack12_hearth3_pose_layout", sum(1 for i in range(1, 13) if p0[i]["pos"][0] > 0.7) == 12 and sum(1 for i in (13, 14, 15) if abs(p0[i]["pos"][0]) < 0.46) == 3,
              f"rack x={[round(p0[i]['pos'][0], 3) for i in (1, 5, 10, 12)]}, hearth x={[round(p0[i]['pos'][0], 3) for i in (13, 14, 15)]}")

        # ---------------- throw 1: click pick -> mouse aim -> 12 RIGHT + 1 DOWN -> click throw ------------
        id1 = live.pick_from_rack()
        check("pick_top_rack_log_id_11", id1 == "11", f"held={id1}")
        picklog = live.log_after("pick: id=")
        jit = [ln for ln in picklog.splitlines() if ln.startswith("pick:")][:1]
        print("  ", jit[0] if jit else "")
        p_h = {int(tok.split("=")[1]) for tok in (jit[0].split() if jit else []) if tok.startswith("id=")}
        jit_txt = jit[0] if jit else ""
        check("pick_has_deterministic_pm10_yaw_jitter", "jitterYaw=" in jit_txt and "inWorld=0" in jit_txt, jit_txt[:140])
        live.aim_to(0.50, 0.20)
        time.sleep(0.15)
        live.f12_shot("live-01-held.png")
        ph = live.f12_poses("live-01-held.png")
        heldpose = ph.get(11, {})
        tfa = live.title_fields()
        try:
            aim_x1, aim_z1 = [float(v) for v in tfa.get("aim", "(0,0)").strip("()").split(",")]
        except ValueError:
            aim_x1, aim_z1 = 999.0, 999.0
        # WARP/low-res: hold pose must equal the title's snapped aim; snapped aim must be within one 5 mm cell of (0.50,0.20).
        check("held_log_follows_mouse_on_hold_plane_out_of_solver", heldpose.get("held") and not heldpose.get("inWorld") and abs(heldpose["pos"][1] - 0.30) < 1e-4
              and abs(aim_x1 - 0.50) <= 0.006 and abs(aim_z1 - 0.20) <= 0.006
              and abs(heldpose["pos"][0] - aim_x1) < 0.001 and abs(heldpose["pos"][2] - aim_z1) < 0.001,
              f"held pose={heldpose.get('pos')} title aim=({aim_x1:.3f},{aim_z1:.3f}) target=(0.500,0.200) tol=0.006")
        # [stage6-throw] gentle zero-spin drop: the log is held SIDEWAYS over the
        # firebox (yaw 96 = 12 x 8 deg, aim z 0.05) instead of pointing at the camera.
        live.aim_to(0.10, 0.05)
        # [stage5-splitwood] The picked log now keeps its real split resting yaw
        # (the old round log sat at ~0 deg; split id 11 idles near +4 deg).  Measure
        # the 12 x 8 deg arrow delta relative to the pre-arrow title instead of
        # hard-coding the old cylinder's absolute 175/176 deg.
        tf_before_arrows = live.title_fields()
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_DOWN, 1)
        if slow:
            live.wait_title_change(title_before_arrows, 4.0, "title refresh after arrow keys")
        else:
            time.sleep(0.15)
        tf = live.title_fields()
        yaw_delta = ((int(tf.get("yaw", "0")) - int(tf_before_arrows.get("yaw", "0")) + 540) % 360) - 180
        live.f12_shot("live-02-throw1-aimed.png")
        pa = live.f12_poses("live-02-throw1-aimed.png")
        check("arrows_yaw_worldY_and_pitch_cameraRight", abs(yaw_delta - 96) <= 3 and -16 <= int(tf.get("pitch", "0")) <= 0,
              f"title yaw={tf_before_arrows.get('yaw')}->{tf.get('yaw')} delta={yaw_delta} pitch={tf.get('pitch')}")
        try:
            aim_x2, aim_z2 = [float(v) for v in tf.get("aim", "(0,0)").strip("()").split(",")]
        except ValueError:
            aim_x2, aim_z2 = 999.0, 999.0
        check("rotated_held_quat_reaches_renderer", bool(pa.get(11, {}).get("held"))
              and abs(aim_x2 - 0.10) <= 0.006 and abs(aim_z2 - 0.05) <= 0.006
              and abs(pa[11]["pos"][0] - aim_x2) < 0.001 and abs(pa[11]["pos"][2] - aim_z2) < 0.001,
              f"pose={pa.get(11, {}).get('pos')} title aim=({aim_x2:.3f},{aim_z2:.3f}) target=(0.100,0.050) tol=0.006")
        live.throw("click")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via click")
        # take a mid-flight frame immediately (may still be falling)
        live.f12_shot("live-03a-throw1-midflight-or-landing.png")
        pm = live.f12_poses("live-03a-throw1-midflight-or-landing.png").get(11, {})
        rel_line = [ln for ln in live.read_log().splitlines() if ln.startswith("release(click):")][-1]
        print("  ", rel_line)
        check("click_throw_releases_with_velocity", "release(click): id=11" in rel_line and "v=(" in rel_line, rel_line[:150])
        live.wait_title("placed=1/3 | settled=1 |", 12.0, "first thrown log settled in hearth")
        time.sleep(0.1)
        live.f12_shot("live-03-throw1-landed-settled.png")
        pl1 = live.f12_poses("live-03-throw1-landed-settled.png").get(11, {})
        check("thrown_log_landed_slept_in_hearth", pl1.get("inWorld") and not pl1.get("held") and pl1.get("sleeping") and -0.46 < pl1["pos"][0] < 0.46 and -0.46 < pl1["pos"][2] < 0.14 and pl1["pos"][1] < 0.4,
              f"rest pose={pl1.get('pos')} vel={pl1.get('vel')} sleeping={pl1.get('sleeping')}")
        print("  landed:", pl1)

        # ---------------- throw 2: pick -> aim (-0.08, 0.05) -> 12 RIGHT + 2 UP -> SPACE ----------------
        id2 = live.pick_from_rack()
        live.aim_to(-0.08, 0.05)
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_UP, 2)
        if slow:
            live.wait_title_change(title_before_arrows, 4.0, "title refresh after throw2 arrows")
        else:
            time.sleep(0.15)
        live.f12_shot("live-04-throw2-aimed.png")
        tf2 = live.title_fields()
        check("second_pick_used_next_spare_log", id2 not in ("0", "11"), f"held={id2} title yaw={tf2.get('yaw')} pitch={tf2.get('pitch')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via Space")
        live.wait_title("placed=2/3 | settled=2 |", 15.0, "second thrown log settled in hearth")
        time.sleep(0.1)
        live.f12_shot("live-05-throw2-landed-settled.png")
        pl2 = live.f12_poses("live-05-throw2-landed-settled.png")
        print("  landed2:", {k: v["pos"] for k, v in pl2.items() if k <= 3})

        # ---------------- throw 3: pick -> aim (-0.08, 0.05) -> 12 RIGHT + 3 UP -> ENTER ----------------
        id3 = live.pick_from_rack()
        live.aim_to(-0.08, 0.05)
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_UP, 3)
        if slow:
            live.wait_title_change(title_before_arrows, 4.0, "title refresh after throw3 arrows")
        else:
            time.sleep(0.15)
        live.f12_shot("live-06-throw3-aimed.png")
        check("third_pick_used_next_spare_log", id3 not in ("0", "11", id2), f"held={id3}")
        live.throw("enter")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via Enter")
        live.wait_title("phase=ReadyToIgnite", 20.0, "ReadyToIgnite after third settled hearth log")
        time.sleep(0.2)
        live.f12_shot("live-07-ready.png")
        pr = live.f12_poses("live-07-ready.png")
        check("ready_gate_three_rack_logs_settled_in_hearth", "placed=3/3" in live.title() and "settled=3" in live.title() and "phase=ReadyToIgnite" in live.title(), live.title())
        check("three_new_hearth_logs_asleep_in_f12_pose", all(pr[i]["sleeping"] and pr[i]["inWorld"] and not pr[i]["held"] for i in (10, 11, 12)), f"poses={ {i: pr[i]['pos'] for i in (10, 11, 12)} }")
        print("  ready:", live.title())

        # ---------------- ignite with Space: accelerated combustion clock, F12 frames ----------------
        live.key(VK_SPACE)
        live.wait_title("phase=Burning", 4.0, "Burning after Space")
        t_ign = time.time()
        time.sleep(max(0.0, 2.4 - (time.time() - t_ign)))
        title_before_f12 = live.title()
        live.f12_shot("live-08-burning-early.png")
        if slow:
            # The F12 handler renders/saves an offscreen frame without advancing the sim; on
            # WARP wait for the following TickLive frame (which catches the clock up) before
            # reading the title's bt.  Hardware stays byte-for-byte the original sequence.
            live.wait_title_change(title_before_f12, 4.0, "title refresh after burning F12 (2.5 s)")
        tfb = live.title_fields()
        elapsed1 = time.time() - t_ign
        bt1 = float(tfb.get("bt", "0"))
        check("space_ignites_burning_with_accelerated_combustion_clock", "phase=Burning" in live.title() and bt1 > 25.0 and "fuelEnd" not in tfb and abs(float(tfb.get("end", "0")) - 600.0) < 0.05,
              f"bt={bt1:.2f} end={tfb.get('end')} scale={live.burn_scale:g} real={elapsed1:.2f}s")
        therm1, fire1 = live.f12_thermals("live-08-burning-early.png")
        live.record("burning-early", bt=bt1, fire=fire1)
        check("burning_is_hot_with_contact_roots_and_flame_particles_early",
              len(therm1) == 6 and all(v["member"] and not v["consumed"] and v["heat"] > 0.85 for v in therm1.values()) and fire1.get("burning") == 6 and fire1.get("consumed", 0) == 0
              and fire1.get("flames", 0) > 5 and fire1.get("roots", 0) > 5,
              f"thermals={len(therm1)} fire={fire1}")
        # acceleration consistency: the burn clock advances at ~burn_scale x real time
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= bt1 + 24.0, 8.0, "burn clock advances by 24 combustion seconds")
        tf5 = live.title_fields()
        bt2 = float(tf5.get("bt", "0"))
        print("  burning:", live.title())
        check("burning_clock_advances_in_real_time", 20.0 < (bt2 - bt1) < 160.0 and "phase=Burning" in live.title(), f"bt {bt1:.2f} -> {bt2:.2f} (scale {live.burn_scale:g})")

        # ---------------- refuel while Burning at ~540 s: pick from the hero rack sliver, aim, throw ----------------
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= 540.0, 45.0, "burn clock reaches 540 s while Burning")
        tf540 = live.title_fields()
        live.record("at-540", title_fields=tf540)
        check("before_refuel_six_members_are_alive_at_540s_clock", "phase=Burning" in live.title() and tf540.get("burning") == "6" and tf540.get("ash") == "0"
              and abs(float(tf540.get("end", "0")) - 600.0) < 0.05 and float(tf540.get("bt", "0")) < 562.0,
              f"bt={tf540.get('bt')} burning={tf540.get('burning')} ash={tf540.get('ash')} end={tf540.get('end')}")
        live.f12_shot("live-09-burning-540s.png")
        id4 = live.pick_from_rack_hero()
        live.record("refuel-picked", id=id4, phase=live.title_fields().get("phase"))
        check("rack_still_pickable_while_burning_hero_framing", id4 not in ("0", "", "11", "10", "12") and live.title_fields().get("phase") == "Burning",
              f"picked id={id4} title={live.title()}")
        live.aim_to(0.10, 0.05, timeout=4.0)       # the session returns to wide framing while holding
        live.press(VK_RIGHT, 12)
        live.press(VK_DOWN, 1)
        time.sleep(0.15)
        live.f12_shot("live-09b-refuel-aimed.png")
        tfaim = live.title_fields()
        check("holding_during_burning_keeps_fire_state_and_switches_to_wide_aim", tfaim.get("held") == id4 and tfaim.get("phase") == "Burning" and tfaim.get("burning") == "6" and tfaim.get("aim") == "(0.100,0.050)",
              f"held={tfaim.get('held')} aim={tfaim.get('aim')} burning={tfaim.get('burning')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "refuel release via Space")
        live.wait_for(lambda: live.title_fields().get("burning") == "7", 8.0, "fresh log enrolled as seventh burning member")
        tf7 = live.title_fields()
        live.record("refuel-enrolled", title_fields=tf7)
        end7 = float(tf7.get("end", "0"))
        check("thrown_log_enrolls_as_seventh_member_and_extends_deadline", tf7.get("burning") == "7" and tf7.get("phase") == "Burning" and 1139.9 <= end7 <= 1166.0 and float(tf7.get("bt", "0")) < 570.0,
              f"bt={tf7.get('bt')} burning={tf7.get('burning')} ash={tf7.get('ash')} end={tf7.get('end')}")
        extended_end = end7

        # after the original 600 s deadline: originals consumed, fresh log alone keeps Burning
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= 606.0, 25.0, "burn clock passes the original 600 s deadline")
        tf605 = live.title_fields()
        live.record("past-600", title_fields=tf605)
        check("fire_stays_burning_past_original_600s_deadline", tf605.get("phase") == "Burning" and float(tf605.get("bt", "0")) > 600.0 and tf605.get("burning") == "1" and tf605.get("ash") == "6"
              and abs(float(tf605.get("end", "0")) - extended_end) < 0.05,
              f"bt={tf605.get('bt')} phase={tf605.get('phase')} burning={tf605.get('burning')} ash={tf605.get('ash')} end={tf605.get('end')}")
        live.f12_shot("live-10-refueled-past-600s.png")
        therm10, fire10 = live.f12_thermals("live-10-refueled-past-600s.png")
        live.record("past-600-f12", fire=fire10)
        fresh_id = int(id4)
        old_ids = [10, 11, 12, 13, 14, 15]
        old_ok = len([i for i in old_ids if i in therm10 and therm10[i]["consumed"] and not therm10[i]["member"] and therm10[i]["burn"] >= 0.9999]) == 6
        fresh_ok = fresh_id in therm10 and therm10[fresh_id]["member"] and not therm10[fresh_id]["consumed"] and therm10[fresh_id]["heat"] > 0.8 and therm10[fresh_id]["burn"] > 0.05
        check("past_600s_original_six_are_ash_and_fresh_log_is_the_only_live_member",
              old_ok and fresh_ok and fire10.get("burning") == 1 and fire10.get("consumed") == 6 and fire10.get("flames", 0) > 0 and fire10.get("roots", 0) > 0 and fire10.get("fuelEnd", 0) > 1139.0,
              f"old6_ok={old_ok} fresh={therm10.get(fresh_id)} fire={fire10}")

        # ---------------- second burnout at the refueled batch's own deadline (~1140 s clock) ----------------
        live.wait_for(lambda: "phase=BurnedOut" in live.title(), 45.0, "extended batch reaches BurnedOut")
        time.sleep(0.15)
        live.f12_shot("live-11-burned-out-extended.png")
        tb = live.title_fields()
        bt_out2 = float(tb.get("bt", "0"))
        live.record("burned-out-extended", title_fields=tb)
        # the log spends a few combustion seconds in flight / warming before its clock advances:
        # at the test acceleration (24x, 0.4 s clock per physics step) the burn clock at burnout is
        # slightly larger than the continuously-hot projection FuelEndTime().
        check("extended_batch_burns_out_at_its_own_refueled_deadline", "phase=BurnedOut" in live.title() and tb.get("burning") == "0" and tb.get("ash") == "7" and bt_out2 >= extended_end - 0.05 and (bt_out2 - extended_end) <= 8.0 and float(tb.get("embers", "0")) > 0.5,
              f"bt={bt_out2:.2f} fuelEnd={extended_end:.2f} delta={bt_out2 - extended_end:.2f} ash={tb.get('ash')} embers={tb.get('embers')}")
        therm11, fire11 = live.f12_thermals("live-11-burned-out-extended.png")
        check("burned_out_f12_shows_seven_consumed_burn1_members_and_no_flames",
              len([1 for v in therm11.values() if v["consumed"] and v["burn"] >= 0.9999 and not v["member"]]) == 7 and fire11.get("burning") == 0 and fire11.get("flames") == 0 and fire11.get("roots") == 0,
              f"consumed={sum(1 for v in therm11.values() if v['consumed'])} fire={fire11}")

        # ---------------- rekindle from BurnedOut: pick a spare from the rack (hero framing), throw onto warm embers ----------------
        id5 = live.pick_from_rack_hero()
        tfp5 = live.title_fields()
        check("rack_still_pickable_after_burned_out", id5 not in ("0", "", id4, "11", "10", "12") and tfp5.get("phase") == "BurnedOut" and tfp5.get("held") == id5,
              f"picked id={id5} phase={tfp5.get('phase')}")
        live.aim_to(0.10, 0.05, timeout=4.0)
        live.press(VK_RIGHT, 12)
        live.press(VK_DOWN, 1)
        time.sleep(0.15)
        live.f12_shot("live-11b-rekindle-aimed.png")
        tf5aim = live.title_fields()
        check("holding_after_burned_out_stays_in_burned_out_until_throw_lands", tf5aim.get("held") == id5 and tf5aim.get("phase") == "BurnedOut" and tf5aim.get("aim") == "(0.100,0.050)",
              f"held={tf5aim.get('held')} phase={tf5aim.get('phase')} aim={tf5aim.get('aim')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "rekindle release via Space")
        live.wait_for(lambda: "phase=Burning" in live.title() and live.title_fields().get("burning") == "1", 6.0, "BurnedOut rekindles to Burning with the fresh log")
        tfrek = live.title_fields()
        bt_rek = float(tfrek.get("bt", "0"))
        live.record("rekindled", title_fields=tfrek)
        check("throwing_onto_warm_embers_rekindles_and_keeps_the_burn_clock", "phase=Burning" in live.title() and tfrek.get("burning") == "1" and tfrek.get("ash") == "7"
              and bt_rek >= bt_out2 - 0.05 and bt_rek <= bt_out2 + 2.0 and float(tfrek.get("end", "0")) > bt_out2 + 599.0,
              f"bt {bt_out2:.2f} -> {bt_rek:.2f} burning={tfrek.get('burning')} ash={tfrek.get('ash')} end={tfrek.get('end')}")
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= bt_rek + 27.0, 12.0, "rekindled burn clock advances 27 s")
        live.f12_shot("live-12-rekindled.png")
        tf12 = live.title_fields()
        therm12, fire12 = live.f12_thermals("live-12-rekindled.png")
        live.record("rekindled-f12", fire=fire12)
        fresh5 = therm12.get(int(id5), {})
        ash_before_rekindle = old_ids + [int(id4)]
        old_still = sum(1 for i in ash_before_rekindle if i in therm12 and therm12[i]["consumed"] and therm12[i]["burn"] >= 0.9999 and not therm12[i]["member"])
        check("rekindled_log_heats_and_burns_while_old_ash_is_not_resurrected",
              "phase=Burning" in live.title() and tf12.get("burning") == "1" and tf12.get("ash") == "7" and fresh5.get("member") and fresh5.get("heat", 0) > 0.8 and fresh5.get("burn", 0) > 0.03
              and old_still == 7 and int(id4) in therm12 and therm12[int(id4)]["consumed"] and fire12.get("flames", 0) > 0 and fire12.get("fuelEnd", 0) > bt_out2 + 599.0,
              f"fresh={fresh5} old_still_consumed={old_still} fire={fire12}")
        live.wait_for(lambda: "phase=BurnedOut" in live.title(), 45.0, "rekindled batch reaches BurnedOut")
        time.sleep(0.15)
        live.f12_shot("live-13-burned-out-after-rekindle.png")
        treq = live.title_fields()
        bt_out3 = float(treq.get("bt", "0"))
        live.record("burned-out-after-rekindle", title_fields=treq)
        check("rekindled_batch_burns_out_after_its_own_ten_minute_horizon", "phase=BurnedOut" in live.title() and treq.get("burning") == "0" and treq.get("ash") == "8" and 598.5 <= (bt_out3 - bt_rek) <= 609.0
              and bt_out3 >= float(treq.get("end", "0")) - 0.05 and (bt_out3 - float(treq.get("end", "0"))) <= 8.0,
              f"bt burnedOut {bt_out2:.2f} -> rekindle~{bt_rek:.2f} -> final {bt_out3:.2f} (delta {bt_out3 - bt_rek:.2f})")
        therm13, fire13 = live.f12_thermals("live-13-burned-out-after-rekindle.png")
        check("second_burnout_has_eight_terminal_ash_logs_and_no_fire_sources",
              len([1 for v in therm13.values() if v["consumed"] and v["burn"] >= 0.9999 and not v["member"]]) == 8 and fire13.get("burning") == 0 and fire13.get("flames") == 0 and fire13.get("roots") == 0,
              f"consumed={sum(1 for v in therm13.values() if v['consumed'])} fire={fire13}")

        # ---------------- R resets the whole world ----------------
        live.key(VK_R)
        live.wait_title("phase=Gathering", 5.0, "reset to Gathering")
        live.wait_title("asleep=15/15", 5.0, "reset world settled")
        time.sleep(0.2)
        live.f12_shot("live-14-after-reset.png")
        rst = live.f12_poses("live-14-after-reset.png")
        rtf = live.title_fields()
        check("R_resets_to_fresh_15_log_world", "placed=0/3" in live.title() and len(rst) == 15 and all(p["sleeping"] for p in rst.values()) and rtf.get("burning") == "0" and rtf.get("ash") == "0" and float(rtf.get("bt", "9")) < 0.05,
              live.title())
    except Exception as e:  # noqa: BLE001
        ok = False
        checks.append({"name": "exception", "pass": False, "detail": str(e)})
        print("[FAIL] exception:", e)
        try:
            live.f12_shot("live-error-state.png")
        except Exception:  # noqa: BLE001
            pass
    finally:
        rc = live.close()
        # copy executable log
        try:
            data = live.read_log()
            (logdir / "live-e2e-exe.log").write_text(data, encoding="utf-8")
        except Exception:  # noqa: BLE001
            pass
        summary = {"result": "PASS" if ok else "FAIL", "exitCode": rc, "exe": live.exe, "args": {"width": args.width, "height": args.height, "seed": args.seed, "uncapped": bool(args.uncapped), "burnScale": args.burn_scale,
                   "cwd": live.cwd, "strip_env": bool(args.strip_env), "env_overrides": extra_env, "slow_software": slow},
                   "checks": checks, "steps": live.steps, "pass": sum(1 for c in checks if c["pass"]), "fail": sum(1 for c in checks if not c["pass"])}
        (outdir / "live-e2e.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
        print(f"\nLIVE E2E RESULT: {summary['result']} pass={summary['pass']} fail={summary['fail']} exit={rc}")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

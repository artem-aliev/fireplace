"""Firelight v0.4 — live native E2E through posted Win32 messages.

Drives the real Firelight.exe window (title prefix "Firelight v0.4 |")
with PostMessage only
(WM_MOUSEMOVE / WM_LBUTTONDOWN / WM_KEYDOWN / F12): pick a log from the 3D rack,
move it with the mouse over the horizontal hold plane, rotate it with the arrow
keys, throw it into the hearth, repeat until ReadyToIgnite, ignite with Space,
then exercise the mass-sized burn mechanics in real time:

  * each log's full-burn duration is fixed at enrollment from its pristine Jolt
    wood mass: clamp(600 s * (m / 0.80 kg)^0.60, 240 s, 960 s).  Only the 0.80 kg
    reference piece keeps the ten-minute horizon.  The scripted first six
    (ids 10-15) span ~365.3 s (kindling id 10) .. ~791.8 s (half-split id 14),
    so the batch burns out one by one and overall BurnedOut is at ~792 s.
    To keep this E2E bounded the exe is started with the test-only env
    FIRELIGHT_BURN_SCALE (default here: 24 -> ~792 combustion seconds in ~33 s
    of real time; physics dt and rendering stay unchanged).  The native
    selftest verifies the unaccelerated default horizons and the exact 600 s
    reference.
  * refuel while Burning: during the hero close-up the rack stays pickable at
    its visible right-edge sliver; picking switches the session back to the wide
    framing for aiming.  At the ~540 s checkpoint the kindling (365 s) and the
    lighter quarter ash (530 s) of the initial six are already ash.  The
    refuelling spare adds ITS OWN bornAt + duration horizon.
  * after the extended batch burns out, the hot ember bed rekindles when another
    spare is thrown in; the burn clock resumes (never resets) and the new log
    burns for its own horizon.
  * cold-embers non-rekindle, per-log finish order, reference 600 s and the
    clamp/power-law mapping are native-selftest checks (they need many simulated
    minutes, not real-time waiting).

v0.2 gameplay additions exercised here on the real window:
  * POINT-SELECT: a spare is chosen by pointing at its visible hull.  The
    posted WM_MOUSEMOVE makes the game raycast the live convex hulls and report
    the hovered id (`hover=` in the title / "hover: spare id=.." in the log);
    WM_LBUTTONDOWN picks exactly that id (single click, no default-top pick).
    Three DIFFERENT pieces are picked for the first fire by pointing at each.
  * R REFILL: after the final burn-out R no longer resets the world.  It must
    keep phase=BurnedOut, the paused burn clock, the terminal ash of the three
    hearth-origin logs and their embers while reviving the spent rack-origin
    logs into a full 12-log rack.  The test then lays a NEW fire in the cold
    hearth (3 point-picked spare logs -> ReadyToIgnite -> Space -> Burning),
    presses R again while that fire burns (all clocks/burning state survive)
    and verifies the world was never reset.

Portable additions: --exe/--cwd select the isolated exe and its
arbitrary start directory; --strip-env/--env control its environment; --slow-software scales the wait
timeouts and tolerances for the slow WARP software rasterizer (set FIRELIGHT_FORCE_WARP=1 with --env).
The driver starts the shell in an explicit windowed client (--windowed WxH):
the GUI itself defaults to borderless fullscreen.

Usage:
    py -3.12 tests/live_e2e.py [--outdir DIR] [--width 1440 --height 810] [--burn-scale 24]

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
TITLE_PREFIX = "Firelight v0.4 |"

# Measured pristine full-burn durations (combustion-clock seconds, unaccelerated
# default FIRELIGHT_BURN_SCALE=1) of the 15 shipped logs:
#   duration = clamp(600 * (pristine_hull_mass_kg / 0.80)^0.60, 240, 960).
# Reproduced by the native selftest; used here only to derive per-log deadlines.
LOG_BURN_DURATION = {
    1: 369.60, 2: 369.92, 3: 811.58, 4: 579.79, 5: 566.71,
    6: 812.49, 7: 364.18, 8: 823.61, 9: 540.99, 10: 365.28,
    11: 585.50, 12: 530.39, 13: 547.45, 14: 791.83, 15: 773.71,
}

# [stage14 wood niche] World-space centres of the twelve rack spares in the
# wide framing (metres; initial settled RACK layout measured by
# experiments/stage14-niche/tests/rack_niche_probe.cpp on the niche world:
# three thick shelves inside the recess, cx=1.11, shelf tops 0.19/0.3255/0.4605,
# z back -0.52, shelf front -0.02).  The driver projects them through the same
# wide camera replica as the renderer, so it can steer the pointer at a chosen
# unused spare id instead of always hitting the first hull the hero-sliver
# probe happens to find.  After R refill the rack is re-seated at its canonical
# pose and settles; the hull radius is large compared with the few-mm shift.
RACK_SPARE_WORLD = {
    1: (0.8521, 0.2055, -0.2908), 2: (0.9720, 0.2056, -0.2830), 3: (1.1032, 0.2113, -0.2693),
    4: (1.2545, 0.2147, -0.2843), 5: (1.3728, 0.2136, -0.2789), 6: (0.9227, 0.3474, -0.2712),
    7: (1.0410, 0.3377, -0.2696), 8: (1.1659, 0.3483, -0.2980), 9: (1.3207, 0.3472, -0.2875),
    10: (0.9825, 0.4758, -0.3023), 11: (1.1214, 0.4850, -0.2675), 12: (1.2523, 0.4833, -0.3095),
}
# [stage14 wood niche] wide-camera logical (1600x900) pins of the top row on
# the new top shelf: top-middle id 11, top-left id 10, top-right id 12.
NICHE_TOP11_PX = (1164.6, 419.3)
NICHE_TOP10_PX = (1070.0, 421.9)
NICHE_TOP12_PX = (1241.0, 417.3)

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
                 cwd: str | None = None, strip_env: bool = False, extra_env: dict | None = None, slow_software: bool = False, lang: str = "ru"):
        self.outdir, self.logdir = outdir, logdir
        self.exe = str(Path(exe or EXE).resolve())
        self.uncapped = bool(uncapped)
        self.burn_scale = float(burn_scale)
        self.cwd = str(cwd or WORKSPACE)
        self.slow = bool(slow_software)
        self.strip_env = bool(strip_env)
        # [i18n] This E2E path keeps the accepted Russian-expectation HUD; pass an
        # explicit --lang ru so it is independent of the CI host's Windows UI
        # language (the automatic default is en on a non-Russian host).
        self.lang = str(lang)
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
        # The interactive GUI defaults to borderless fullscreen; drive tests in
        # an explicit fixed-size windowed client via --windowed WxH.
        self.proc = subprocess.Popen([self.exe, "--windowed", f"{width}x{height}", "--log", str(self.log), "--f12", str(self.f12), "--seed", str(seed), "--lang", self.lang] + (["--uncapped"] if self.uncapped else []),
                                     cwd=self.cwd, env=env)
        # [polish] wide framing = FinalRenderer kCamWide (az 2, el 15,
        # zoom 0.86, logical offset 46.5396 / 218.5090).  All picking and aiming
        # happens in this framing; the fire-hero close-up is only used while
        # Burning/BurnedOut (no mouse ray needed there).
        self.cam = Cam(az=2.0, el=15.0, dist=2.0, fov=31.0, tx=0.46, ty=0.25, zoom=0.86, offx=46.5396, offy=218.5090)
        # [burn] fire hero preset (FinalRenderer kCamFireHero): Burning /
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
        self.last_hero_hover = 0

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
        # The game takes the foreground after its splash (v0.2 focus handoff),
        # so a real cursor resting over the new window can generate genuine
        # WM_MOUSEMOVE messages that compete with the posted synthetic pointer
        # moves below (observed as an aim_to result being overwritten).  Park
        # the real cursor on an empty desktop corner outside the explicit
        # --windowed client; the driver then relies purely on posted input.
        try:
            user32.SetCursorPos(8, 8)
        except Exception:  # noqa: BLE001
            pass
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
        """[gameplay] kept for compatibility: point at the top-middle spare."""
        return self.pick_logical_at(*NICHE_TOP11_PX)[0]

    def hover_at(self, lx: float, ly: float, tries: int = 4) -> int:
        """Post WM_MOUSEMOVE and read the hovered spare id from the title.

        The reading must be stable across two samples 35 ms apart: moving the
        pointer into the Burning/BurnedOut rack sliver makes the live view
        zoom out to the wide framing (rack focus), which changes the camera and
        therefore the hovered hull under the same pixel once.  A re-post makes
        the raycast consistent with the framing actually presented.  Returns 0
        when the pixel consistently misses a pickable spare hull.
        """
        px, py = self.logical_to_client(lx, ly)
        misses = 0
        for _ in range(tries):
            self.move_client(px, py)
            time.sleep(0.055)
            h1 = self.title_fields().get("hover", "0")
            time.sleep(0.035)
            h2 = self.title_fields().get("hover", "0")
            if h1 == h2 and h1 not in ("0", ""):
                return int(h1)
            if h1 == h2 == "0":
                misses += 1
                if misses >= 2:
                    return 0
        return 0

    def pick_logical_at(self, lx: float, ly: float):
        """[gameplay] point at a spare hull (logical px), click it, and verify
        the picked id equals the hovered id reported by the game."""
        before = self.title_fields().get("held", "0")
        hv = self.hover_at(lx, ly)
        self.click_logical(lx, ly)
        self.wait_for(lambda: self.title_fields().get("held", "0") not in ("0", before), 6.0, "log picked (held != 0)")
        self.wait_for(lambda: "after pick: phase=" in self.read_log(), 4.0, "pick log line")
        f = self.title_fields()
        hid = f.get("held", "?")
        self.record("pick_point", held=hid, hover=hv, logical=[round(lx, 1), round(ly, 1)])
        return hid, hv

    def pick_from_rack_hero(self, avoid=None) -> str:
        """[burn] Pick a spare while Burning/BurnedOut (fire-hero framing).
        [gameplay] The hero close-up crops the rack to its right-edge
        sliver.  Reaching for the rack with the pointer (moving into the
        right-edge region of the canvas) makes the LIVE view zoom out to the
        wide rack-focus framing, where every spare hull can be pointed at.
        Point at a visible spare there (hovered id > 0), click, and require
        the picked id to be exactly that hovered spare.

        When `avoid` (a set of spare ids already chosen during the run) is
        given, only a spare id NOT in avoid is accepted: the driver projects
        each unused spare's canonical centre through the wide-camera replica
        and probes those points first, then the legacy candidates and grid.
        This makes the run's point-select coverage genuinely pick more
        distinct spares (and not repeat [9,10,11] after a refill)."""
        avoid = {int(i) for i in (avoid or ())}
        before = self.title_fields().get("held", "0")
        pt = None
        hv = 0
        # 1) move the pointer into the right-edge rack zone -> rack-focus (wide live view)
        self.move_client(*self.logical_to_client(1520.0, 500.0))
        time.sleep(0.16)
        # 2a) targeted probes: canonical centre of each not-yet-used spare,
        # projected with the same wide camera the renderer uses.
        probes = []
        for sid in sorted(RACK_SPARE_WORLD):
            if sid in avoid:
                continue
            try:
                lx, ly = self.cam.project(*RACK_SPARE_WORLD[sid])
            except Exception:  # noqa: BLE001
                continue
            if 380.0 <= lx <= 1590.0 and 80.0 <= ly <= 860.0:
                probes.append((float(lx), float(ly)))
        # 2b) probe-verified WIDE-framing rack points (top/middle/bottom rows), then a sweep fallback.
        # [stage14 wood niche] re-pinned to the new shelves: middle row 9/8/7/6, then bottom 5/4/3/2.
        candidates = [(1280.7, 504.8), (1180.8, 502.2), (1105.8, 511.6), (1031.1, 505.0), (1306.9, 587.7),
                      (1231.7, 585.6), (1139.3, 589.1), (1055.6, 589.7)]

        def probe_points():
            for p in probes:
                yield p
            for p in candidates:
                yield p
            for gy in range(430, 700, 14):
                for gx in range(1040, 1470, 16):
                    yield (float(gx), float(gy))

        for (lx, ly) in probe_points():
            h = self.hover_at(lx, ly)
            if h > 0 and h not in avoid:
                hv, pt = h, (lx, ly)
                break
        if pt is None:
            raise AssertionError(f"no unused spare hull is hoverable after focusing the rack (avoid={sorted(avoid)})")
        lx, ly = pt
        self.click_logical(lx, ly)
        self.wait_for(lambda: self.title_fields().get("held", "0") not in ("0", before), 6.0, "log picked in hero framing (held != 0)")
        self.wait_for(lambda: "after pick: phase=" in self.read_log(), 4.0, "pick log line (hero)")
        f = self.title_fields()
        hid = f.get("held", "?")
        self.last_hero_hover = hv
        self.record("pick_hero", held=hid, hover=hv, avoided=sorted(avoid), phase=f.get("phase"), logical=[round(lx, 1), round(ly, 1)])
        return hid

    def f12_thermals(self, name: str):
        """[burn] Parse the F12 thermal + fire lines emitted by the shot just saved."""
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
    ap.add_argument("--outdir", default=str(ROOT / "reports" / "live" / "hw-scale24"))
    ap.add_argument("--logdir", default=str(ROOT / "reports" / "logs" / "live" / "hw-scale24"))
    ap.add_argument("--width", type=int, default=1440)
    ap.add_argument("--height", type=int, default=810)
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--exe", default="", help="override exe path (default bin/Firelight.exe)")
    ap.add_argument("--uncapped", action="store_true", help="[perf] pass --uncapped (Present(0, ALLOW_TEARING)) to the live exe")
    ap.add_argument("--burn-scale", type=float, default=24.0, help="[burn] FIRELIGHT_BURN_SCALE for the exe under test (default 24: one 600 s batch ~25 s real)")
    ap.add_argument("--cwd", default="", help="start directory for the exe (default workspace; QA uses an arbitrary/empty dir)")
    ap.add_argument("--strip-env", action="store_true", help="launch with only SystemRoot/WINDIR/SystemDrive (+ --env KEY=VALUE); no FIRELIGHT_*, LOCALAPPDATA, TEMP, PATH")
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE", help="extra environment variable for the exe (repeatable)")
    ap.add_argument("--slow-software", action="store_true", help="WARP profile: keep all checks, scale wait timeouts/margins for slow software rendering")
    ap.add_argument("--lang", default="ru", choices=["auto", "ru", "en"], help="[i18n] UI language passed to the exe as --lang (default ru for the Russian-expectation E2E path)")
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
                cwd=(args.cwd or None), strip_env=args.strip_env, extra_env=extra_env, slow_software=slow, lang=args.lang)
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

        # ---------------- throw 1: POINT at the top-middle spare (logical 1228,456), click pick ->
        #                  mouse aim -> 12 RIGHT + 1 DOWN -> click throw --------------------------------
        id1, hv1 = live.pick_logical_at(*NICHE_TOP11_PX)
        check("pick_top_rack_log_id_11", id1 == "11" and hv1 == 11, f"held={id1} hovered={hv1}")
        check("point_select_hover_id_equals_picked_id_11", hv1 == int(id1), f"hovered={hv1} held={id1}")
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
        # [throw] gentle zero-spin drop: the log is held SIDEWAYS over the
        # firebox (yaw 96 = 12 x 8 deg, aim z 0.05) instead of pointing at the camera.
        live.aim_to(0.10, 0.05)
        # [splitwood] The picked log now keeps its real split resting yaw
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

        # ---------------- throw 2: POINT at the top-LEFT spare (logical 1138,456) -> aim (-0.08, 0.05) ->
        #                  12 RIGHT + 2 UP -> SPACE ---------------------------------------------------
        id2, hv2 = live.pick_logical_at(*NICHE_TOP10_PX)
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
        check("second_pick_used_next_spare_log", id2 not in ("0", "11") and id2 == "10" and hv2 == 10, f"held={id2} hovered={hv2} title yaw={tf2.get('yaw')} pitch={tf2.get('pitch')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via Space")
        live.wait_title("placed=2/3 | settled=2 |", 15.0, "second thrown log settled in hearth")
        time.sleep(0.1)
        live.f12_shot("live-05-throw2-landed-settled.png")
        pl2 = live.f12_poses("live-05-throw2-landed-settled.png")
        print("  landed2:", {k: v["pos"] for k, v in pl2.items() if k <= 3})

        # ---------------- throw 3: POINT at the top-RIGHT spare (logical 1318,456) -> aim (-0.08, 0.05) ->
        #                  12 RIGHT + 3 UP -> ENTER ---------------------------------------------------
        id3, hv3 = live.pick_logical_at(*NICHE_TOP12_PX)
        live.aim_to(-0.08, 0.05)
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_UP, 3)
        if slow:
            live.wait_title_change(title_before_arrows, 4.0, "title refresh after throw3 arrows")
        else:
            time.sleep(0.15)
        live.f12_shot("live-06-throw3-aimed.png")
        check("third_pick_used_next_spare_log", id3 not in ("0", "11", id2) and id3 == "12" and hv3 == 12, f"held={id3} hovered={hv3}")
        check("point_select_three_distinct_pointed_spares", len({id1, id2, id3}) == 3 and {hv1, hv2, hv3} == {11, 10, 12},
              f"hovered={[hv1, hv2, hv3]} picked={[id1, id2, id3]}")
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
        # The initial six get per-log mass-sized durations; the projected
        # FuelEndTime at ignition is the heaviest one's horizon (half-split
        # id 14, bornAt 0 -> 791.83 s), not 600 s.
        check("space_ignites_burning_with_accelerated_combustion_clock_and_mass_sized_deadline", "phase=Burning" in live.title() and bt1 > 25.0 and "fuelEnd" not in tfb
              and abs(float(tfb.get("end", "0")) - 791.83) < 0.06,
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
        # At 540 s the kindling id 10 (365.3 s) and the lighter quarter ash
        # id 12 (530.4 s) are already consumed; the other four originals
        # (ash 13, oak 11, half 15, half 14) are still burning at different
        # stages, and the projected deadline is still the heaviest original's
        # 791.83 s.
        check("before_refuel_at_540s_kindling_and_lighter_ash_already_consumed_other_four_alive", "phase=Burning" in live.title() and tf540.get("burning") == "4" and tf540.get("ash") == "2"
              and abs(float(tf540.get("end", "0")) - 791.83) < 0.06 and float(tf540.get("bt", "0")) < 562.0,
              f"bt={tf540.get('bt')} burning={tf540.get('burning')} ash={tf540.get('ash')} end={tf540.get('end')}")
        live.f12_shot("live-09-burning-540s.png")
        # spares already chosen by pointing in this run; every later hero pick
        # asks the driver for an unused id so the aggregate distinct-spare
        # check reflects real, dynamic coverage rather than a fixed probe order.
        used_spare_ids = {int(id1), int(id2), int(id3)}
        id4 = live.pick_from_rack_hero(avoid=used_spare_ids)
        used_spare_ids.add(int(id4))
        live.record("refuel-picked", id=id4, phase=live.title_fields().get("phase"))
        check("rack_still_pickable_while_burning_hero_framing", id4 not in ("0", "", "11", "10", "12") and live.title_fields().get("phase") == "Burning"
              and live.last_hero_hover == int(id4),
              f"picked id={id4} hovered={live.last_hero_hover} title={live.title()}")
        live.aim_to(0.10, 0.05, timeout=4.0)       # the session returns to wide framing while holding
        live.press(VK_RIGHT, 12)
        live.press(VK_DOWN, 1)
        time.sleep(0.15)
        live.f12_shot("live-09b-refuel-aimed.png")
        tfaim = live.title_fields()
        # While the spare is held it is not yet a member; meanwhile the light
        # original quarter ash id 13 finishes at ~547.6 s, so the live original
        # count is 4 just after the pick and 3 from ~548 s on (never 0/1).
        check("holding_during_burning_keeps_fire_state_and_switches_to_wide_aim", tfaim.get("held") == id4 and tfaim.get("phase") == "Burning"
              and tfaim.get("burning") in ("3", "4") and tfaim.get("aim") == "(0.100,0.050)",
              f"held={tfaim.get('held')} aim={tfaim.get('aim')} burning={tfaim.get('burning')} bt={tfaim.get('bt')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "refuel release via Space")
        live.wait_for(lambda: live.title_fields().get("burning") == "4", 8.0, "fresh log enrolled as the fourth live member (3 originals + fresh)")
        tf7 = live.title_fields()
        live.record("refuel-enrolled", title_fields=tf7)
        end7 = float(tf7.get("end", "0"))
        # The refuelling spare (whatever visible hero-sliver id the pointer
        # picked) contributes its own bornAt + mass-sized duration.  Its
        # projected bornAt is end7 - duration; the clock read now is a little
        # after enrollment.
        d4 = LOG_BURN_DURATION[int(id4)]
        bt7 = float(tf7.get("bt", "0"))
        age4 = bt7 - (end7 - d4)
        check("thrown_log_enrolls_as_fourth_live_member_and_extends_deadline_by_its_own_duration",
              tf7.get("burning") == "4" and tf7.get("phase") == "Burning" and bt7 < 585.0 and 0.0 <= age4 <= 15.0
              and end7 >= max(791.83, 0.0) - 1.0 and end7 >= bt7 + d4 - 25.0,
              f"bt={tf7.get('bt')} burning={tf7.get('burning')} ash={tf7.get('ash')} end={tf7.get('end')}")
        extended_end = end7

        # At 605-606 s the two half-split originals (774 s / 792 s) still burn
        # alongside the fresh log: burning=3, ash=4.  Wait until 840 s (past the
        # original batch's ~792 s deadline, before the fresh log's own finish):
        # now the original six are all ash and the fresh log is the ONLY live
        # member.
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= 840.0, 30.0, "burn clock passes the original batch's mass-sized deadline")
        tf605 = live.title_fields()
        live.record("past-original-deadline-840", title_fields=tf605)
        check("fire_stays_burning_past_original_batch_deadline_with_fresh_log_as_only_live_member", tf605.get("phase") == "Burning" and float(tf605.get("bt", "0")) > 792.0 and tf605.get("burning") == "1" and tf605.get("ash") == "6"
              and abs(float(tf605.get("end", "0")) - extended_end) < 0.05,
              f"bt={tf605.get('bt')} phase={tf605.get('phase')} burning={tf605.get('burning')} ash={tf605.get('ash')} end={tf605.get('end')}")
        live.f12_shot("live-10-refueled-only-fresh-at-840s.png")
        therm10, fire10 = live.f12_thermals("live-10-refueled-only-fresh-at-840s.png")
        live.record("past-original-deadline-840-f12", fire=fire10)
        fresh_id = int(id4)
        old_ids = [10, 11, 12, 13, 14, 15]
        old_ok = len([i for i in old_ids if i in therm10 and therm10[i]["consumed"] and not therm10[i]["member"] and therm10[i]["burn"] >= 0.9999]) == 6
        fresh_ok = fresh_id in therm10 and therm10[fresh_id]["member"] and not therm10[fresh_id]["consumed"] and therm10[fresh_id]["heat"] > 0.8 and therm10[fresh_id]["burn"] > 0.05
        check("at_840s_original_six_are_ash_and_fresh_log_is_the_only_live_member",
              old_ok and fresh_ok and fire10.get("burning") == 1 and fire10.get("consumed") == 6 and fire10.get("flames", 0) > 0 and fire10.get("roots", 0) > 0
              and extended_end - 0.6 <= fire10.get("fuelEnd", 0) <= extended_end + 0.6,
              f"old6_ok={old_ok} fresh={therm10.get(fresh_id)} fire={fire10}")

        # ---------------- second burnout at the refueled batch's own deadline (extended_end) ----------------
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
        id5 = live.pick_from_rack_hero(avoid=used_spare_ids)
        used_spare_ids.add(int(id5))
        tfp5 = live.title_fields()
        check("rack_still_pickable_after_burned_out", id5 not in ("0", "", id4, "11", "10", "12") and tfp5.get("phase") == "BurnedOut" and tfp5.get("held") == id5
              and live.last_hero_hover == int(id5),
              f"picked id={id5} hovered={live.last_hero_hover} phase={tfp5.get('phase')}")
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
        # The rekindled spare (the hero-sliver id the pointer picked) burns for
        # ITS OWN mass-sized duration: deadline = bornAt + its duration.
        d5 = LOG_BURN_DURATION[int(id5)]
        rekindle_end = float(tfrek.get("end", "0"))
        age5 = bt_rek - (rekindle_end - d5)
        check("throwing_onto_warm_embers_rekindles_and_keeps_the_burn_clock", "phase=Burning" in live.title() and tfrek.get("burning") == "1" and tfrek.get("ash") == "7"
              and bt_rek >= bt_out2 - 0.05 and bt_rek <= bt_out2 + 2.0 and 0.0 <= age5 <= 15.0
              and rekindle_end > bt_out2 + d5 - 20.0 and rekindle_end <= bt_rek + d5 + 1.0,
              f"bt {bt_out2:.2f} -> {bt_rek:.2f} burning={tfrek.get('burning')} ash={tfrek.get('ash')} end={tfrek.get('end')} id={id5} duration={d5}")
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
              and old_still == 7 and int(id4) in therm12 and therm12[int(id4)]["consumed"] and fire12.get("flames", 0) > 0
              and rekindle_end - 0.6 <= fire12.get("fuelEnd", 0) <= rekindle_end + 0.6 and fire12.get("fuelEnd", 0) > bt_out2 + 300.0,
              f"fresh={fresh5} old_still_consumed={old_still} fire={fire12}")
        live.wait_for(lambda: "phase=BurnedOut" in live.title(), 45.0, "rekindled batch reaches BurnedOut")
        time.sleep(0.15)
        live.f12_shot("live-13-burned-out-after-rekindle.png")
        treq = live.title_fields()
        bt_out3 = float(treq.get("bt", "0"))
        live.record("burned-out-after-rekindle", title_fields=treq)
        check("rekindled_batch_burns_out_after_its_own_mass_sized_horizon", "phase=BurnedOut" in live.title() and treq.get("burning") == "0" and treq.get("ash") == "8" and d5 - 20.0 <= (bt_out3 - bt_rek) <= d5 + 40.0
              and bt_out3 >= float(treq.get("end", "0")) - 0.05 and (bt_out3 - float(treq.get("end", "0"))) <= 8.0,
              f"bt burnedOut {bt_out2:.2f} -> rekindle~{bt_rek:.2f} -> final {bt_out3:.2f} (delta {bt_out3 - bt_rek:.2f}, id={id5} duration={d5})")
        therm13, fire13 = live.f12_thermals("live-13-burned-out-after-rekindle.png")
        check("second_burnout_has_eight_terminal_ash_logs_and_no_fire_sources",
              len([1 for v in therm13.values() if v["consumed"] and v["burn"] >= 0.9999 and not v["member"]]) == 8 and fire13.get("burning") == 0 and fire13.get("flames") == 0 and fire13.get("roots") == 0,
              f"consumed={sum(1 for v in therm13.values() if v['consumed'])} fire={fire13}")

        # =====================================================================
        # [gameplay] v0.2 gameplay — R reloads the RIGHT-HAND RACK only; it
        # never resets the burning hearth / embers / clocks.  Then point-select
        # three NON-default spares with the mouse, lay a new fire in the cold
        # hearth (ReadyToIgnite -> Space -> Burning) and verify R during that
        # burning phase keeps everything alive and keeps the clock running.
        # =====================================================================
        rtf0 = live.title_fields()
        embers_before_r = float(rtf0.get("embers", "0"))
        bt_before_r = float(rtf0.get("bt", "0"))
        refill_mark = live.read_log().count("refill: rackSpares=")
        live.key(VK_R)
        live.wait_for(lambda: live.read_log().count("refill: rackSpares=") > refill_mark, 5.0, "refill log line")
        live.wait_title("asleep=15/15", 10.0, "recycled rack pile awake->settled")
        time.sleep(0.3)
        live.f12_shot("live-14-after-R-refill.png")
        rst = live.f12_poses("live-14-after-R-refill.png")
        rtherm, rfire = live.f12_thermals("live-14-after-R-refill.png")
        rtf = live.title_fields()
        live.record("after-R-refill", title_fields=rtf, fire=rfire)
        refill_line = [ln for ln in live.read_log().splitlines() if ln.startswith("refill: rackSpares=")][-1]
        consumed_after_r = sorted(i for i, v in rtherm.items() if v["consumed"])
        check("R_after_final_burnout_keeps_phase_clock_embers_and_terminal_ash",
              rtf.get("phase") == "BurnedOut" and rtf.get("burning") == "0" and rtf.get("ash") == "3" and rtf.get("held") == "0"
              and abs(float(rtf.get("bt", "0")) - bt_before_r) < 0.05 and bt_before_r > 900.0 and bt_before_r > bt_out2 + 300.0
              and len(rst) == 15 and all(p["sleeping"] for p in rst.values())
              and consumed_after_r == [13, 14, 15]
              and all(rtherm[i]["burn"] >= 0.9999 and not rtherm[i]["member"] for i in (13, 14, 15))
              and rfire.get("burning") == 0 and rfire.get("flames") == 0 and rfire.get("roots") == 0,
              f"title={live.title()} consumed_after_R={consumed_after_r} fire={rfire} embers_before_R={embers_before_r}")
        check("R_refill_reports_5_recycled_spent_rack_logs_and_a_full_rack_of_12",
              "rackSpares=12" in refill_line and "recycled=5" in refill_line and "keptBurning=0" in refill_line and "ashLeft=0" in refill_line and rtf.get("rack") == "12",
              refill_line[:320])
        recycled_ids = [10, 11, 12, int(id4), int(id5)]
        check("R_refill_revives_rack_origin_ash_as_fresh_spares_and_leaves_hearth_ash_in_place",
              all(i not in rtherm or (not rtherm[i]["consumed"] and rtherm[i]["burn"] < 0.5) for i in recycled_ids)
              and all(rst[i]["pos"][0] > 0.7 and rst[i]["inWorld"] and not rst[i]["held"] for i in range(1, 13))
              and all(-0.46 < rst[i]["pos"][0] < 0.46 for i in (13, 14, 15)),
              f"recycled={recycled_ids} consumed_after_R={consumed_after_r} rack_x={[round(rst[i]['pos'][0], 3) for i in (1, 4, 8, 11)]} ash_x={[round(rst[i]['pos'][0], 3) for i in (13, 14, 15)]}")
        # the warm embers of the just-consumed rack logs were recycled, so only the old (now cold) hearth-origin ash is left
        check("after_R_refill_only_cold_hearth_origin_ash_remains_as_ember_bed", float(rtf.get("embers", "9")) < 0.10 and rtf.get("rack") == "12",
              f"embers={rtf.get('embers')} (cold < 0.10) rack={rtf.get('rack')}")

        # ---- point-select three NON-default spares and lay a new fire on the cold hearth ----
        # R keeps the phase at BurnedOut, so the camera is still the fire-hero close-up:
        # the rack is the visible right-edge sliver.  Point at the hull that is really
        # visible there (hovered id), click it (picked id == hovered id), throw it in;
        # after each throw the view returns to hero and the next visible piece is picked.
        new_ids = []
        cold_attempts = 0
        while len(new_ids) < 3 and cold_attempts < 8:
            cold_attempts += 1
            hid = live.pick_from_rack_hero(avoid=used_spare_ids)
            used_spare_ids.add(int(hid))
            hvh = live.last_hero_hover
            live.aim_to(0.10, 0.05, timeout=4.0)
            live.press(VK_RIGHT, 12)
            live.press(VK_DOWN, 1)
            time.sleep(0.15)
            live.throw("space")
            live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, f"cold-restart throw {hid} released")
            expected = len(new_ids) + 1
            try:
                live.wait_title(f"placed={expected}/3 | settled={expected} |", 12.0, f"cold-restart fresh log {hid} landed+settled")
            except AssertionError:
                # A fresh log may bounce off the cold/heaped ash remnants and
                # come to rest outside the hearth (asleep=15/15, placed stays
                # unchanged).  Recover without resetting anything: R re-seats
                # fresh rack-origin logs that are outside the hearth back onto
                # the rack (keptHearth/ash/clocks untouched), then try another
                # not-yet-selected spare.  This is recorded as an informational
                # retry, not an extra named check, so the suite stays 46 checks.
                tf_retry = live.title_fields()
                if tf_retry.get("placed") != f"{len(new_ids)}/3" or tf_retry.get("held") != "0":
                    raise
                rec_mark = live.read_log().count("refill: rackSpares=")
                live.key(VK_R)
                live.wait_for(lambda: live.read_log().count("refill: rackSpares=") > rec_mark, 5.0, "cold-restart recovery refill log line")
                live.wait_title("asleep=15/15", 10.0, "cold-restart recovery refill settle")
                time.sleep(0.2)
                live.record("cold-restart-retry", failed_id=hid, title=live.title())
                continue
            new_ids.append(hid)
            check(f"point_select_cold_restart_pick_{len(new_ids)}_is_the_hovered_hero_sliver_spare", hid not in ("0", "") and int(hid) == hvh and hvh > 0,
                  f"hovered={hvh} held={hid} phase={live.title_fields().get('phase')} attempts={cold_attempts}")
            time.sleep(0.15)
        if len(new_ids) != 3:
            raise AssertionError(f"cold-restart could not place 3 fresh logs after {cold_attempts} attempts (placed={new_ids})")
        live.wait_title("phase=ReadyToIgnite", 8.0, "cold hearth: 3 fresh settled logs reopen ignition")
        trdy = live.title_fields()
        live.record("cold-restart-ready", title_fields=trdy)
        check("cold_restart_three_pointed_fresh_logs_open_ignition_again_after_R",
              trdy.get("phase") == "ReadyToIgnite" and trdy.get("placed") == "3/3" and trdy.get("settled") == "3" and trdy.get("rack") == "9"
              and trdy.get("burning") == "0" and trdy.get("ash") == "3" and abs(float(trdy.get("bt", "0")) - bt_before_r) < 0.05,
              f"title={live.title()} fresh_ids={new_ids}")
        live.f12_shot("live-15-cold-restart-ready.png")
        trtherm, trfire = live.f12_thermals("live-15-cold-restart-ready.png")
        check("cold_restart_f12_keeps_old_ash_terminal_and_counts_only_3_consumed",
              sorted(i for i, v in trtherm.items() if v["consumed"]) == [13, 14, 15] and trfire.get("burning") == 0
              and all((int(i) not in trtherm) or not trtherm[int(i)]["consumed"] for i in new_ids),
              f"consumed={[i for i, v in trtherm.items() if v['consumed']]} fire={trfire} fresh_ids={new_ids} fresh_thermal_lines={[i for i in new_ids if int(i) in trtherm]}")
        live.key(VK_SPACE)
        live.wait_title("phase=Burning", 5.0, "cold-restart Space ignites the new pile")
        time.sleep(0.35)
        trestart = live.title_fields()
        live.record("cold-restart-burning", title_fields=trestart)
        check("Space_reignites_the_refilled_rack_into_Burning_without_resetting_the_world_clock",
              trestart.get("phase") == "Burning" and trestart.get("burning") == "3" and trestart.get("ash") == "3" and trestart.get("rack") == "9"
              and float(trestart.get("bt", "0")) >= bt_before_r - 0.05
              and bt_before_r + 340.0 <= float(trestart.get("end", "0")) <= bt_before_r + 900.0,
              f"title={live.title()}")
        time.sleep(0.5)
        live.f12_shot("live-16-cold-restart-burning.png")
        tbt = live.title_fields()
        tbtherm, tbfire = live.f12_thermals("live-16-cold-restart-burning.png")
        # [stage12-final/v0.3] Judge the fire by the fresh logs that are really
        # burning after the optional R recovery above, not by the historical
        # pick list. With the thicker coals a previously placed log can roll
        # out of the hearth; R re-seats it without resetting any clock, and a
        # later fresh log takes its place. The first merged live run exposed
        # exactly that: picks were [3,4,5,6] (5 needed recovery), while F12 at
        # burning showed active members [4,5,6], born at the restart clock.
        # This keeps the same intent and gates: three fresh members, each a
        # real heated/non-consumed member born after the old burnout, plus all
        # three old hearth logs consumed/dead and real contact roots/flames.
        active_members = sorted(int(i) for i, v in tbtherm.items() if v.get("member") and not v.get("consumed"))
        fresh_members_heated = (len(active_members) == 3 and
                                all(tbtherm[i]["heat"] > 0.5 and not tbtherm[i]["consumed"]
                                    and float(tbtherm[i].get("born", -1.0)) >= bt_before_r - 0.001
                                    for i in active_members))
        check("new_fire_on_refilled_rack_heats_real_fresh_logs_while_old_ash_stays_dead",
              tbt.get("phase") == "Burning" and tbfire.get("burning") == 3 and tbfire.get("consumed") == 3 and tbfire.get("roots", 0) > 0
              and fresh_members_heated
              and all(i in tbtherm and tbtherm[i]["consumed"] and tbtherm[i]["burn"] >= 0.9999 and not tbtherm[i]["member"] for i in (13, 14, 15)),
              f"fire={tbfire} active_members={active_members} historical_new_ids={new_ids} "
              f"fresh={ {i: {k: tbtherm.get(i, {}).get(k) for k in ('member','consumed','heat','burn','born')} for i in sorted(set(active_members) | {int(x) for x in new_ids})} }")

        # ---- R while this new fire is burning: clocks, burning logs and embers survive ----
        tb_r = live.title_fields()
        bt_b = float(tb_r.get("bt", "0"))
        refill_mark2 = live.read_log().count("refill: rackSpares=")
        live.key(VK_R)
        live.wait_for(lambda: live.read_log().count("refill: rackSpares=") > refill_mark2, 5.0, "refill log line during fire 3")
        time.sleep(0.45)
        tb_a = live.title_fields()
        refill_line2 = [ln for ln in live.read_log().splitlines() if ln.startswith("refill: rackSpares=")][-1]
        live.record("R-during-burning", title_fields=tb_a, refill=refill_line2[:260])
        bt_a = float(tb_a.get("bt", "0"))
        check("R_during_burning_keeps_fire_embers_clocks_and_rack_state_intact",
              tb_a.get("phase") == "Burning" and tb_a.get("burning") == "3" and tb_a.get("ash") == "3" and tb_a.get("rack") == "9"
              and bt_b > bt_before_r and bt_a >= bt_b and bt_a < bt_b + 90.0
              and "rackSpares=9" in refill_line2 and "recycled=0" in refill_line2 and "keptBurning=3" in refill_line2 and "unchanged=1" in refill_line2,
              f"bt {bt_b:.2f} -> {bt_a:.2f} (paused at {bt_before_r:.2f}); refill={refill_line2[:220]}")
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= bt_a + 24.0, 10.0, "third fire's clock keeps advancing after R")
        tb_b2 = live.title_fields()
        check("third_fire_keeps_burning_after_R_with_real_contact_roots_and_flames",
              tb_b2.get("phase") == "Burning" and tb_b2.get("burning") == "3" and tb_b2.get("ash") == "3" and float(tb_b2.get("bt", "0")) > bt_a,
              f"bt {bt_a:.2f} -> {tb_b2.get('bt')} burning={tb_b2.get('burning')} ash={tb_b2.get('ash')}")
        selected = {id1, id2, id3, id4, id5} | set(new_ids)
        non_default = {i for i in selected if i != "11"}
        check("point_select_over_the_run_chose_many_distinct_spares_by_hover_raycast",
              len(selected) >= 6 and len(non_default) >= 5 and all(x not in ("0", "") for x in selected),
              f"distinct_point_selected_ids={sorted(selected, key=int)} non_default_excluding_11={len(non_default)}")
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

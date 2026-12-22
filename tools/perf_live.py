"""Firelight Stage IV-perf - idle live FPS / profile driver.

Launches the game exe, waits for the interactive window, lets it run undisturbed
for N seconds, optionally grabs the real on-screen window contents, then asks the
window to close with WM_CLOSE and prints every heartbeat / profile line.

Usage (bundled python with Pillow, or py -3.12 without --capture):
  python tools/perf_live.py --exe bin/FirelightStage5Candidate.exe --width 1440 --height 810 \
      --seconds 16 --log reports/stage4-perf/logs/x.log [--profile] [--uncapped] [--capture out.png]
"""
from __future__ import annotations

import argparse
import ctypes
import os
import subprocess
import sys
import time
from ctypes import wintypes as wt
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
TITLE_PREFIX = "FirelightStage5 Candidate |"
user32 = ctypes.WinDLL("user32", use_last_error=True)
WM_CLOSE = 0x0010
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.PostMessageW.restype = wt.BOOL
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.restype = ctypes.c_int
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.IsWindowVisible.restype = wt.BOOL
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.restype = wt.BOOL
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetWindowRect.restype = wt.BOOL
ENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [ENUMPROC, wt.LPARAM]
user32.EnumWindows.restype = wt.BOOL
user32.GetWindowDC.argtypes = [wt.HWND]
user32.GetWindowDC.restype = wt.HDC
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user32.PrintWindow.restype = wt.BOOL
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
gdi32.GetDIBits.restype = ctypes.c_int
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteDC.argtypes = [wt.HDC]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wt.DWORD), ("biWidth", wt.LONG), ("biHeight", wt.LONG), ("biPlanes", wt.WORD), ("biBitCount", wt.WORD),
                ("biCompression", wt.DWORD), ("biSizeImage", wt.DWORD), ("biXPelsPerMeter", wt.LONG), ("biYPelsPerMeter", wt.LONG),
                ("biClrUsed", wt.DWORD), ("biClrImportant", wt.DWORD)]


def print_window(hwnd: int, wr: wt.RECT, path: str) -> None:
    """PW_RENDERFULLCONTENT capture of a window (works even when another window is in front)."""
    from PIL import Image

    w, h = wr.right - wr.left, wr.bottom - wr.top
    hdc = user32.GetWindowDC(hwnd)
    mem = gdi32.CreateCompatibleDC(hdc)
    bmp = gdi32.CreateCompatibleBitmap(hdc, w, h)
    old = gdi32.SelectObject(mem, bmp)
    ok = user32.PrintWindow(hwnd, mem, 2)
    bi = BITMAPINFOHEADER()
    bi.biSize = ctypes.sizeof(bi)
    bi.biWidth, bi.biHeight, bi.biPlanes, bi.biBitCount = w, -h, 1, 32
    buf = ctypes.create_string_buffer(w * h * 4)
    got = gdi32.GetDIBits(mem, bmp, 0, h, buf, ctypes.byref(bi), 0)
    gdi32.SelectObject(mem, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(mem)
    img = Image.frombuffer("RGB", (w, h), buf, "raw", "BGRX", 0, 1)
    img.save(path)
    extrema = img.convert("L").getextrema()
    print(f"PrintWindow ok={ok} GetDIBits={got} saved={path} {img.size} luma-range={extrema}")


def dpi_aware() -> None:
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


def main() -> int:
    global TITLE_PREFIX
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "bin" / "FirelightStage5Candidate.exe"))
    ap.add_argument("--width", type=int, default=1440)
    ap.add_argument("--height", type=int, default=810)
    ap.add_argument("--seconds", type=float, default=16.0)
    ap.add_argument("--warmup", type=float, default=0.0)
    ap.add_argument("--log", default=str(ROOT.parents[1] / "reports" / "stage5-final" / "logs" / "idle-live.log"))
    ap.add_argument("--title-prefix", default=TITLE_PREFIX,
                    help="window title prefix; use 'FirelightStage4 Final |' for the baseline/perf prototype exes")
    ap.add_argument("--profile", action="store_true")
    ap.add_argument("--uncapped", action="store_true")
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--capture", default="")
    ap.add_argument("--extra", nargs=argparse.REMAINDER, default=[])
    args = ap.parse_args()
    TITLE_PREFIX = args.title_prefix
    dpi_aware()
    log = Path(args.log)
    log.parent.mkdir(parents=True, exist_ok=True)
    if log.exists():
        log.unlink()
    env = dict(os.environ)
    if args.profile:
        env["FIRELIGHT_PROFILE"] = "1"
    else:
        env.pop("FIRELIGHT_PROFILE", None)
    cmd = [args.exe, "--width", str(args.width), "--height", str(args.height), "--log", str(log), "--seed", str(args.seed)]
    if args.uncapped:
        cmd.append("--uncapped")
    cmd += list(args.extra)
    proc = subprocess.Popen(cmd, cwd=str(WORKSPACE), env=env)
    hwnd = 0
    end = time.time() + 120.0
    while time.time() < end:
        if proc.poll() is not None:
            raise SystemExit(f"process exited early: {proc.returncode}")
        h = find_window(proc.pid)
        if h and "asleep=15/15" in title_of(h):
            hwnd = h
            break
        time.sleep(0.03)
    if not hwnd:
        proc.kill()
        raise SystemExit("window not found")
    rc = wt.RECT()
    user32.GetClientRect(hwnd, ctypes.byref(rc))
    wr = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(wr))
    print(f"attached hwnd={hwnd} client={rc.right}x{rc.bottom} windowRect=({wr.left},{wr.top},{wr.right},{wr.bottom}) pid={proc.pid}")
    t_attach = time.time()
    time.sleep(max(0.0, args.warmup))
    if args.capture:
        time.sleep(args.seconds)
        try:
            print_window(hwnd, wr, args.capture)
        except Exception as e:  # noqa: BLE001
            print("PrintWindow capture failed:", repr(e))
    else:
        time.sleep(args.seconds)
    try:
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
        code = proc.wait(timeout=20)
    except Exception:  # noqa: BLE001
        proc.kill()
        code = proc.wait(timeout=10)
    print(f"exit code {code}; ran {time.time() - t_attach:.2f}s after attach")
    text = log.read_text(encoding="utf-8", errors="replace")
    for ln in text.splitlines():
        if ln.startswith(("heartbeat:", "profile", "live presentation", "fp env", "error")):
            print(ln)
    return 0


if __name__ == "__main__":
    sys.exit(main())

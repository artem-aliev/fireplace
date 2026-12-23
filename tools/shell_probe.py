"""External Win32 observer for the Firelight v0.2 shell.

Launches an isolated Firelight process, records when its visible top-level
windows actually appear, reads their real Win32 styles/rectangles and captures
the windows with PrintWindow (the splash handles WM_PRINTCLIENT; the visible
desktop is also captured when --screen is given).

All timing is external to the executable and measured from just before
CreateProcess returns (subprocess.Popen).  The tool never calls into gameplay
code: input is posted as WM_* messages to the PID's own window.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import re
import subprocess
import time
from ctypes import wintypes as wt
from pathlib import Path

from PIL import Image, ImageStat

user32 = ctypes.WinDLL("user32", use_last_error=True)
gdi32 = ctypes.WinDLL("gdi32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)

WM_KEYDOWN = 0x0100
WM_KEYUP = 0x0101
WM_SYSKEYDOWN = 0x0104
WM_SYSKEYUP = 0x0105
WM_CLOSE = 0x0010
VK_RETURN = 0x0D
VK_ESCAPE = 0x1B
VK_F11 = 0x7A

GWL_STYLE = -16
GWL_EXSTYLE = -20
WS_POPUP = 0x80000000
WS_CHILD = 0x40000000
WS_CAPTION = 0x00C00000
WS_THICKFRAME = 0x00040000
WS_OVERLAPPEDWINDOW = 0x00CF0000
WS_EX_TOPMOST = 0x00000008
WS_EX_APPWINDOW = 0x00040000
WS_VISIBLE = 0x10000000

ENUMPROC = ctypes.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
user32.EnumWindows.argtypes = [ENUMPROC, wt.LPARAM]
user32.EnumWindows.restype = wt.BOOL
user32.GetWindowThreadProcessId.argtypes = [wt.HWND, ctypes.POINTER(wt.DWORD)]
user32.GetWindowThreadProcessId.restype = wt.DWORD
user32.GetWindowTextW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetWindowTextW.restype = ctypes.c_int
user32.GetClassNameW.argtypes = [wt.HWND, wt.LPWSTR, ctypes.c_int]
user32.GetClassNameW.restype = ctypes.c_int
user32.GetClientRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetClientRect.restype = wt.BOOL
user32.GetWindowRect.argtypes = [wt.HWND, ctypes.POINTER(wt.RECT)]
user32.GetWindowRect.restype = wt.BOOL
user32.IsWindowVisible.argtypes = [wt.HWND]
user32.IsWindowVisible.restype = wt.BOOL
user32.IsIconic.argtypes = [wt.HWND]
user32.IsIconic.restype = wt.BOOL
user32.GetWindowLongPtrW.argtypes = [wt.HWND, ctypes.c_int]
user32.GetWindowLongPtrW.restype = ctypes.c_void_p
user32.PostMessageW.argtypes = [wt.HWND, wt.UINT, wt.WPARAM, wt.LPARAM]
user32.PostMessageW.restype = wt.BOOL
user32.PrintWindow.argtypes = [wt.HWND, wt.HDC, wt.UINT]
user32.PrintWindow.restype = wt.BOOL
user32.GetDC.argtypes = [wt.HWND]
user32.GetDC.restype = wt.HDC
user32.ReleaseDC.argtypes = [wt.HWND, wt.HDC]
user32.ReleaseDC.restype = ctypes.c_int
user32.MonitorFromPoint.argtypes = [wt.POINT, wt.DWORD]
user32.MonitorFromPoint.restype = wt.HMONITOR
user32.GetMonitorInfoW.argtypes = [wt.HMONITOR, ctypes.c_void_p]
user32.GetMonitorInfoW.restype = wt.BOOL

gdi32.CreateCompatibleDC.argtypes = [wt.HDC]
gdi32.CreateCompatibleDC.restype = wt.HDC
gdi32.CreateCompatibleBitmap.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int]
gdi32.CreateCompatibleBitmap.restype = wt.HBITMAP
gdi32.SelectObject.argtypes = [wt.HDC, wt.HGDIOBJ]
gdi32.SelectObject.restype = wt.HGDIOBJ
gdi32.GetDIBits.argtypes = [wt.HDC, wt.HBITMAP, wt.UINT, wt.UINT, ctypes.c_void_p, ctypes.c_void_p, wt.UINT]
gdi32.GetDIBits.restype = ctypes.c_int
gdi32.DeleteObject.argtypes = [wt.HGDIOBJ]
gdi32.DeleteObject.restype = wt.BOOL
gdi32.DeleteDC.argtypes = [wt.HDC]
gdi32.DeleteDC.restype = wt.BOOL
gdi32.BitBlt.argtypes = [wt.HDC, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wt.HDC, ctypes.c_int, ctypes.c_int, wt.DWORD]
gdi32.BitBlt.restype = wt.BOOL


class MONITORINFO(ctypes.Structure):
    _fields_ = [("cbSize", wt.DWORD), ("rcMonitor", wt.RECT), ("rcWork", wt.RECT), ("dwFlags", wt.DWORD)]


def set_dpi_aware() -> None:
    try:
        fn = user32.SetProcessDpiAwarenessContext
        fn.argtypes = [ctypes.c_void_p]
        fn.restype = wt.BOOL
        if fn(ctypes.c_void_p(-4)):
            return
    except Exception:
        pass
    try:
        user32.SetProcessDPIAware()
    except Exception:
        pass


set_dpi_aware()


def primary_monitor() -> dict:
    pt = wt.POINT(0, 0)
    hmon = user32.MonitorFromPoint(pt, 1)  # MONITOR_DEFAULTTOPRIMARY
    mi = MONITORINFO()
    mi.cbSize = ctypes.sizeof(MONITORINFO)
    if hmon and user32.GetMonitorInfoW(hmon, ctypes.byref(mi)):
        rc = mi.rcMonitor
        return {"left": rc.left, "top": rc.top, "right": rc.right, "bottom": rc.bottom,
                "width": rc.right - rc.left, "height": rc.bottom - rc.top,
                "work_width": mi.rcWork.right - mi.rcWork.left, "work_height": mi.rcWork.bottom - mi.rcWork.top}
    return {"left": 0, "top": 0, "right": user32.GetSystemMetrics(0), "bottom": user32.GetSystemMetrics(1),
            "width": user32.GetSystemMetrics(0), "height": user32.GetSystemMetrics(1), "work_width": 0, "work_height": 0}


def _text(hwnd: int, fn) -> str:
    buf = ctypes.create_unicode_buffer(1024)
    fn(hwnd, buf, len(buf))
    return buf.value


def window_info(hwnd: int) -> dict:
    rc = wt.RECT()
    cr = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rc))
    user32.GetClientRect(hwnd, ctypes.byref(cr))
    pid = wt.DWORD(0)
    user32.GetWindowThreadProcessId(hwnd, ctypes.byref(pid))
    style = user32.GetWindowLongPtrW(hwnd, GWL_STYLE) or 0
    ex = user32.GetWindowLongPtrW(hwnd, GWL_EXSTYLE) or 0
    title = _text(hwnd, user32.GetWindowTextW)
    cls = _text(hwnd, user32.GetClassNameW)
    return {
        "hwnd": int(hwnd), "pid": pid.value, "class": cls, "title": title,
        "visible": bool(user32.IsWindowVisible(hwnd)), "minimized": bool(user32.IsIconic(hwnd)),
        "style": style & 0xFFFFFFFF, "exstyle": ex & 0xFFFFFFFF,
        "is_popup": bool(style & WS_POPUP), "has_caption": (style & WS_CAPTION) == WS_CAPTION,
        "has_thickframe": bool(style & WS_THICKFRAME), "is_topmost": bool(ex & WS_EX_TOPMOST),
        "is_appwindow": bool(ex & WS_EX_APPWINDOW),
        "window": [rc.left, rc.top, rc.right, rc.bottom],
        "client": [cr.right, cr.bottom],
        "client_origin_in_window": [cr.left, cr.top],
        "is_splash": cls == "FirelightSplash",
        "is_game": title.startswith("Firelight v0.2 |"),
    }


def visible_windows(pid: int) -> list[dict]:
    found: list[dict] = []

    def cb(hwnd, _lp):
        p = wt.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(hwnd):
            found.append(window_info(hwnd))
        return True

    user32.EnumWindows(ENUMPROC(cb), 0)
    return found


def all_windows(pid: int, visible_only: bool = False) -> list[dict]:
    found: list[dict] = []

    def cb(hwnd, _lp):
        p = wt.DWORD(0)
        user32.GetWindowThreadProcessId(hwnd, ctypes.byref(p))
        if p.value == pid and (not visible_only or user32.IsWindowVisible(hwnd)):
            found.append(window_info(hwnd))
        return True

    user32.EnumWindows(ENUMPROC(cb), 0)
    return found


def _hbitmap_to_image(memdc, bmp, w: int, h: int) -> Image.Image | None:
    bmi = (ctypes.c_byte * 44)()
    # BITMAPINFOHEADER (little-endian fields)
    ctypes.cast(bmi, ctypes.POINTER(wt.DWORD))[0] = 40
    ctypes.cast(bmi, ctypes.POINTER(wt.LONG))[1] = w
    ctypes.cast(bmi, ctypes.POINTER(wt.LONG))[2] = -h
    ctypes.cast(bmi, ctypes.POINTER(wt.WORD))[6] = 1
    ctypes.cast(bmi, ctypes.POINTER(wt.WORD))[7] = 32
    buf = ctypes.create_string_buffer(w * h * 4)
    lines = gdi32.GetDIBits(memdc, bmp, 0, h, buf, bmi, 0)
    if lines != h:
        return None
    return Image.frombuffer("RGBA", (w, h), buf.raw, "raw", "BGRA", 0, 1).convert("RGB")


def capture_printwindow(hwnd: int) -> Image.Image | None:
    rc = wt.RECT()
    user32.GetWindowRect(hwnd, ctypes.byref(rc))
    w, h = rc.right - rc.left, rc.bottom - rc.top
    if w < 1 or h < 1:
        return None
    screen_dc = user32.GetDC(0)
    memdc = gdi32.CreateCompatibleDC(screen_dc)
    bmp = gdi32.CreateCompatibleBitmap(screen_dc, w, h)
    old = gdi32.SelectObject(memdc, bmp)
    ok = user32.PrintWindow(hwnd, memdc, 2)  # PW_RENDERFULLCONTENT
    img = _hbitmap_to_image(memdc, bmp, w, h) if ok else None
    gdi32.SelectObject(memdc, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(memdc)
    user32.ReleaseDC(0, screen_dc)
    return img


def capture_desktop(rect: list[int]) -> Image.Image | None:
    x, y, r, b = rect
    w, h = r - x, b - y
    if w < 1 or h < 1:
        return None
    screen_dc = user32.GetDC(0)
    memdc = gdi32.CreateCompatibleDC(screen_dc)
    bmp = gdi32.CreateCompatibleBitmap(screen_dc, w, h)
    old = gdi32.SelectObject(memdc, bmp)
    ok = gdi32.BitBlt(memdc, 0, 0, w, h, screen_dc, x, y, 0x40000000 | 0x00CC0020)  # CAPTUREBLT|SRCCOPY
    img = _hbitmap_to_image(memdc, bmp, w, h) if ok else None
    gdi32.SelectObject(memdc, old)
    gdi32.DeleteObject(bmp)
    gdi32.DeleteDC(memdc)
    user32.ReleaseDC(0, screen_dc)
    return img


def capture_printwindow_settled(hwnd: int, attempts: int = 4, delay_s: float = 0.025) -> Image.Image | None:
    """PrintWindow can race the first DWM composition of a just-shown top-level
    window.  Retry a few times when the returned surface is completely black."""
    img = None
    for i in range(attempts):
        img = capture_printwindow(hwnd)
        if img is not None and max(ImageStat.Stat(img).mean) > 1.0:
            return img
        if i + 1 < attempts:
            time.sleep(delay_s)
    return img


def save_image(img: Image.Image | None, path: Path) -> dict | None:
    if img is None:
        return None
    path.parent.mkdir(parents=True, exist_ok=True)
    img.save(path, "PNG", optimize=False)
    return {"path": str(path.resolve()), "size": list(img.size),
            "mean_rgb": [round(v, 2) for v in ImageStat.Stat(img).mean]}


def post_key(hwnd: int, vk: int, alt: bool = False) -> None:
    if alt:
        ldown = 0x20000001
        lup = 0xC0000001
        user32.PostMessageW(hwnd, WM_SYSKEYDOWN, vk, ldown)
        user32.PostMessageW(hwnd, WM_SYSKEYUP, vk, lup)
    else:
        user32.PostMessageW(hwnd, WM_KEYDOWN, vk, 0x00000001)
        user32.PostMessageW(hwnd, WM_KEYUP, vk, 0xC0000001)


def read_text(path: Path) -> str:
    try:
        return path.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return ""


def wait_log(path: Path, needle: str, proc: subprocess.Popen, timeout: float, count: int = 1) -> str:
    end = time.perf_counter() + timeout
    while time.perf_counter() < end:
        txt = read_text(path)
        if txt.count(needle) >= count:
            return txt
        if proc.poll() is not None:
            txt = read_text(path)
            if txt.count(needle) >= count:
                return txt
            raise RuntimeError(f"process exited ({proc.returncode}) waiting for {needle!r}; log tail:\n{txt[-2000:]}")
        time.sleep(0.02)
    raise TimeoutError(f"timeout waiting for {needle!r}; log tail:\n{read_text(path)[-2000:]}")


def kill_owned(proc: subprocess.Popen) -> None:
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=3)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=3)


def observe_launch(exe: str | Path, args: list[str], outdir: str | Path, *, timeout: float = 120.0,
                   close: str = "esc", env: dict | None = None, screen: bool = False,
                   capture_milestones: bool = True, cwd: str | None = None) -> dict:
    """Launch once and return a JSON-serialisable observation record."""
    exe = str(Path(exe).resolve())
    outdir = Path(outdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    child_env = os.environ.copy()
    child_env.update(env or {})
    argv = [exe] + [str(a) for a in args]
    launch_wall = time.time()
    proc = subprocess.Popen(argv, cwd=cwd, env=child_env)
    t0 = time.perf_counter()
    record: dict = {"exe": exe, "args": [str(a) for a in args], "pid": proc.pid,
                    "launch_unix": round(launch_wall, 3), "primary_monitor": primary_monitor(),
                    "first_visible": {}, "windows": {}, "timeline": [], "captures": [],
                    "log_path": None}
    log_path = None
    for i, a in enumerate(args):
        if a == "--log" and i + 1 < len(args):
            log_path = Path(args[i + 1])
            record["log_path"] = str(log_path)
    log_path = log_path if log_path is not None else None
    seen: set[tuple[int, str]] = set()
    statuses_shot: set[str] = set()
    main_hwnd = 0
    try:
        while time.perf_counter() - t0 < timeout:
            elapsed = time.perf_counter() - t0
            now = time.perf_counter()
            if proc.poll() is not None:
                record["early_exit"] = proc.returncode
                break
            wins = visible_windows(proc.pid)
            for wi in wins:
                key = (wi["hwnd"], wi["class"])
                if key not in seen:
                    seen.add(key)
                    wi = dict(wi)
                    wi["first_seen_s"] = round(elapsed, 4)
                    record["windows"][f"{wi['class']}@{wi['hwnd']}"] = wi
                    record["timeline"].append({"event": "visible", "t_s": round(elapsed, 4), **wi})
                    if wi["is_splash"]:
                        record["first_visible"].setdefault("splash", {"t_s": round(elapsed, 4), "hwnd": wi["hwnd"]})
                    if wi["is_game"]:
                        record["first_visible"].setdefault("game", {"t_s": round(elapsed, 4), "hwnd": wi["hwnd"]})
                    if wi["is_game"]:
                        main_hwnd = wi["hwnd"]
                    label = "splash-first" if wi["is_splash"] else ("game-first" if wi["is_game"] else "other")
                    img = capture_printwindow_settled(wi["hwnd"]) if wi["is_splash"] else capture_printwindow(wi["hwnd"])
                    saved = save_image(img, outdir / f"{label}.png")
                    if saved:
                        record["captures"].append({"label": label, "t_s": round(elapsed, 4), "kind": "printwindow", **saved})
                    if screen and img is not None:
                        dimg = capture_desktop(wi["window"])
                        ssaved = save_image(dimg, outdir / f"{label}-screen.png")
                        if ssaved:
                            record["captures"].append({"label": f"{label}-screen", "t_s": round(elapsed, 4), "kind": "desktop", **ssaved})

            # Capture distinct splash progress stages (status text changes) while it is still visible.
            if capture_milestones and log_path is not None:
                txt = read_text(log_path)
                splash_wins = [w for w in wins if w["is_splash"]]
                if splash_wins:
                    for m in re.finditer(r'splash: progress\s+[0-9.]+% t=.*?status="([^"]*)" detail="([^"]*)"', txt):
                        status = m.group(1)
                        if status not in statuses_shot and len(statuses_shot) < 9 and status not in ("Готово", "Ready"):
                            # only shoot statuses that make useful visual evidence
                            if any(s in status for s in ("Проверяем", "Распаковываем", "Компилируем", "Загружаем", "Успокаиваем", "Готово", "Почти готово",
                                                         "Checking", "Unpacking", "Compiling", "Loading", "Settling", "Almost ready", "Ready")):
                                img = capture_printwindow_settled(splash_wins[0]["hwnd"])
                                label = "splash-" + re.sub(r"[^a-z0-9]+", "-", status.lower()).strip("-")
                                label = f"splash-stage-{len(statuses_shot)+1:02d}"
                                savepath = outdir / f"{label}.png"
                                saved = save_image(img, savepath)
                                if saved and max(saved["mean_rgb"]) > 1.0:
                                    record["captures"].append({"label": label, "status": status, "detail": m.group(2),
                                                               "t_s": round(time.perf_counter() - t0, 4), "kind": "printwindow", **saved})
                                elif savepath.exists():
                                    savepath.unlink()
                                statuses_shot.add(status)
                                break

            # Ready once the visible game window has its real title + initial settle text.
            game = next((w for w in wins if w["is_game"]), None)
            if game:
                main_hwnd = game["hwnd"]
                if "asleep=15/15" in game["title"] and elapsed > 0:
                    # give the loop one more pass to capture any just-posted final progress (e.g. 100%)
                    time.sleep(0.03)
                    break
            time.sleep(0.008)
        else:
            record["timeout"] = True

        end = time.perf_counter()
        record["time_to_ready_s"] = round(end - t0, 4)
        if main_hwnd and proc.poll() is None:
            record["ready_windows"] = visible_windows(proc.pid)
            # v0.2 focus handoff: the game window must own the foreground once
            # its real title (asleep=15/15) is up, not the vanished splash or
            # whatever other process was foreground before.
            fg = user32.GetForegroundWindow()
            record["foreground_at_ready"] = int(fg) if fg else 0
            record["foreground_is_game"] = bool(fg == main_hwnd)
            record["foreground_title_at_ready"] = _text(fg, user32.GetWindowTextW) if fg else ""
            gi = next((w for w in record["ready_windows"] if w["hwnd"] == main_hwnd), None)
            if gi:
                record["game_ready"] = gi
                if screen:
                    dimg = capture_desktop(gi["window"])
                    ssaved = save_image(dimg, outdir / "game-ready-screen.png")
                    if ssaved:
                        record["captures"].append({"label": "game-ready-screen", "t_s": round(time.perf_counter() - t0, 4), "kind": "desktop", **ssaved})
                if close == "esc":
                    post_key(main_hwnd, VK_ESCAPE)
                    try:
                        proc.wait(timeout=8)
                        record["closed_via"] = "Esc"
                    except subprocess.TimeoutExpired:
                        post_key(main_hwnd, VK_ESCAPE)
                elif close == "wmclose":
                    user32.PostMessageW(main_hwnd, WM_CLOSE, 0, 0)
                    try:
                        proc.wait(timeout=8)
                        record["closed_via"] = "WM_CLOSE"
                    except subprocess.TimeoutExpired:
                        pass
    finally:
        if proc.poll() is None:
            kill_owned(proc)
            record["terminated_by_probe"] = True
        record["exit_code"] = proc.returncode
        record["wall_elapsed_s"] = round(time.perf_counter() - t0, 4)
    if log_path is not None:
        txt = read_text(log_path)
        record["log_text"] = txt
        record["log_lines"] = len(txt.splitlines())
        record["splash_lines"] = [ln for ln in txt.splitlines() if ln.startswith("splash:")]
        record["display_lines"] = [ln for ln in txt.splitlines() if ln.startswith("display:") or ln.startswith("window ready:") or ln.startswith("window shown:") or ln.startswith("focus:")]
    out_json = outdir / "observation.json"
    # Keep the record compact by not duplicating huge log text in JSON? Keep it for evidence.
    out_json.write_text(json.dumps(record, ensure_ascii=False, indent=2), encoding="utf-8")
    return record


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--exe", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--timeout", type=float, default=120.0)
    ap.add_argument("--close", choices=["esc", "wmclose", "none"], default="esc")
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    ap.add_argument("--screen", action="store_true")
    ap.add_argument("--cwd", default=None)
    ap.add_argument("app_args", nargs=argparse.REMAINDER,
                    help="args for Firelight.exe; put them after --")
    args = ap.parse_args()
    app_args = list(args.app_args)
    if app_args and app_args[0] == "--":
        app_args = app_args[1:]
    env = {}
    for item in args.env:
        k, _, v = item.partition("=")
        env[k] = v
    rec = observe_launch(args.exe, app_args, args.out, timeout=args.timeout, close=args.close,
                         env=env, screen=args.screen, cwd=args.cwd)
    summary = {k: v for k, v in rec.items() if k not in ("log_text", "timeline")}
    print(json.dumps(summary, ensure_ascii=False, indent=2))
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

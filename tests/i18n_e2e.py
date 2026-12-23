"""Firelight v0.2 — localisation end-to-end evidence (real exe, real windows).

What it checks (all against `--exe`, default bin/Firelight.exe):
  lang     --diagnose log contract: --lang ru|en, default auto on THIS host,
           FIRELIGHT_LANG override, CLI > env precedence, invalid env ignored,
           invalid CLI rejected with exit 2 + argument error.
  captures offscreen 1600x900 (hardware D3D11, seed 7.0) for both languages:
           ready / burning 60 s / burned warm / burned cold at 1800 s / held.
           RU and EN PNGs must differ; `--lang auto` and the env override must
           reproduce the explicit-language PNG byte-for-byte (SHA-256 equal).
  splash   real default launch (windowed 1440x810, cold cache) for ru and en:
           splash window/title, first-frame and milestone PrintWindow captures,
           the `splash: progress` lines must be fully localized in the selected
           language (English progress text must contain no Cyrillic at all).
  hover    real windowed launch, posted WM_MOUSEMOVE over the top-middle spare
           (logical 1228,456) -> hover id 11 in the live title -> F12 PNG
           with the hover tag, for both languages.

Usage:
  py -3.12 tests/i18n_e2e.py [--exe bin/Firelight.exe] [--out reports/i18n]
                             [--only lang|splash|captures|hover ...]

The script writes its images/logs and i18n_results.json below --out.
It never calls gameplay code directly and never changes Windows language settings.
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
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "tools"))
import shell_probe as sp  # noqa: E402

CYRILLIC = re.compile("[\u0400-\u04FF]")
SEL_RE = re.compile(r"^lang: selected=(ru|en) \(Windows UI language 0x([0-9A-Fa-f]{4}) ([^;]+); preferred: ([^;)]+)(; override ([^)]+))?\)$")
PROGRESS_RE = re.compile(r'^splash: progress\s+([0-9.]+)% t=.*?status="([^"]*)" detail="([^"]*)"', re.M)

RU_REQUIRED = {"Проверяем встроенные ресурсы", "Распаковываем ресурсы", "Загружаем текстуры", "Компилируем шейдеры",
               "Успокаиваем дрова", "Готово"}
EN_REQUIRED = {"Checking built-in resources", "Unpacking resources", "Loading textures", "Compiling shaders",
               "Letting the logs settle", "Ready"}
SPLASH_TITLE = {"ru": "Firelight — подготовка к запуску", "en": "Firelight — preparing to start"}


class Checks:
    def __init__(self) -> None:
        self.items: list[dict] = []

    def check(self, name: str, cond: bool, detail: object = "") -> bool:
        ok = bool(cond)
        self.items.append({"name": name, "pass": ok, "detail": str(detail)})
        print(f"[{'PASS' if ok else 'FAIL'}] {name}" + (f" — {detail}" if detail != "" else ""), flush=True)
        return ok

    @property
    def ok(self) -> bool:
        return all(i["pass"] for i in self.items)


def sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def clean_env(extra: dict | None = None) -> dict:
    env = os.environ.copy()
    env.pop("FIRELIGHT_LANG", None)
    env["FIRELIGHT_BURN_SCALE"] = "1"
    if extra:
        env.update({str(k): str(v) for k, v in extra.items()})
    return env


def run_exe(exe: Path, args: list[str], *, env: dict | None = None, timeout: float = 600.0) -> subprocess.CompletedProcess:
    return subprocess.run([str(exe)] + [str(a) for a in args], env=clean_env(env), timeout=timeout, capture_output=True)


def lang_lines(log: Path) -> list[str]:
    if not log.exists():
        return []
    return [ln for ln in log.read_text(encoding="utf-8", errors="replace").splitlines() if ln.startswith("lang:")]


# ----------------------------------------------------------------------------- lang selection
def test_language(exe: Path, out: Path, c: Checks) -> None:
    print("\n=== lang: selection contract via --diagnose ===", flush=True)
    d = out / "lang-logs"
    d.mkdir(parents=True, exist_ok=True)
    cases = [
        ("diag-en", ["--lang", "en"], {}, "en", "override --lang en"),
        ("diag-ru", ["--lang", "ru"], {}, "ru", "override --lang ru"),
        ("env-en-auto", ["--lang", "auto"], {"FIRELIGHT_LANG": "en"}, "en", "override FIRELIGHT_LANG=en"),
        ("env-ru-auto", ["--lang", "auto"], {"FIRELIGHT_LANG": "ru"}, "ru", "override FIRELIGHT_LANG=ru"),
        ("env-EN-case", ["--lang", "auto"], {"FIRELIGHT_LANG": "EN"}, "en", "override FIRELIGHT_LANG=en"),
        ("env-ru-no-cli", [], {"FIRELIGHT_LANG": "ru"}, "ru", "override FIRELIGHT_LANG=ru"),
        ("cli-en-beats-env-ru", ["--lang", "en"], {"FIRELIGHT_LANG": "ru"}, "en", "override --lang en"),
        ("cli-ru-beats-env-en", ["--lang", "ru"], {"FIRELIGHT_LANG": "en"}, "ru", "override --lang ru"),
    ]
    for name, args, env, want, marker in cases:
        log = d / f"{name}.log"
        r = run_exe(exe, ["--diagnose", "--log", log] + args, env=env, timeout=120)
        ls = lang_lines(log)
        line = ls[0] if ls else ""
        m = SEL_RE.match(line)
        c.check(f"lang_{name}_exit0_diagnose_pass", r.returncode == 0 and "diagnose: PASS assets=54" in log.read_text(encoding="utf-8", errors="replace") if log.exists() else False,
                f"rc={r.returncode}")
        c.check(f"lang_{name}_selected_{want}_with_{marker.replace(' ', '_')}",
                bool(m) and m.group(1) == want and marker in line, line)

    # default (no --lang, no env): Windows UI language decides; log must name it.
    log = d / "auto-default.log"
    r = run_exe(exe, ["--diagnose", "--log", log], timeout=120)
    ls = lang_lines(log)
    line = ls[0] if ls else ""
    m = SEL_RE.match(line)
    auto_lang = m.group(1) if m else ""
    c.check("lang_auto_default_exit0_and_selected_from_windows",
            r.returncode == 0 and bool(m) and m.group(6) is None and auto_lang in ("ru", "en"), line)
    # This reference host is ru-RU: also record explicitly whether auto is ru.
    host_ui = m.group(3) if m else "?"
    print(f"  host Windows UI language: {host_ui}; auto -> {auto_lang}", flush=True)

    # invalid env is ignored (warning), valid Windows/env result still used
    log = d / "env-invalid.log"
    r = run_exe(exe, ["--diagnose", "--log", log, "--lang", "auto"], env={"FIRELIGHT_LANG": "de"}, timeout=120)
    txt = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    ls = lang_lines(log)
    line = ls[0] if ls else ""
    m = SEL_RE.match(line)
    c.check("lang_invalid_env_ignored_with_warning_selection_equals_auto",
            r.returncode == 0 and bool(m) and m.group(1) == auto_lang and m.group(6) is None
            and 'lang: ignored unsupported FIRELIGHT_LANG="de"' in txt, line + " | " + (ls[1] if len(ls) > 1 else ""))

    # invalid CLI value: exit 2 + argument error in the log; never silently selects.
    log = d / "cli-invalid.log"
    r = run_exe(exe, ["--log", log, "--diagnose", "--lang", "de"], timeout=120)
    txt = log.read_text(encoding="utf-8", errors="replace") if log.exists() else ""
    c.check("lang_invalid_cli_value_rejected_exit2_argument_error",
            r.returncode == 2 and "argument error: --lang must be auto, ru or en" in txt and "diagnose: PASS" not in txt,
            f"rc={r.returncode} log={txt.splitlines()[:2]}")


# ----------------------------------------------------------------------------- offscreen captures
CAPTURE_STATES = [
    ("ready", "ready", []),
    ("burning", "burning", ["--burn-time", "60"]),
    ("burned", "burned", []),
    # +1008 s of cooling past the paused burn clock: embers are actually cold
    # here (the 980 s variant is still warm, tau = 180 s, rekindle threshold 0.1).
    ("burned-cold", "burned", ["--burn-time", "1800"]),
    ("held", "held", []),
]


def capture(exe: Path, png: Path, log: Path, state: str, extra: list[str], lang: str | None, env_extra: dict | None = None) -> tuple[int, str]:
    args = ["--capture", png, "--state", state, "--width", "1600", "--height", "900", "--seed", "7.0", "--log", log] + extra
    if lang is not None:
        args += ["--lang", lang]
    # A long offscreen burned capture can hit a transient WIC WritePixels/disk
    # error (rc 99, partial PNG) when the shared host is busy.  Retry once on a
    # nonzero exit; the PASS condition stays strict (rc 0 + valid PNG + log).
    r = None
    for attempt in range(2):
        if png.exists():
            png.unlink()
        if log.exists():
            log.unlink()
        r = run_exe(exe, args, env=env_extra, timeout=600)
        if r.returncode == 0:
            break
        time.sleep(1.5)
    return r.returncode, (log.read_text(encoding="utf-8", errors="replace") if log.exists() else "")


def test_captures(exe: Path, out: Path, c: Checks) -> dict:
    print("\n=== captures: ru/en offscreen state set ===", flush=True)
    d = out / "captures"
    hashes: dict[tuple[str, str], str] = {}
    for lang in ("ru", "en"):
        ld = d / lang
        ld.mkdir(parents=True, exist_ok=True)
        for name, state, extra in CAPTURE_STATES:
            png, log = ld / f"{name}.png", ld / f"{name}.log"
            rc, txt = capture(exe, png, log, state, extra, lang)
            ok = rc == 0 and png.exists() and png.read_bytes()[:8] == b"\x89PNG\r\n\x1a\n" and png.stat().st_size > 100_000
            line = next((ln for ln in txt.splitlines() if ln.startswith("lang:")), "")
            c.check(f"capture_{lang}_{name}_exit0_png_lang_logged",
                    ok and f"lang: selected={lang} (Windows UI language " in line and "splash: shown" not in txt,
                    f"rc={rc} bytes={png.stat().st_size if png.exists() else 0} {line}")
            if png.exists():
                hashes[(lang, name)] = sha256(png)
            if lang == "en" and txt:
                # capture diagnostics contain the selected-language line naming ru-RU host in Latin only
                c.check(f"capture_en_{name}_log_has_no_cyrillic", not CYRILLIC.search(txt), f"cyrillic_lines={len(CYRILLIC.findall(txt))}")
            if lang == "ru":
                c.check(f"capture_ru_{name}_log_has_no_cyrillic_status_leak",
                        not any(CYRILLIC.search(ln) for ln in txt.splitlines() if ln.startswith("splash: progress")), "")
    for name, _, _ in CAPTURE_STATES:
        a, b = hashes.get(("ru", name)), hashes.get(("en", name))
        c.check(f"captures_{name}_ru_and_en_pngs_differ", bool(a and b and a != b), f"ru={a[:16] if a else None} en={b[:16] if b else None}")

    # auto/env parity for `ready` (explicit-language captures above are the references).
    ld = d / "auto"
    ld.mkdir(parents=True, exist_ok=True)
    states = {name: (state, extra) for name, state, extra in CAPTURE_STATES}
    state, extra = states["ready"]
    rc_auto, txt_auto = capture(exe, ld / "ready-auto.png", ld / "ready-auto.log", state, extra, None)
    sel_auto = next((ln for ln in txt_auto.splitlines() if ln.startswith("lang:")), "")
    ma = SEL_RE.match(sel_auto)
    auto_lang = ma.group(1) if ma else ""
    other = "en" if auto_lang == "ru" else "ru"
    h_auto = sha256(ld / "ready-auto.png") if (ld / "ready-auto.png").exists() else ""
    c.check("capture_auto_uses_windows_language_without_override",
            rc_auto == 0 and bool(ma) and ma.group(6) is None and h_auto == hashes.get((auto_lang, "ready")),
            f"auto={auto_lang} hash_equal_explicit={h_auto == hashes.get((auto_lang, 'ready'))} {sel_auto}")
    rc_env, txt_env = capture(exe, ld / f"ready-env-{other}.png", ld / f"ready-env-{other}.log", state, extra, "auto",
                              {"FIRELIGHT_LANG": other})
    sel_env = next((ln for ln in txt_env.splitlines() if ln.startswith("lang:")), "")
    h_env = sha256(ld / f"ready-env-{other}.png") if (ld / f"ready-env-{other}.png").exists() else ""
    c.check(f"capture_env_override_{other}_reproduces_explicit_png_byte_for_byte",
            rc_env == 0 and f"override FIRELIGHT_LANG={other}" in sel_env and h_env == hashes.get((other, "ready")),
            f"env={other} equal={h_env == hashes.get((other, 'ready'))} {sel_env}")
    return {f"{k[0]}/{k[1]}": v for k, v in hashes.items()} | {"auto/ready-auto": h_auto, f"auto/ready-env-{other}": h_env}


# ----------------------------------------------------------------------------- real splash launches
def test_splash(exe: Path, out: Path, c: Checks) -> dict:
    print("\n=== splash: real cold-cache launches in both languages ===", flush=True)
    d = out / "splash"
    d.mkdir(parents=True, exist_ok=True)
    info: dict = {}
    status_sets: dict[str, set[str]] = {}
    for lang in ("ru", "en"):
        ld = d / lang
        if ld.exists():
            shutil.rmtree(ld)
        ld.mkdir(parents=True, exist_ok=True)
        cache = out / "cache" / f"splash-{lang}"
        if cache.exists():
            shutil.rmtree(cache)
        log = ld / "app.log"
        env = {"FIRELIGHT_CACHE_ROOT": str(cache), "FIRELIGHT_LANG": "auto", "FIRELIGHT_BURN_SCALE": "1"}
        rec = sp.observe_launch(exe, ["--lang", lang, "--windowed", "1440x810", "--log", str(log), "--f12", str(ld / "f12.png")],
                                ld, timeout=300.0, env=env, close="esc")
        txt = rec.get("log_text", "")
        splash_w = next((w for w in rec.get("windows", {}).values() if w.get("is_splash")), {})
        first_caps = [x for x in rec.get("captures", []) if x.get("label") == "splash-first"]
        all_splash_caps = [x for x in rec.get("captures", []) if x.get("label", "").startswith("splash-")]
        progs = PROGRESS_RE.findall(txt)
        statuses = {m[1] for m in progs}
        details = {m[2] for m in progs}
        status_sets[lang] = statuses
        sel = next((ln for ln in txt.splitlines() if ln.startswith("lang:")), "")
        c.check(f"splash_{lang}_exit0_and_ready", rec.get("exit_code") == 0 and not rec.get("timeout"), f"exit={rec.get('exit_code')} ready_s={rec.get('time_to_ready_s')}")
        c.check(f"splash_{lang}_window_title_localized", splash_w.get("title") == SPLASH_TITLE[lang], repr(splash_w.get("title")))
        c.check(f"splash_{lang}_first_frame_captured_nonblack",
                bool(first_caps) and max(first_caps[0].get("mean_rgb", [0])) > 5.0 and (ld / "splash-first.png").exists(),
                first_caps[0].get("sha256", "")[:16] if first_caps else "no capture")
        c.check(f"splash_{lang}_progress_lines_many_and_localized",
                len(progs) >= 20 and f"lang: selected={lang} (Windows UI language " in sel, f"progress_lines={len(progs)} distinct_statuses={len(statuses)} distinct_details={len(details)} {sel}")
        if lang == "en":
            bad = sorted(s for s in statuses | details if CYRILLIC.search(s))
            c.check("splash_en_progress_statuses_and_details_have_no_cyrillic", not bad, f"leaks={bad[:5]}")
            c.check("splash_en_covers_all_preparations", EN_REQUIRED.issubset(statuses), sorted(statuses))
        else:
            c.check("splash_ru_covers_all_preparations", RU_REQUIRED.issubset(statuses), sorted(statuses))
        # stable copies for reports + milestone preview
        shutil.copyfile(ld / "splash-first.png", out / f"splash-{lang}.png")
        stage = next((x for x in all_splash_caps if x.get("label", "").startswith("splash-stage-")), None)
        if stage:
            shutil.copyfile(ld / f"{stage['label']}.png", out / f"splash-{lang}-progress.png")
        info[lang] = {"exit_code": rec.get("exit_code"), "progress_lines": len(progs), "distinct_statuses": sorted(statuses),
                      "distinct_details_count": len(details), "splash_captures": [x.get("label") for x in all_splash_caps],
                      "lang_line": sel, "title": splash_w.get("title"), "splash_sha256": sha256(out / f"splash-{lang}.png") if (out / f"splash-{lang}.png").exists() else None,
                      "milestone": stage.get("label") if stage else None}
    c.check("splash_ru_and_en_first_frames_differ_bytewise",
            info["ru"].get("splash_sha256") and info["en"].get("splash_sha256") and info["ru"]["splash_sha256"] != info["en"]["splash_sha256"],
            f"ru={str(info['ru'].get('splash_sha256'))[:16]} en={str(info['en'].get('splash_sha256'))[:16]}")
    c.check("splash_ru_and_en_progress_line_counts_match", info["ru"]["progress_lines"] == info["en"]["progress_lines"],
            f"ru={info['ru']['progress_lines']} en={info['en']['progress_lines']}")
    return info


# ----------------------------------------------------------------------------- live hover via posted messages
def test_hover(exe: Path, out: Path, c: Checks) -> dict:
    print("\n=== hover: real windowed launch + posted WM_MOUSEMOVE + F12 ===", flush=True)
    from live_e2e import Live, make_process_dpi_aware  # local import: needs a Windows desktop
    make_process_dpi_aware()
    info: dict = {}
    for lang in ("ru", "en"):
        ld = out / "live" / lang
        ld.mkdir(parents=True, exist_ok=True)
        (ld / "logdir").mkdir(parents=True, exist_ok=True)
        live = Live(ld, ld / "logdir", 1440, 810, 7.0, exe=str(exe), burn_scale=1.0, lang=lang, extra_env={"FIRELIGHT_LANG": "auto"})
        try:
            live.attach()
            # Warm-up: the same sequence as live_e2e's first pick (short settle,
            # one F12 so the live camera/frame state is established), then retry
            # the synthetic hover a few times; it is raycast against the camera
            # of the last presented frame and can miss during the first ticks.
            time.sleep(0.60)
            live.f12_shot("live-warmup.png")
            hv = 0
            for _attempt in range(5):
                hv = live.hover_at(1228.0, 456.0, tries=4)
                if hv:
                    break
                time.sleep(0.35)
            # The game clears synthetic hover 0.75 s after the last posted
            # WM_MOUSEMOVE (real cursor is parked outside); refresh it right
            # before F12 so the saved frame is composed with the hover overlay.
            px, py = live.logical_to_client(1228.0, 456.0)
            live.move_client(px, py)
            time.sleep(0.03)
            title = live.title()
            sh = live.f12_shot(f"hover-{lang}.png")
            txt = live.read_log()
            sel = next((ln for ln in txt.splitlines() if ln.startswith("lang:")), "")
            c.check(f"hover_{lang}_real_window_selects_spare_11", hv == 11 and "hover=11" in title, f"hover={hv} title={title[:120]}")
            c.check(f"hover_{lang}_f12_png_and_lang_log", (ld / f"hover-{lang}.png").exists() and f"lang: selected={lang} (Windows UI language " in sel,
                    f"sha256={sh[:16]} bytes={(ld / f'hover-{lang}.png').stat().st_size if (ld / f'hover-{lang}.png').exists() else 0} {sel}")
            shutil.copyfile(ld / f"hover-{lang}.png", out / f"hover-{lang}.png")
            info[lang] = {"hover": hv, "title": title, "sha256": sh, "lang_line": sel, "log": str(ld / "logdir" / "live-e2e-exe.log")}
            rc = live.close()
            c.check(f"hover_{lang}_closed_cleanly", rc == 0, f"exit={rc}")
        finally:
            try:
                if live.proc.poll() is None:
                    live.proc.kill()
            except Exception:  # noqa: BLE001
                pass
    c.check("hover_ru_and_en_f12_pngs_differ", info["ru"]["sha256"] != info["en"]["sha256"], f"ru={info['ru']['sha256'][:16]} en={info['en']['sha256'][:16]}")
    return info


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--exe", default=str(ROOT / "bin" / "Firelight.exe"))
    ap.add_argument("--out", default=str(ROOT / "reports" / "i18n"))
    ap.add_argument("--only", action="append", default=[], choices=["lang", "captures", "splash", "hover"])
    args = ap.parse_args()
    exe = Path(args.exe).resolve()
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    only = set(args.only) if args.only else {"lang", "captures", "splash", "hover"}
    c = Checks()
    result: dict = {"exe": str(exe), "exe_sha256": sha256(exe), "when": time.strftime("%Y-%m-%d %H:%M:%S"), "checks": c.items}
    try:
        if "lang" in only:
            test_language(exe, out, c)
        if "captures" in only:
            result["capture_hashes"] = test_captures(exe, out, c)
        if "splash" in only:
            result["splash"] = test_splash(exe, out, c)
        if "hover" in only:
            result["hover"] = test_hover(exe, out, c)
    finally:
        result["checks"] = c.items
        result["pass"] = sum(1 for i in c.items if i["pass"])
        result["fail"] = sum(1 for i in c.items if not i["pass"])
        (out / "i18n_results.json").write_text(json.dumps(result, ensure_ascii=False, indent=2), encoding="utf-8")
    print(f"\nRESULT pass={result['pass']} fail={result['fail']}", flush=True)
    return 0 if result["fail"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())

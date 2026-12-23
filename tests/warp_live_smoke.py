"""mass-sized burn forced-WARP interactive smoke test (800x450, posted Win32 messages, --slow-software).

This is the portable 17-check Windows live E2E suite, re-hosted on the final
earlier single-exe through tests/live_e2e.py's ``Live`` driver (same posted inputs).
It deliberately stops after the first BurnedOut + R reset: the refuel-at-540 s and
rekindle windows of the full 31-check gameplay suite are wall-clock windows that
assume >= ~20 fps, which the CPU WARP rasterizer cannot provide at 800x450 (~0.5 fps
while burning); the deterministic WARP timeline (tools/gp_capture.py) covers the
full refuel/rekindle presentation, and the hardware run (tests/live_e2e.py) covers
the full 31-check gameplay flow.

The combustion clock is accelerated with FIRELIGHT_BURN_SCALE=24 exactly like the
hardware gameplay E2E (the native selftest separately verifies the default
mass-sized horizons, the per-id durations and the exact 600 s reference piece).
[mass-sized burn] the scripted initial six now burn out one by one at ~365..792 s,
so the BurnedOut wait is scaled for the ~792 s last finish (title end=791.83).

Usage:
  py -3.12 experiments/mass-sized burn/tests/warp_live_smoke.py --exe <isolated Firelight.exe> --cwd <empty dir> \
 --outdir reports/live/warp-800x450-smoke --logdir reports/logs/live/warp-800x450-smoke
"""
from __future__ import annotations

import argparse
import json
import sys
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
WORKSPACE = ROOT.parents[1]
sys.path.insert(0, str(HERE))
from live_e2e import Live, VK_DOWN, VK_RETURN, VK_F12, VK_RIGHT, VK_SPACE, VK_UP, VK_R, make_process_dpi_aware  # noqa: E402


def main() -> int:
    make_process_dpi_aware()
    ap = argparse.ArgumentParser()
    ap.add_argument("--outdir", default=str(ROOT / "reports" / "live" / "warp-800x450-smoke"))
    ap.add_argument("--logdir", default=str(ROOT / "reports" / "logs" / "live" / "warp-800x450-smoke"))
    ap.add_argument("--exe", default=str(ROOT / "bin" / "Firelight.exe"))
    ap.add_argument("--cwd", default=str(WORKSPACE))
    ap.add_argument("--width", type=int, default=800)
    ap.add_argument("--height", type=int, default=450)
    ap.add_argument("--seed", type=float, default=7.0)
    ap.add_argument("--burn-scale", type=float, default=24.0)
    ap.add_argument("--env", action="append", default=[], metavar="KEY=VALUE")
    args = ap.parse_args()
    outdir, logdir = Path(args.outdir).resolve(), Path(args.logdir).resolve()
    outdir.mkdir(parents=True, exist_ok=True)
    logdir.mkdir(parents=True, exist_ok=True)
    extra = {}
    for item in args.env:
        k, _, v = item.partition("=")
        if not k:
            raise SystemExit(f"bad --env {item!r}")
        extra[k] = v
    extra.setdefault("FIRELIGHT_FORCE_WARP", "1")
    live = Live(outdir, logdir, args.width, args.height, args.seed, exe=args.exe, uncapped=False, burn_scale=args.burn_scale,
                cwd=args.cwd, strip_env=False, extra_env=extra, slow_software=True)
    checks: list[dict] = []
    ok = True

    def check(name: str, cond: bool, detail: str = "") -> None:
        nonlocal ok
        checks.append({"name": name, "pass": bool(cond), "detail": detail})
        print(f"[{'PASS' if cond else 'FAIL'}] {name} {detail}", flush=True)
        ok = ok and bool(cond)

    try:
        live.attach()
        print("attached:", live.title(), "client", live.cw, live.ch)
        time.sleep(0.6)
        live.f12_shot("live-00-initial.png", timeout=30.0 * 8)
        p0 = live.f12_poses("live-00-initial.png")
        check("initial_15_logs_asleep_rendered", len(p0) == 15 and all(p["sleeping"] and p["inWorld"] for p in p0.values()), f"poses={len(p0)}")
        check("initial_rack12_hearth3_pose_layout", sum(1 for i in range(1, 13) if p0[i]["pos"][0] > 0.7) == 12 and sum(1 for i in (13, 14, 15) if abs(p0[i]["pos"][0]) < 0.46) == 3,
              f"rack x={[round(p0[i]['pos'][0], 3) for i in (1, 5, 10, 12)]}, hearth x={[round(p0[i]['pos'][0], 3) for i in (13, 14, 15)]}")

        id1 = live.pick_from_rack()
        check("pick_top_rack_log_id_11", id1 == "11", f"held={id1}")
        picklog = live.log_after("pick: id=")
        jit = [ln for ln in picklog.splitlines() if ln.startswith("pick:")][:1]
        jit_txt = jit[0] if jit else ""
        check("pick_has_deterministic_pm10_yaw_jitter", "jitterYaw=" in jit_txt and "inWorld=0" in jit_txt, jit_txt[:140])
        live.aim_to(0.50, 0.20)
        live.f12_shot("live-01-held.png", timeout=30.0 * 8)
        ph = live.f12_poses("live-01-held.png")
        heldpose = ph.get(11, {})
        tfa = live.title_fields()
        aim_x1, aim_z1 = [float(v) for v in tfa.get("aim", "(0,0)").strip("()").split(",")]
        check("held_log_follows_mouse_on_hold_plane_out_of_solver", bool(heldpose.get("held")) and not heldpose.get("inWorld") and abs(heldpose["pos"][1] - 0.30) < 1e-4
              and abs(aim_x1 - 0.50) <= 0.006 and abs(aim_z1 - 0.20) <= 0.006 and abs(heldpose["pos"][0] - aim_x1) < 0.001 and abs(heldpose["pos"][2] - aim_z1) < 0.001,
              f"held pose={heldpose.get('pos')} title aim=({aim_x1:.3f},{aim_z1:.3f})")
        live.aim_to(0.10, 0.05)
        tf_before_arrows = live.title_fields()
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_DOWN, 1)
        live.wait_title_change(title_before_arrows, 4.0, "title refresh after arrow keys")
        tf = live.title_fields()
        yaw_delta = ((int(tf.get("yaw", "0")) - int(tf_before_arrows.get("yaw", "0")) + 540) % 360) - 180
        check("arrows_yaw_worldY_and_pitch_cameraRight", abs(yaw_delta - 96) <= 3 and -16 <= int(tf.get("pitch", "0")) <= 0,
              f"title yaw={tf_before_arrows.get('yaw')}->{tf.get('yaw')} delta={yaw_delta} pitch={tf.get('pitch')}")
        live.f12_shot("live-02-throw1-aimed.png", timeout=30.0 * 8)
        pa = live.f12_poses("live-02-throw1-aimed.png")
        aim_x2, aim_z2 = [float(v) for v in live.title_fields().get("aim", "(0,0)").strip("()").split(",")]
        check("rotated_held_quat_reaches_renderer", bool(pa.get(11, {}).get("held")) and abs(aim_x2 - 0.10) <= 0.006 and abs(aim_z2 - 0.05) <= 0.006
              and abs(pa[11]["pos"][0] - aim_x2) < 0.001 and abs(pa[11]["pos"][2] - aim_z2) < 0.001,
              f"pose={pa.get(11, {}).get('pos')} title aim=({aim_x2:.3f},{aim_z2:.3f})")
        live.throw("click")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via click")
        rel_line = [ln for ln in live.read_log().splitlines() if ln.startswith("release(click):")][-1]
        check("click_throw_releases_with_velocity", "release(click): id=11" in rel_line and "v=(" in rel_line, rel_line[:150])
        live.wait_title("placed=1/3 | settled=1 |", 12.0, "first thrown log settled in hearth")
        time.sleep(0.1)
        live.f12_shot("live-03-throw1-landed-settled.png", timeout=30.0 * 8)
        pl1 = live.f12_poses("live-03-throw1-landed-settled.png").get(11, {})
        check("thrown_log_landed_slept_in_hearth", bool(pl1.get("inWorld")) and not pl1.get("held") and bool(pl1.get("sleeping")) and -0.46 < pl1["pos"][0] < 0.46 and -0.46 < pl1["pos"][2] < 0.14 and pl1["pos"][1] < 0.4,
              f"rest pose={pl1.get('pos')} vel={pl1.get('vel')} sleeping={pl1.get('sleeping')}")

        id2 = live.pick_from_rack()
        live.aim_to(-0.08, 0.05)
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_UP, 2)
        live.wait_title_change(title_before_arrows, 4.0, "title refresh after throw2 arrows")
        live.f12_shot("live-04-throw2-aimed.png", timeout=30.0 * 8)
        tf2 = live.title_fields()
        check("second_pick_used_next_spare_log", id2 not in ("0", "11"), f"held={id2} title yaw={tf2.get('yaw')} pitch={tf2.get('pitch')}")
        live.throw("space")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via Space")
        live.wait_title("placed=2/3 | settled=2 |", 15.0, "second thrown log settled in hearth")
        time.sleep(0.1)
        live.f12_shot("live-05-throw2-landed-settled.png", timeout=30.0 * 8)

        id3 = live.pick_from_rack()
        live.aim_to(-0.08, 0.05)
        title_before_arrows = live.title()
        live.press(VK_RIGHT, 12)
        live.press(VK_UP, 3)
        live.wait_title_change(title_before_arrows, 4.0, "title refresh after throw3 arrows")
        live.f12_shot("live-06-throw3-aimed.png", timeout=30.0 * 8)
        check("third_pick_used_next_spare_log", id3 not in ("0", "11", id2), f"held={id3}")
        live.throw("enter")
        live.wait_for(lambda: live.title_fields().get("held") == "0", 4.0, "release via Enter")
        live.wait_title("phase=ReadyToIgnite", 20.0, "ReadyToIgnite after third settled hearth log")
        time.sleep(0.2)
        live.f12_shot("live-07-ready.png", timeout=30.0 * 8)
        pr = live.f12_poses("live-07-ready.png")
        check("ready_gate_three_rack_logs_settled_in_hearth", "placed=3/3" in live.title() and "settled=3" in live.title() and "phase=ReadyToIgnite" in live.title(), live.title())
        check("three_new_hearth_logs_asleep_in_f12_pose", all(pr[i]["sleeping"] and pr[i]["inWorld"] and not pr[i]["held"] for i in (10, 11, 12)), f"poses={ {i: pr[i]['pos'] for i in (10, 11, 12)} }")

        live.key(VK_SPACE)
        live.wait_title("phase=Burning", 4.0, "Burning after Space")
        t_ign = time.time()
        time.sleep(max(0.0, 2.4 - (time.time() - t_ign)))
        title_before_f12 = live.title()
        live.f12_shot("live-08-burning-early.png", timeout=30.0 * 8)
        live.wait_title_change(title_before_f12, 4.0, "title refresh after burning F12")
        tfb = live.title_fields()
        bt1 = float(tfb.get("bt", "0"))
        check("space_ignites_burning_with_accelerated_combustion_clock",
              "phase=Burning" in live.title() and bt1 > 25.0 and abs(float(tfb.get("end", "0")) - 791.83) < 0.06,
              f"bt={bt1:.2f} end={tfb.get('end')} scale={live.burn_scale:g} real={time.time() - t_ign:.2f}s")
        therm1, fire1 = live.f12_thermals("live-08-burning-early.png")
        check("burning_is_hot_with_contact_roots_and_flame_particles_early",
              len(therm1) == 6 and all(v["member"] and not v["consumed"] and v["heat"] > 0.85 for v in therm1.values()) and fire1.get("burning") == 6
              and fire1.get("flames", 0) > 5 and fire1.get("roots", 0) > 5,
              f"thermals={len(therm1)} fire={fire1}")
        live.wait_for(lambda: float(live.title_fields().get("bt", "0")) >= bt1 + 24.0, 8.0, "burn clock advances by 24 combustion seconds")
        tf5 = live.title_fields()
        bt2 = float(tf5.get("bt", "0"))
        check("burning_clock_advances_in_real_time", 20.0 < (bt2 - bt1) < 200.0 and "phase=Burning" in live.title(), f"bt {bt1:.2f} -> {bt2:.2f} (scale {live.burn_scale:g})")
        # [mass-sized burn] the heaviest initial log (half-split id 14) finishes at
        # ~792 s clock (title end=791.83), 1.32x the old shared 600 s horizon.
        live.wait_for(lambda: "phase=BurnedOut" in live.title(), 90.0, "BurnedOut in live WARP window (mass-sized ~792 s clock)")
        live.f12_shot("live-10-burned-out.png", timeout=30.0 * 8)
        tb = live.title_fields()
        check("live_burn_reaches_burned_out_at_last_mass_sized_finish", "phase=BurnedOut" in live.title() and tb.get("burning") == "0" and tb.get("ash") == "6" and float(tb.get("bt", "0")) >= 791.8,
              f"bt={tb.get('bt')} ash={tb.get('ash')} burning={tb.get('burning')} end={tb.get('end')}")

        live.key(VK_R)
        live.wait_title("phase=Gathering", 5.0, "reset to Gathering")
        live.wait_title("asleep=15/15", 5.0, "reset world settled")
        time.sleep(0.2)
        live.f12_shot("live-11-after-reset.png", timeout=30.0 * 8)
        rst = live.f12_poses("live-11-after-reset.png")
        rtf = live.title_fields()
        check("R_resets_to_fresh_15_log_world", "placed=0/3" in live.title() and len(rst) == 15 and all(p["sleeping"] for p in rst.values()) and rtf.get("burning") == "0" and rtf.get("ash") == "0" and float(rtf.get("bt", "9")) < 0.05, live.title())
    except Exception as e:  # noqa: BLE001
        ok = False
        checks.append({"name": "exception", "pass": False, "detail": str(e)})
        print("[FAIL] exception:", e, flush=True)
        try:
            live.f12_shot("live-error-state.png", timeout=120.0)
        except Exception:  # noqa: BLE001
            pass
    finally:
        rc = live.close()
        try:
            (logdir / "live-e2e-exe.log").write_text(live.read_log(), encoding="utf-8")
        except Exception:  # noqa: BLE001
            pass
        summary = {"result": "PASS" if ok else "FAIL", "suite": "v0.1-warp-live-smoke-18", "exitCode": rc, "exe": live.exe, "script_exe": str(Path(__file__).resolve()),
                   "args": {"width": args.width, "height": args.height, "seed": args.seed, "burnScale": args.burn_scale, "cwd": live.cwd, "env_overrides": extra, "slow_software": True},
                   "checks": checks, "steps": live.steps, "pass": sum(1 for c in checks if c["pass"]), "fail": sum(1 for c in checks if not c["pass"])}
        (outdir / "live-e2e.json").write_text(json.dumps(summary, indent=2, ensure_ascii=False), encoding="utf-8")
        print(f"\nWARP LIVE SMOKE RESULT: {summary['result']} pass={summary['pass']} fail={summary['fail']} exit={rc}", flush=True)
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())

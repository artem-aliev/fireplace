// Stage7-core scratch probe: explores the ten-minute burn / refuel / rekindle
// trajectories on the real native GameSession (console, no D3D).
#include "../src/final_session.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace finalgame;

static void Dump(const GameSession& s, const char* tag) {
    float ax = 0, ay = 0, az = 0; s.FireAnchor(ax, ay, az);
    std::printf("%s bt=%.3f phase=%s burning=%d consumed=%d emberN=%d emberHeat=%.3f end=%.2f meanHeat=%.3f meanBurn=%.3f flames=%zu roots=%zu patches=%d active=%d asleep=%d\n",
                tag, s.BurnTime(), s.GetPhase() == Phase::Burning ? "Burning" : s.GetPhase() == Phase::BurnedOut ? "BurnedOut" : s.GetPhase() == Phase::ReadyToIgnite ? "Ready" : "Gathering",
                s.BurningCount(), s.ConsumedCount(), s.EmberCount(), s.EmberHeat(), s.FuelEndTime(), s.MeanHeat(), s.MeanBurn(), s.Flames().size(), s.FireRoots().size(), s.FireRootPatchCount(), s.ActiveCount(), s.AsleepCount());
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
        if (tb.bornAt < 0.0 && !tb.consumed) continue;
        const auto p = s.World().logPose((std::uint32_t)id);
        std::printf("   id=%2d burn=%.4f heat=%.4f clock=%.2f age=%.2f born=%.2f consumed=%d ember=%.4f ashAge=%.1f nsrc=%d tot=%.2f member=%d pos=(%.3f,%.3f,%.3f) sleep=%d\n",
                    id, tb.burn, tb.heat, tb.burnClock, tb.age, tb.bornAt, (int)tb.consumed, tb.emberHeat, tb.ashAge, tb.nsrc, tb.total, (int)s.IsBurningMember((std::uint32_t)id),
                    p.position.x, p.position.y, p.position.z, (int)p.sleeping);
    }
}

struct Throw { float x, z, yaw, pitch; bool drop; const char* name; };

static bool ScriptReady(GameSession& s) {
    const Throw t[3] = { {0.10f,0.05f,96,-8,false,"t1"}, {-0.08f,0.05f,96,16,false,"t2"}, {-0.08f,0.05f,96,24,false,"t3"} };
    for (int k = 0; k < 3; ++k) {
        if (!s.TryPickDefault()) { std::printf("  ready: pickup failed at throw %d\n", k + 1); return false; }
        const uint32_t id = s.HoldId();
        s.SetAimOrientationDeg(t[k].yaw, t[k].pitch);
        s.SetAimFromPlane(t[k].x, t[k].z);
        if (!s.Release(true)) { std::printf("  ready: release failed\n"); return false; }
        int steps = 0;
        for (; steps < 1200; ++steps) { s.StepFixed(); if (s.World().logPose(id).sleeping) break; }
        const auto p = s.World().logPose(id);
        std::printf("  ready throw %d: id=%u steps=%d rest=(%.4f,%.4f,%.4f) sleep=%d inHearth=%d\n", k + 1, id, steps, p.position.x, p.position.y, p.position.z, (int)p.sleeping, (int)GameSession::InHearth(p.position));
    }
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    return s.GetPhase() == Phase::ReadyToIgnite;
}

static void StepFor(GameSession& s, double seconds, double printEvery = 0.0) {
    const int steps = (int)std::lround(seconds * 60.0);
    double nextPrint = s.BurnTime() + (printEvery > 0 ? printEvery : 1e9);
    for (int i = 0; i < steps; ++i) {
        s.StepFixed();
        if (printEvery > 0.0 && s.BurnTime() >= nextPrint) {
            Dump(s, "  ...");
            nextPrint += printEvery;
        }
    }
}

// Advance until BurnTime() >= target or the phase is no longer Burning.
static double StepUntil(GameSession& s, double target, double printEvery = 0.0) {
    double nextPrint = s.BurnTime() + printEvery;
    Phase startPhase = s.GetPhase();
    for (int i = 0; i < 60 * 1500; ++i) {
        if (s.GetPhase() != startPhase) return s.BurnTime();
        s.StepFixed();
        if (printEvery > 0.0 && s.BurnTime() >= nextPrint) { Dump(s, "  ..."); nextPrint += printEvery; }
        if (s.BurnTime() >= target) return s.BurnTime();
    }
    return s.BurnTime();
}

int main(int argc, char** argv) {
    std::string sc = argc > 1 ? argv[1] : "single";
    if (sc == "single") {
        GameSession s; s.SetSeed(7.0f); s.SettleAll(600);
        if (!ScriptReady(s)) { std::printf("not ready\n"); return 2; }
        std::printf("ignite=%d\n", (int)s.TryIgnite());
        Dump(s, "t=0");
        const double marks[] = { 0.05, 0.1, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0, 8.0, 12.0, 20.0, 30.0, 60.0, 120.0, 240.0, 300.0, 420.0, 480.0, 500.0, 520.0, 540.0, 560.0, 580.0, 590.0, 595.0, 598.0, 599.0, 599.5, 599.8, 599.9, 600.0, 600.1, 600.2, 600.3, 600.4, 600.5, 600.8, 601.0, 601.5, 602.0, 603.0, 605.0, 610.0, 620.0 };
        for (double m : marks) {
            double at = StepUntil(s, m);
            char tag[64]; std::snprintf(tag, sizeof(tag), "t=%.2f", at);
            Dump(s, tag);
            if (s.GetPhase() != Phase::Burning) break;
        }
        // let the ember bed cool a little, show decay
        double at = StepUntil(s, s.BurnTime() + 60.0, 30.0);
        std::printf("after 60s more: bt=%.2f\n", at);
        return 0;
    }
    if (sc == "refuel" || sc == "rekindle" || sc == "cold") {
        // args: mode x z yaw pitch [drop] [refuelAt]
        const float x = argc > 2 ? (float)atof(argv[2]) : 0.10f;
        const float z = argc > 3 ? (float)atof(argv[3]) : 0.05f;
        const float yaw = argc > 4 ? (float)atof(argv[4]) : 96.0f;
        const float pitch = argc > 5 ? (float)atof(argv[5]) : -8.0f;
        const bool drop = argc > 6 && std::string(argv[6]) == "drop";
        const double refuelAt = argc > 7 ? atof(argv[7]) : 540.0;
        GameSession s; s.SetSeed(7.0f); s.SettleAll(600);
        if (!ScriptReady(s)) { std::printf("not ready\n"); return 2; }
        s.TryIgnite();
        if (sc == "rekindle") {
            StepUntil(s, 600.5, 100.0);
            std::printf("--- first batch done\n"); Dump(s, "burned-out");
        } else if (sc == "cold") {
            StepUntil(s, 600.5, 0.0);
            std::printf("--- cooling embers 700 s\n");
            for (int i = 0; i < 60 * 700; ++i) {
                s.StepFixed();
                if ((i + 1) % (60 * 100) == 0) Dump(s, "cold-soak");
            }
            std::printf("--- cold, now throw\n"); Dump(s, "cold");
        } else {
            StepUntil(s, refuelAt, 0.0);
            std::printf("--- at refuel point\n"); Dump(s, "before-refuel");
        }
        if (!s.TryPickDefault()) { std::printf("pick FAILED phase=%d\n", (int)s.GetPhase()); return 3; }
        const uint32_t id = s.HoldId();
        s.SetAimOrientationDeg(yaw, pitch);
        s.SetAimFromPlane(x, z);
        std::printf("picked id=%u phase=%s burnScale=%.2f held=%d\n", id, s.GetPhase() == Phase::BurnedOut ? "BurnedOut" : "Burning", s.BurnScale(), (int)s.IsHolding());
        const bool rel = drop ? s.Release(false) : s.Release(true);
        std::printf("release=%d\n", (int)rel);
        for (int i = 1; i <= 180; ++i) {
            s.StepFixed();
            if (i == 1 || i == 3 || i == 6 || i == 10 || i == 15 || i == 20 || i == 30 || i == 45 || i == 60 || i == 90 || i == 120 || i == 150 || i == 180) {
                const auto p = s.World().logPose(id); const SimBody& tb = s.Thermal()[id - 1];
                std::printf("  +%3d steps bt=%.3f phase=%s id=%u pos=(%.4f,%.4f,%.4f) sleep=%d inHearth=%d member=%d heat=%.3f burn=%.4f clock=%.3f nsrc=%d tot=%.2f flames=%zu roots=%zu\n",
                            i, s.BurnTime(), s.GetPhase() == Phase::Burning ? "Burning" : s.GetPhase() == Phase::BurnedOut ? "BurnedOut" : "?", id,
                            p.position.x, p.position.y, p.position.z, (int)p.sleeping, (int)GameSession::InHearth(p.position), (int)s.IsBurningMember(id), tb.heat, tb.burn, tb.burnClock, tb.nsrc, tb.total, s.Flames().size(), s.FireRoots().size());
            }
        }
        Dump(s, "after-3s");
        // continue to burnout or 620 (for rekindle) and report transitions
        double target = 1150.0;
        const double startBt = s.BurnTime();
        double nextPrint = 0.0;
        for (int i = 0; i < 60 * 1500; ++i) {
            if (s.GetPhase() != Phase::Burning) break;
            s.StepFixed();
            if (s.BurnTime() >= nextPrint) { Dump(s, "  .."); nextPrint += 100.0; }
            if (s.BurnTime() >= target) break;
        }
        Dump(s, "end");
        return 0;
    }
    std::printf("unknown scenario\n");
    return 1;
}

// burn geometry scratch probe: prints collider/visual deformation telemetry.
#include "../src/final_session.h"
#include "../src/splitwood_collision.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>

using namespace finalgame;
using firelight::world::LogPose;
using firelight::world::Vec3;
using firelight::world::World;

struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = { { 0.10f, 0.05f, 96.0f, -8.0f }, { -0.08f, 0.05f, 96.0f, 16.0f }, { -0.08f, 0.05f, 96.0f, 24.0f } };
static const Throw kRefuelThrow = { 0.10f, 0.05f, 96.0f, -8.0f };

static uint32_t ScriptedThrowToRest(GameSession& s, const Throw& t, int* stepsOut = nullptr) {
    if (!s.TryPickDefault()) return 0;
    const uint32_t id = s.HoldId();
    s.SetAimOrientationDeg(t.yawDeg, t.pitchDeg);
    s.SetAimFromPlane(t.aimX, t.aimZ);
    if (!s.Release(true)) return 0;
    int steps = 0;
    for (; steps < 1500; ++steps) {
        s.StepFixed();
        if (s.World().logPose(id).sleeping) break;
    }
    if (stepsOut) *stepsOut = steps;
    return id;
}
static bool PlayToIgnite(GameSession& s) {
    for (int k = 0; k < 3; ++k) if (ScriptedThrowToRest(s, kThrows[k]) == 0) return false;
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    if (s.GetPhase() != Phase::ReadyToIgnite) return false;
    return s.TryIgnite();
}
static double StepBurningTo(GameSession& s, double target, int maxSteps = 60 * 2000) {
    for (int i = 0; i < maxSteps && s.GetPhase() == Phase::Burning && s.BurnTime() < target; ++i) s.StepFixed();
    return s.BurnTime();
}
static void PrintLog(const GameSession& s, int id) {
    const LogPose p = s.World().logPose((std::uint32_t)id);
    Vec3 mn{}, mx{};
    const bool ok = s.World().logColliderBounds((std::uint32_t)id, mn, mx);
    const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
    std::printf("  id=%2d burn=%.4f app=%.4f axial=%.4f radial=%.4f pos=(%.4f,%.4f,%.4f) asleep=%d heat=%.3f | bounds %s (%.4f,%.4f,%.4f)-(%.4f,%.4f,%.4f) size=(%.4f,%.4f,%.4f)\n",
                id, tb.burn, p.burnDeform, p.axialScale, p.radialScale, p.position.x, p.position.y, p.position.z, (int)p.sleeping, tb.heat,
                ok ? "ok" : "FAIL", mn.x, mn.y, mn.z, mx.x, mx.y, mx.z, mx.x - mn.x, mx.y - mn.y, mx.z - mn.z);
}

// Try several deterministic drop points onto the late-burn (540 s) heap and
// report how the fresh log is physically supported.
static int AimMode(double atTime) {
    const float aims[][2] = { { 0.10f, 0.05f }, { 0.00f, 0.00f }, { 0.02f, -0.03f }, { -0.03f, -0.02f },
                              { 0.04f, 0.02f }, { 0.06f, -0.04f }, { -0.02f, 0.03f }, { 0.08f, -0.02f } };
    for (const auto& a : aims) {
        GameSession s; s.SetSeed(7.0f); s.SettleAll(800);
        if (!PlayToIgnite(s)) { std::printf("aim(%.2f,%.2f): ignite failed\n", a[0], a[1]); continue; }
        StepBurningTo(s, atTime);
        const bool picked = s.TryPickDefault(); const uint32_t rid = s.HoldId();
        s.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg); s.SetAimFromPlane(a[0], a[1]);
        const bool rel = s.Release(true);
        int steps = 0; int asleepRun = 0;
        for (; steps < 600; ++steps) {
            s.StepFixed();
            if (s.World().logPose(rid).sleeping) { if (++asleepRun > 40 && s.BurnTime() > atTime + 5.5) break; } else asleepRun = 0;
        }
        const LogPose fp = s.World().logPose(rid);
        Vec3 fmn{}, fmx{};
        s.World().logColliderBounds(rid, fmn, fmx);
        float supportTop = -1e9f; int supportId = 0; int overlaps = 0;
        const bool onSlab = (fmx.x > -0.465f && fmn.x < 0.465f && fmx.z > -0.45f && fmn.z < 0.14f);
        if (onSlab) { supportTop = 0.012f; supportId = 1005; }
        else { supportTop = 0.0f; supportId = 1001; }
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)rid) continue;
            if (s.Thermal()[(size_t)(id - 1)].bornAt < 0.0 && !s.Thermal()[(size_t)(id - 1)].consumed) continue;
            Vec3 bmn{}, bmx{};
            s.World().logColliderBounds((std::uint32_t)id, bmn, bmx);
            const bool xz = (fmx.x > bmn.x && fmn.x < bmx.x && fmx.z > bmn.z && fmn.z < bmx.z);
            if (xz) {
                ++overlaps;
                if (bmx.y > supportTop) { supportTop = bmx.y; supportId = id; }
            }
        }
        std::printf("at=%.0f aim(%.2f,%.2f) picked=%d rel=%d id=%u rest=(%.4f,%.4f,%.4f) asleep=%d steps=%d bt=%.2f\n",
                    atTime, a[0], a[1], (int)picked, (int)rel, rid, fp.position.x, fp.position.y, fp.position.z, (int)fp.sleeping, steps, s.BurnTime());
        std::printf("   fresh bounds (%.4f,%.4f,%.4f)-(%.4f,%.4f,%.4f) | supportTop=%.5f from id=%d overlaps=%d gap=%.5f (m)\n",
                    fmn.x, fmn.y, fmn.z, fmx.x, fmx.y, fmx.z, supportTop, supportId, overlaps, fmn.y - supportTop);
        {
            const SimBody& ftb = s.Thermal()[(size_t)(rid - 1)];
            std::printf("   fresh thermal: heat=%.4f total=%.3f nsrc=%d src=", ftb.heat, ftb.total, ftb.nsrc);
            for (int k = 0; k < ftb.nsrc; ++k) std::printf("[w%.2f @(%.3f,%.4f,%.3f)] ", ftb.src[k].w, ftb.src[k].x, ftb.src[k].y, ftb.src[k].z);
            std::printf("\n");
            const auto cs = s.LogContactSources(rid);
            std::printf("   fresh contact partners:");
            for (const auto& c : cs) std::printf(" [id=%u w%.2f @(%.3f,%.4f,%.3f)]", c.other, c.w, c.x, c.y, c.z);
            std::printf("\n");
        }
        for (int id = 1; id <= 15; ++id) {
            if (!s.Thermal()[(size_t)(id - 1)].consumed) continue;
            Vec3 bmn{}, bmx{};
            s.World().logColliderBounds((std::uint32_t)id, bmn, bmx);
            std::printf("      fuel id=%d bounds (%.4f,%.4f,%.4f)-(%.4f,%.4f,%.4f)\n", id, bmn.x, bmn.y, bmn.z, bmx.x, bmx.y, bmx.z);
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    const bool sessionMode = argc > 1 && std::strcmp(argv[1], "session") == 0;
    if (argc > 1 && std::strcmp(argv[1], "aim") == 0) return AimMode(540.0);
    if (argc > 1 && std::strcmp(argv[1], "mid") == 0) return AimMode(argc > 2 ? std::atof(argv[2]) : 300.0);
    if (!sessionMode) {
        // ---------------- World-level API checks ----------------
        std::printf("=== World-level burn deformation probe ===\n");
        firelight::world::WorldConfig c = GameSession::MakeConfig();
        World w(c);
        std::printf("world valid=%d err=%s\n", (int)w.valid(), w.lastError().c_str());
        for (int i = 0; i < 600 && !w.allLogsSleeping(); ++i) w.step();
        std::printf("settled=%d step=%llu\n", (int)w.allLogsSleeping(), (unsigned long long)w.stepIndex());
        const uint32_t id = 13; // hearth_0
        LogPose p0 = w.logPose(id);
        std::printf("pristine id=%u mass=%.4f vol=%.6f pos=(%.4f,%.4f,%.4f) scale=(%.3f,%.3f)\n", id, p0.mass, p0.volume, p0.position.x, p0.position.y, p0.position.z, p0.axialScale, p0.radialScale);
        for (float t : { 0.0f, 0.25f, 0.50f, 0.75f, 0.95f, 1.0f }) {
            bool ok = w.setLogBurn(id, t);
            int rebuildSteps = 0;
            w.step();
            while (!w.logPose(id).sleeping && rebuildSteps < 900) { w.step(); ++rebuildSteps; }
            LogPose p = w.logPose(id);
            Vec3 mn{}, mx{};
            w.logColliderBounds(id, mn, mx);
            // expected visual envelope from the published render dims + hull vertices
            const auto& mv = firelight::world::splitwood_assets::kVariants[p.meshVariant];
            const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
            const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
            if (t == 0.0f) {
                float rx0 = 1e9f, rx1 = -1e9f, ry0 = 1e9f, ry1 = -1e9f, rz0 = 1e9f, rz1 = -1e9f;
                for (std::size_t i = 0; i < mv.hull_count; ++i) {
                    const auto& h = mv.hull[i];
                    rx0 = std::min(rx0, h.x); rx1 = std::max(rx1, h.x);
                    ry0 = std::min(ry0, h.y); ry1 = std::max(ry1, h.y);
                    rz0 = std::min(rz0, h.z); rz1 = std::max(rz1, h.z);
                }
                std::printf("   variant=%s hull=%zu rawExtents x[%.4f,%.4f] y[%.4f,%.4f] z[%.4f,%.4f] kx=%.4f kr=%.4f quat=(%.4f,%.4f,%.4f,%.4f)\n",
                            mv.name, mv.hull_count, rx0, rx1, ry0, ry1, rz0, rz1, kx, kr, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
                std::printf("   expected local sizes: axial=%.5f radialX=%.5f radialZ=%.5f\n", (rx1 - rx0) * kx, (ry1 - ry0) * kr, (rz1 - rz0) * kr);
            }
            Vec3 emn{ 1e9f, 1e9f, 1e9f }, emx{ -1e9f, -1e9f, -1e9f };
            auto rot = [&](float x, float y, float z) {
                const auto& q = p.orientation;
                const float tx = 2.0f * (q.y * z - q.z * y), ty = 2.0f * (q.z * x - q.x * z), tz = 2.0f * (q.x * y - q.y * x);
                return Vec3{ x + q.w * tx + (q.y * tz - q.z * ty), y + q.w * ty + (q.z * tx - q.x * tz), z + q.w * tz + (q.x * ty - q.y * tx) };
            };
            for (std::size_t i = 0; i < mv.hull_count; ++i) {
                const auto& h = mv.hull[i];
                const Vec3 b{ -h.y * kr, h.x * kx, h.z * kr };
                const Vec3 v = rot(b.x, b.y, b.z);
                emn.x = std::min(emn.x, v.x + p.position.x); emn.y = std::min(emn.y, v.y + p.position.y); emn.z = std::min(emn.z, v.z + p.position.z);
                emx.x = std::max(emx.x, v.x + p.position.x); emx.y = std::max(emx.y, v.y + p.position.y); emx.z = std::max(emx.z, v.z + p.position.z);
            }
            std::printf("t=%.2f accepted=%d settleSteps=%d mass=%.5f vol=%.6f pos=(%.4f,%.4f,%.4f) scale=(%.4f,%.4f)\n", t, (int)ok, rebuildSteps, p.mass, p.volume, p.position.x, p.position.y, p.position.z, p.axialScale, p.radialScale);
            std::printf("   collider AABB (%.4f,%.4f,%.4f)-(%.4f,%.4f,%.4f)  visual-envelope AABB (%.4f,%.4f,%.4f)-(%.4f,%.4f,%.4f)\n", mn.x, mn.y, mn.z, mx.x, mx.y, mx.z, emn.x, emn.y, emn.z, emx.x, emx.y, emx.z);
            std::printf("   |dMin|=%.5f |dMax|=%.5f (m)\n", std::max({ std::fabs(emn.x - mn.x), std::fabs(emn.y - mn.y), std::fabs(emn.z - mn.z) }), std::max({ std::fabs(emx.x - mx.x), std::fabs(emx.y - mx.y), std::fabs(emx.z - mx.z) }));
        }
        return 0;
    }

    // ---------------- Session-level probe ----------------
    std::printf("=== Session-level burn deformation probe ===\n");
    GameSession s; s.SetSeed(7.0f); s.SettleAll(800);
    std::printf("ignite=%d phase=%d\n", (int)PlayToIgnite(s), (int)s.GetPhase());
    for (double target : { 60.0, 180.0, 300.0, 420.0, 480.0, 540.0 }) {
        StepBurningTo(s, target);
        std::printf("--- bt=%.3f phase=%d asleep=%d active=%d flames=%zu roots=%zu\n", s.BurnTime(), (int)s.GetPhase(), s.AsleepCount(), s.ActiveCount(), s.Flames().size(), s.FireRoots().size());
        for (int id = 1; id <= 15; ++id) if (s.IsBurningMember((std::uint32_t)id)) PrintLog(s, id);
    }
    // refuel at 540 as selftest
    {
        const bool picked = s.TryPickDefault(); const uint32_t rid = s.HoldId();
        s.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg); s.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool rel = s.Release(true);
        std::printf("refuel id=%u picked=%d rel=%d\n", rid, (int)picked, (int)rel);
        for (int i = 0; i < 240; ++i) {
            s.StepFixed();
            if ((i + 1) % 20 == 0 || i < 8) {
                const LogPose p = s.World().logPose(rid);
                const SimBody& tb = s.Thermal()[(size_t)(rid - 1)];
                std::printf("  step=%3d bt=%.3f fresh pos=(%.4f,%.4f,%.4f) asleep=%d heat=%.3f burn=%.4f nsrc=%d w=%.2f\n", i + 1, s.BurnTime(), p.position.x, p.position.y, p.position.z, (int)p.sleeping, tb.heat, tb.burn, tb.nsrc, tb.total);
            }
        }
        for (int id = 1; id <= 15; ++id) if (id == (int)rid || s.IsBurningMember((std::uint32_t)id)) PrintLog(s, id);
        StepBurningTo(s, 600.0);
        std::printf("--- bt=%.3f (>=600) phase=%d asleep=%d\n", s.BurnTime(), (int)s.GetPhase(), s.AsleepCount());
        for (int id = 1; id <= 15; ++id) if (s.IsBurningMember((std::uint32_t)id) || s.Thermal()[(size_t)(id - 1)].consumed) PrintLog(s, id);
        StepBurningTo(s, 605.0);
        std::printf("--- bt=%.3f phase=%d asleep=%d active=%d roots=%zu\n", s.BurnTime(), (int)s.GetPhase(), s.AsleepCount(), s.ActiveCount(), s.FireRoots().size());
        for (int id = 1; id <= 15; ++id) if (id == (int)rid || s.Thermal()[(size_t)(id - 1)].consumed) PrintLog(s, id);
        const double tOut = StepBurningTo(s, 1300.0);
        std::printf("--- end bt=%.3f phase=%d asleep=%d active=%d consumed=%d\n", tOut, (int)s.GetPhase(), s.AsleepCount(), s.ActiveCount(), s.ConsumedCount());
        for (int id = 1; id <= 15; ++id) if (s.Thermal()[(size_t)(id - 1)].consumed) PrintLog(s, id);
    }
    return 0;
}

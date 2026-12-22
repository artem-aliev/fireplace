// Firelight Stage VII-gameplay (stage7-gameplay) вЂ” native session selftest (console, no D3D).
// Links final_session.cpp + stage4_physics.cpp + Jolt.lib and drives the same
// GameSession the game host uses: settle, pickup (jitter), mouse-plane aim,
// quaternion yaw/pitch, throw, landing, settle, ignition, burning, determinism.
//
// [stage7-core] Extended for the ten-minute burn mechanics:
//   * default horizon 600 s; normalized burn curve (60 s -> ~0.128, 600 s -> 1.0)
//   * every burning log is consumed individually: burn = 1.0, terminal ash, no
//     longer a member / heat / flame / light-root source; Jolt body stays at rest
//   * refuel at 540 s: one spare picked from the rack while Burning, thrown into
//     the hearth, heats via real contacts, extends Burning past 600 s to ~1140 s
//   * rekindle after BurnedOut while the ember bed is warm (burn clock resumes)
//   * cold embers do NOT rekindle
//
// Usage: FirelightStage7GameplaySessionTests.exe [--out report.json] [--trace]
#include "../src/final_session.h"
#include "../src/splitwood_collision.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

using namespace finalgame;
using firelight::stage4::LogPose;
using firelight::stage4::Vec3;
using firelight::stage4::Quat;

static bool g_trace = false;
static int g_pass = 0, g_fail = 0;
static std::ostringstream g_json;
static std::vector<std::string> g_checks;

static void check(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_pass; else ++g_fail;
    g_checks.push_back(std::string("{\"name\":\"") + name + "\",\"pass\":" + (ok ? "true" : "false") + ",\"detail\":\"" + detail + "\"}");
    std::printf("[%s] %s %s\n", ok ? "PASS" : "FAIL", name, detail.c_str());
}

static uint64_t fnv(uint64_t h, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
static uint64_t poseDigest(const GameSession& s) {
    uint64_t h = 1469598103934665603ull;
    for (const LogPose& p : s.World().allPoses()) {
        const float f[13] = { (float)p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                              p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, p.held ? 1.0f : 0.0f, p.sleeping ? 1.0f : 0.0f };
        h = fnv(h, f, sizeof(f));
    }
    return h;
}
static std::string hex64(uint64_t v) { char b[32]; std::snprintf(b, sizeof(b), "%016llX", (unsigned long long)v); return b; }
static std::string f6(double v) { char b[64]; std::snprintf(b, sizeof(b), "%.6f", v); return b; }

static void dumpPose(const char* tag, const LogPose& p) {
    std::printf("  %s id=%u pos=(%.4f,%.4f,%.4f) q=(%.4f,%.4f,%.4f,%.4f) v=(%.3f,%.3f,%.3f) w=(%.2f,%.2f,%.2f) held=%d inWorld=%d sleeping=%d\n",
                tag, p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, p.angularVelocity.x, p.angularVelocity.y, p.angularVelocity.z,
                (int)p.held, (int)p.inWorld, (int)p.sleeping);
}

// [stage7-core] shared deterministic throw script (same values as the host's --capture / live E2E)
struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};
// The deterministic refuel throw validated for the spare log that follows ids 11, 10, 12 (id 7).
static const Throw kRefuelThrow = { 0.10f, 0.05f, 96.0f, -8.0f };

// One scripted gentle throw -> wait until that log sleeps (or 1500 steps).  Returns the log id or 0.
static uint32_t ScriptedThrowToRest(GameSession& s, const Throw& t, int* stepsOut = nullptr, bool* inHearthOut = nullptr) {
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
    if (inHearthOut) *inHearthOut = GameSession::InHearth(s.World().logPose(id).position);
    return id;
}

// Fresh settled session -> three scripted throws -> ReadyToIgnite -> ignite.
static bool PlayToIgnite(GameSession& s) {
    for (int k = 0; k < 3; ++k) {
        if (ScriptedThrowToRest(s, kThrows[k]) == 0) return false;
    }
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    if (s.GetPhase() != Phase::ReadyToIgnite) return false;
    return s.TryIgnite();
}

// Step while Burning until the combustion clock reaches `target` or the phase ends.
static double StepBurningTo(GameSession& s, double target, int maxSteps = 60 * 2000) {
    for (int i = 0; i < maxSteps && s.GetPhase() == Phase::Burning && s.BurnTime() < target; ++i) s.StepFixed();
    return s.BurnTime();
}
static double StepToBurnedOut(GameSession& s, int maxSteps = 60 * 2000) {
    for (int i = 0; i < maxSteps && s.GetPhase() == Phase::Burning; ++i) s.StepFixed();
    return s.BurnTime();
}

// ---- [stage8-burnfix] geometry helpers for the burn-deformation checks --------
// The "visible envelope" is the AABB of the very vertices the vertex shader
// draws: split-mesh hull vertices scaled by the render state's effective
// bodyDims (buttRadius*radialScale, 2*halfLength*axialScale) and rotated by the
// body quaternion.  The Jolt hull is built from the same vertices with the same
// scale, so the live collider's tight AABB (World::logColliderBounds, hull
// vertices + convex radius) must equal it to within the convex radius (~0.7 mm).
struct Bounds3 { Vec3 mn; Vec3 mx; };

static Bounds3 LogVisualEnvelope(const LogPose& p) {
    const auto& mv = firelight::stage4::splitwood_assets::kVariants[p.meshVariant];
    const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
    const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
    Bounds3 b{ { 1.0e9f, 1.0e9f, 1.0e9f }, { -1.0e9f, -1.0e9f, -1.0e9f } };
    for (std::size_t i = 0; i < mv.hull_count; ++i) {
        const auto& h = mv.hull[i];
        const Vec3 w = GameSession::QRotate(p.orientation, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float x = w.x + p.position.x, y = w.y + p.position.y, z = w.z + p.position.z;
        b.mn.x = std::min(b.mn.x, x); b.mn.y = std::min(b.mn.y, y); b.mn.z = std::min(b.mn.z, z);
        b.mx.x = std::max(b.mx.x, x); b.mx.y = std::max(b.mx.y, y); b.mx.z = std::max(b.mx.z, z);
    }
    return b;
}

// Same envelope computed ONLY from the GPU frame data (GameRenderState): this
// is what VSMain's splitMeshScale() really multiplies the mesh by.
static Bounds3 LogRenderEnvelope(const GameRenderState& rs, int slot) {
    const int mv = (int)std::lround(rs.bodyXform[slot].w);
    const auto& v = firelight::stage4::splitwood_assets::kVariants[std::clamp(mv, 0, 3)];
    const float kx = rs.bodyDims[slot].y / v.length_m;
    const float kr = rs.bodyDims[slot].x / v.r0_m;
    const auto& q4 = rs.bodyQuat[slot];
    const Quat q{ q4.x, q4.y, q4.z, q4.w };
    const auto& p = rs.bodyPose[slot];
    Bounds3 b{ { 1.0e9f, 1.0e9f, 1.0e9f }, { -1.0e9f, -1.0e9f, -1.0e9f } };
    for (std::size_t i = 0; i < v.hull_count; ++i) {
        const auto& h = v.hull[i];
        const Vec3 w = GameSession::QRotate(q, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float x = w.x + p.x, y = w.y + p.y, z = w.z + p.z;
        b.mn.x = std::min(b.mn.x, x); b.mn.y = std::min(b.mn.y, y); b.mn.z = std::min(b.mn.z, z);
        b.mx.x = std::max(b.mx.x, x); b.mx.y = std::max(b.mx.y, y); b.mx.z = std::max(b.mx.z, z);
    }
    return b;
}

static float BoundsDelta(const Bounds3& a, const Bounds3& b) {
    return std::max({ std::fabs(a.mn.x - b.mn.x), std::fabs(a.mn.y - b.mn.y), std::fabs(a.mn.z - b.mn.z),
                      std::fabs(a.mx.x - b.mx.x), std::fabs(a.mx.y - b.mx.y), std::fabs(a.mx.z - b.mx.z) });
}
static float BoundsDiag(const Bounds3& b) {
    return std::sqrt((b.mx.x - b.mn.x) * (b.mx.x - b.mn.x) + (b.mx.y - b.mn.y) * (b.mx.y - b.mn.y) +
                     (b.mx.z - b.mn.z) * (b.mx.z - b.mn.z));
}
static Bounds3 ColliderEnvelope(const firelight::stage4::World& w, std::uint32_t id) {
    Bounds3 b{};
    if (!w.logColliderBounds(id, b.mn, b.mx)) { b.mn = { 0, 0, 0 }; b.mx = { 0, 0, 0 }; }
    return b;
}
// Highest vertex of a log's VISIBLE transformed hull within `radius` (horizontal)
// of (x,z).  Used to prove a Jolt contact really lies on visible supporting
// geometry rather than on an invisible old hull.
static float SupportVisibleTopNear(const LogPose& p, float x, float z, float radius) {
    const auto& mv = firelight::stage4::splitwood_assets::kVariants[p.meshVariant];
    const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
    const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
    float top = -1.0e9f;
    for (std::size_t i = 0; i < mv.hull_count; ++i) {
        const auto& h = mv.hull[i];
        const Vec3 w = GameSession::QRotate(p.orientation, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float dx = w.x + p.position.x - x, dz = w.z + p.position.z - z;
        if (dx * dx + dz * dz <= radius * radius) top = std::max(top, w.y + p.position.y);
    }
    return top;
}

int main(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--out" && i + 1 < argc) outPath = argv[++i];
        else if (std::string(argv[i]) == "--trace") g_trace = true;
    }
    g_json << "{\n";
    GameSession s;
    s.SetSeed(7.0f);
    check(s.World().valid(), "world_valid", s.World().valid() ? std::string(s.World().engineName()) : s.World().lastError());
    check(s.World().logCount() == 15, "log_count_15", std::to_string(s.World().logCount()));
    // [stage7-core] default ten-minute constants (a process-level env override must not be set for this suite)
    {
        char b[256];
        std::snprintf(b, sizeof(b), "kBurnTimeMax=%.1f kBurnEnd=%.3f kEmberTau=%.1f kRekindleEmber=%.3f burnScale=%.2f", kBurnTimeMax, (double)kBurnEnd, kEmberTau, (double)kRekindleEmber, s.BurnScale());
        check(kBurnTimeMax == 600.0 && kBurnEnd == 1.0f && kEmberTau > 30.0 && kRekindleEmber > 0.0f && s.BurnScale() == 1.0, "default_burn_constants_600s_scale1", b);
    }
    char buf[768];

    // ---- 1. initial settle ------------------------------------------------------
    bool settled = s.SettleAll(600);
    std::snprintf(buf, sizeof(buf), "steps=%llu t=%.3f asleep=%d active=%d", (unsigned long long)s.World().stepIndex(), s.World().timeSeconds(), s.AsleepCount(), s.ActiveCount());
    check(settled && s.AsleepCount() == 15, "initial_settle_all_15_asleep", buf);
    if (g_trace) for (const LogPose& p : s.World().allPoses()) dumpPose("initial", p);
    {
        int rackOk = 0, hearthOk = 0;
        for (const LogPose& p : s.World().allPoses()) {
            if (p.id <= 12) { if (p.position.x > 0.7f && p.position.x < 1.5f && p.position.y > 0.2f) ++rackOk; }
            else if (GameSession::InHearth(p.position)) ++hearthOk;
        }
        std::snprintf(buf, sizeof(buf), "rack=%d hearth=%d", rackOk, hearthOk);
        check(rackOk == 12 && hearthOk == 3, "initial_layout_rack12_hearth3", buf);
    }
    std::snprintf(buf, sizeof(buf), "energy t=%.3f poseDigest=%s", s.World().timeSeconds(), hex64(poseDigest(s)).c_str());
    g_json << "\"initial\":{\"steps\":" << s.World().stepIndex() << ",\"time\":" << s.World().timeSeconds() << ",\"poseDigest\":\"" << hex64(poseDigest(s)) << "\"},\n";

    // ---- 2. pickup: body leaves the solver, deterministic +-10 deg jitter ---------
    const uint64_t digestBeforePick = poseDigest(s);
    const uint32_t expectPick = s.World().suggestPickLog();
    const LogPose beforePick = s.World().logPose(expectPick);
    check(s.TryPickDefault(), "pickup_default");
    const uint32_t pickId = s.HoldId();
    const float jitDeg = s.World().heldJitterYaw(pickId) * 180.0f / 3.14159265358979f;
    std::snprintf(buf, sizeof(buf), "id=%u jitter=%.5f deg held=%d inWorld=%d logsInWorld=%d", pickId, jitDeg, (int)s.World().isHeld(pickId), (int)s.World().logPose(pickId).inWorld, (int)s.World().lastStepStats().inWorldLogs);
    check(pickId >= 1 && pickId <= 12 && std::fabs(jitDeg) <= 10.0001f && std::fabs(jitDeg) > 1.0e-4f && s.IsHolding(), "pickup_spare_log_with_pm10_jitter", buf);
    {
        LogPose p = s.World().logPose(pickId);
        dumpPose("held-after-pick", p);
        const Quat expectQ = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, jitDeg * 3.14159265358979f / 180.0f), beforePick.orientation);
        const float dq = std::fabs(std::fabs(p.orientation.x * expectQ.x + p.orientation.y * expectQ.y + p.orientation.z * expectQ.z + p.orientation.w * expectQ.w) - 1.0f);
        const float angleDeg = 2.0f * std::acos(std::min(1.0f, std::fabs(p.orientation.x * beforePick.orientation.x + p.orientation.y * beforePick.orientation.y + p.orientation.z * beforePick.orientation.z + p.orientation.w * beforePick.orientation.w))) * 180.0f / 3.14159265358979f;
        std::snprintf(buf, sizeof(buf), "pickupSerial=%llu jitter=%.5f deg, measured pose turn=%.5f deg, quatMatchErr=%.2e", (unsigned long long)s.World().pickupSerial(), jitDeg, angleDeg, dq);
        check(expectPick == pickId && dq < 2.0e-4f && std::fabs(angleDeg - std::fabs(jitDeg)) < 0.05f, "pickup_turned_like_a_toss_about_world_Y", buf);
    }

    // ---- 3. held body ignores collisions while dragged through the room ----------
    {
        int othersMoved = 0;
        std::uint32_t stepsRun = 0;
        for (int i = 0; i < 40; ++i) {
            const float t = (float)i / 39.0f;
            s.SetAimFromPlane(1.10f - 1.30f * t, 0.20f - 0.25f * t);
            s.StepFixed(); ++stepsRun;
            const LogPose p = s.World().logPose(pickId);
            if (!p.held || p.inWorld) { check(false, "held_stays_out_of_solver"); break; }
            if (g_trace && i < 4) dumpPose("drag", p);
        }
        LogPose p = s.World().logPose(pickId);
        std::snprintf(buf, sizeof(buf), "after %u steps held=%d inWorld=%d pos=(%.3f,%.3f,%.3f) others_asleep=%d", stepsRun, (int)p.held, (int)p.inWorld, p.position.x, p.position.y, p.position.z, s.AsleepCount());
        check(p.held && !p.inWorld && s.AsleepCount() == 14, "held_log_excluded_from_solver_while_dragged", buf);
        (void)digestBeforePick; (void)othersMoved;
    }

    // ---- 4. mouse XZ + arrow yaw/pitch are quaternion rotations ------------------
    {
        s.SetAimFromPlane(0.20f, 0.15f);
        LogPose p0 = s.World().logPose(pickId);
        float yaw0 = 0, pitch0 = 0;
        s.AimAngles(yaw0, pitch0);
        const float jr = s.World().heldJitterYaw(pickId);
        const Quat aim0 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p0.orientation);
        bool leftOk = s.TurnYaw(-3.0f * kAimStepDeg);
        s.SetAimFromPlane(0.33f, -0.02f);
        LogPose p1 = s.World().logPose(pickId);
        float yaw1 = 0, pitch1 = 0; s.AimAngles(yaw1, pitch1);
        const Quat aim1 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p1.orientation);
        const Quat expect = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -3.0f * kAimStepDeg * 3.14159265f / 180.0f), aim0);
        const float dq = std::fabs(std::fabs(aim1.x * expect.x + aim1.y * expect.y + aim1.z * expect.z + aim1.w * expect.w) - 1.0f);
        std::snprintf(buf, sizeof(buf), "yaw %.2f->%.2f deg quatMatchErr=%.2e", yaw0, yaw1, dq);
        check(leftOk && dq < 2.0e-4f, "arrow_left_rotates_aim_quat_about_world_Y", buf);
        check(std::fabs(p1.position.x - 0.33f) < 1e-4f && std::fabs(p1.position.z + 0.02f) < 1e-4f && std::fabs(p1.position.y - kHoldPlaneY) < 1e-4f,
              "mouse_plane_moves_held_body_xz", "pos=(" + f6(p1.position.x) + "," + f6(p1.position.y) + "," + f6(p1.position.z) + ")");
        bool upOk = s.TiltPitch(+2.0f * kAimStepDeg);
        bool upOk2 = s.TiltPitch(+2.0f * kAimStepDeg);
        LogPose p2 = s.World().logPose(pickId);
        float yaw2 = 0, pitch2 = 0; s.AimAngles(yaw2, pitch2);
        float cr[3] = { 1.0f, 0.0f, 0.0f };
        Stage4CameraRightAxis(kStage4CameraAzimuthDeg, cr[0], cr[1], cr[2]);
        const Quat aim2 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p2.orientation);
        const Quat expectP = GameSession::QMul(GameSession::QAxisAngle(cr[0], cr[1], cr[2], +32.0f * 3.14159265f / 180.0f), aim1);
        const float dqP = std::fabs(std::fabs(aim2.x * expectP.x + aim2.y * expectP.y + aim2.z * expectP.z + aim2.w * expectP.w) - 1.0f);
        int accepted = 0;
        for (int i = 0; i < 20; ++i) { if (s.TiltPitch(+kAimStepDeg)) ++accepted; }
        float yaw3 = 0, pitch3 = 0; s.AimAngles(yaw3, pitch3);
        std::snprintf(buf, sizeof(buf), "pitch %.2f -> %.2f deg, after +160deg more: %.2f deg (%d edits accepted, limit stops the rest; quatMatchErr=%.2e)", pitch0, pitch2, pitch3, accepted, dqP);
        check(upOk && upOk2 && std::fabs(pitch2 - pitch0) > 20.0f && std::fabs(pitch3) > 55.0f && std::fabs(pitch3) <= 68.5f && accepted <= 6 && dqP < 2.0e-4f, "arrow_up_dn_pitch_about_camera_right_clamped", buf);
        const Vec3 ax = GameSession::QRotate(p2.orientation, { 0, 1, 0 });
        std::snprintf(buf, sizeof(buf), "poseAxis=(%.3f,%.3f,%.3f) expectYaw=%.1f expectPitch=%.1f", ax.x, ax.y, ax.z, yaw2, pitch2);
        check(std::fabs(ax.y - std::sin(pitch2 * 3.14159265f / 180.0f)) < 0.03f, "held_body_pose_carries_quaternion_rotation", buf);
    }

    // ---- 5. release with velocity: real flight, contact, settle ------------------
    {
        s.SetAimFromPlane(0.10f, 0.16f);
        s.SetAimOrientationDeg(180.0f, -8.0f);
        LogPose pre = s.World().logPose(pickId);
        const bool rel = s.Release(true);
        const ActionInfo ai = s.LastAction();
        LogPose post = s.World().logPose(pickId);
        std::snprintf(buf, sizeof(buf), "release=%d id=%u v=(%.3f,%.3f,%.3f) w=(%.3f,%.3f,%.3f) jitter already in pose", (int)rel, ai.logId, ai.velocity.x, ai.velocity.y, ai.velocity.z, ai.angularVelocity.x, ai.angularVelocity.y, ai.angularVelocity.z);
        check(rel && post.inWorld && !post.held && pre.held && std::fabs(post.orientation.x - pre.orientation.x) < 1e-4f, "release_reinserts_held_body_with_velocity", buf);
        double maxSpeed = 0.0; int firstContactStep = -1; int asleepStep = -1; int touchedLog = 0;
        g_json << "\"throw\":{\"releaseVelocity\":[" << ai.velocity.x << "," << ai.velocity.y << "," << ai.velocity.z << "],\"releaseAngular\":[" << ai.angularVelocity.x << "," << ai.angularVelocity.y << "," << ai.angularVelocity.z << "],\"trajectory\":[";
        bool firstTraj = true;
        for (int i = 0; i < 720; ++i) {
            s.StepFixed();
            LogPose p = s.World().logPose(pickId);
            const float sp = std::sqrt(p.linearVelocity.x * p.linearVelocity.x + p.linearVelocity.y * p.linearVelocity.y + p.linearVelocity.z * p.linearVelocity.z);
            if (sp > maxSpeed) maxSpeed = sp;
            bool logContact = false;
            for (const auto& c : s.World().contacts()) if (c.bodyA == pickId || c.bodyB == pickId) { logContact = true; break; }
            if (logContact && firstContactStep < 0) firstContactStep = i + 1;
            if (logContact) ++touchedLog;
            if (g_trace && i < 30) { std::printf("   flight step %d: ", i + 1); dumpPose("", p); }
            if (i < 400 && (i % 2) == 0) { if (!firstTraj) g_json << ","; firstTraj = false; g_json << "[" << p.position.x << "," << p.position.y << "," << p.position.z << "]"; }
            if (p.sleeping && asleepStep < 0 && firstContactStep > 0) { asleepStep = i + 1; break; }
        }
        LogPose fin = s.World().logPose(pickId);
        const bool inHearth = GameSession::InHearth(fin.position);
        std::snprintf(buf, sizeof(buf), "contactStep=%d contactSteps=%d asleepAt=%d rest=(%.4f,%.4f,%.4f) inHearth=%d placed=%d settledPlaced=%d phase=%ls",
                      firstContactStep, touchedLog, asleepStep, fin.position.x, fin.position.y, fin.position.z, (int)inHearth, s.PlacedCount(), s.PlacedSettledCount(), PhaseNameW(s.GetPhase()));
        check(firstContactStep > 0 && asleepStep > 0 && inHearth, "thrown_log_flies_contacts_and_settles_in_hearth", buf);
        g_json << "],\"rest\":[" << fin.position.x << "," << fin.position.y << "," << fin.position.z << "],\"firstContactStep\":" << firstContactStep << ",\"asleepStep\":" << asleepStep << ",\"maxSpeed\":" << maxSpeed << ",\"inHearth\":" << (inHearth ? "true" : "false") << "},\n";
    }

    // ---- 6. scripted playthrough -> ignite -> ten-minute burn -> ash / embers ----
    s.Reset();
    s.SetSeed(7.0f);
    s.SettleAll(600);
    int totalFlightSteps = 0;
    int throwSteps[3] = { 0, 0, 0 };
    for (int k = 0; k < 3; ++k) {
        const uint32_t idGuess = s.World().suggestPickLog();
        int steps = 0; bool inHearth = false;
        const uint32_t id = ScriptedThrowToRest(s, kThrows[k], &steps, &inHearth);
        throwSteps[k] = steps; totalFlightSteps += steps;
        LogPose p = s.World().logPose(id ? id : idGuess);
        std::snprintf(buf, sizeof(buf), "id=%u steps=%d asleep=%d pos=(%.4f,%.4f,%.4f) inHearth=%d placed=%d settled=%d phase=%ls", id, steps, (int)p.sleeping, p.position.x, p.position.y, p.position.z, (int)inHearth, s.PlacedCount(), s.PlacedSettledCount(), PhaseNameW(s.GetPhase()));
        check(id != 0 && p.sleeping && inHearth, ("scripted_throw_" + std::to_string(k + 1) + "_settles_in_hearth").c_str(), buf);
        g_json << "\"throw" << (k + 1) << "\":{\"id\":" << id << ",\"steps\":" << steps << ",\"pos\":[" << p.position.x << "," << p.position.y << "," << p.position.z << "]},\n";
    }
    {
        int waitSteps = 0;
        for (; waitSteps < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++waitSteps) s.StepFixed();
        std::snprintf(buf, sizeof(buf), "extra settle steps=%d placed=%d settled=%d asleep=%d phase=%ls", waitSteps, s.PlacedCount(), s.PlacedSettledCount(), s.AsleepCount(), PhaseNameW(s.GetPhase()));
        check(s.GetPhase() == Phase::ReadyToIgnite, "pile_relaxes_after_last_impact_gate_opens", buf);
    }
    check(s.GetPhase() == Phase::ReadyToIgnite && s.PlacedCount() >= 3 && s.PlacedSettledCount() >= 3, "three_settled_hearth_logs_unlock_ignition", std::string("phase=") + std::to_string((int)s.GetPhase()));
    const uint64_t readyDigest = poseDigest(s);
    const bool ignited = s.TryIgnite();
    check(ignited && s.GetPhase() == Phase::Burning, "space_gate_ignites_to_burning", std::string("phase=") + std::to_string((int)s.GetPhase()));
    {
        std::string ids;
        for (int id = 1; id <= 15; ++id) if (s.IsBurningMember((std::uint32_t)id)) { if (!ids.empty()) ids += ","; ids += std::to_string(id); }
        std::snprintf(buf, sizeof(buf), "members=[%s] fuelEnd=%.2f", ids.c_str(), s.FuelEndTime());
        check(s.BurningCount() == 6 && s.FuelEndTime() == 600.0, "six_batch_members_fuel_deadline_600", buf);
    }
    g_json << "\"ready\":{\"placed\":" << s.PlacedCount() << ",\"settled\":" << s.PlacedSettledCount() << ",\"poseDigest\":\"" << hex64(readyDigest) << "\",\"ignited\":" << (ignited ? "true" : "false") << "},\n\"burn\":{\"horizon\":" << kBurnTimeMax << ",\"samples\":[";

    const double marks[] = { 1, 2, 3, 5, 10, 20, 30, 60, 120, 180, 240, 300, 360, 420, 480, 510, 540, 560, 580, 590, 595, 598, 600 };
    const int nMarks = (int)(sizeof(marks) / sizeof(marks[0]));
    int markIdx = 0; bool firstSample = true;
    float maxHeat = 0.0f, maxBurn = 0.0f; int peakFlames = 0, peakRoots = 0; double firstFlameT = -1.0, firstRootT = -1.0;
    double burnAt60 = -1, burnAt300 = -1, burnAt540 = -1, heatAt60 = -1; int flamesAt60 = -1, rootsAt60 = -1;
    int burnSteps = 0;
    for (int i = 0; i < 60 * 660 && s.GetPhase() == Phase::Burning; ++i) {
        s.StepFixed(); ++burnSteps;
        const double bt = s.BurnTime();
        maxHeat = std::max(maxHeat, s.MeanHeat()); maxBurn = std::max(maxBurn, s.MeanBurn());
        peakFlames = std::max(peakFlames, (int)s.Flames().size());
        peakRoots = std::max(peakRoots, (int)s.FireRoots().size());
        if (firstFlameT < 0.0 && !s.Flames().empty()) firstFlameT = bt;
        if (firstRootT < 0.0 && !s.FireRoots().empty()) firstRootT = bt;
        while (markIdx < nMarks && bt + 1.0e-9 >= marks[markIdx]) {
            if (!firstSample) g_json << ",";
            firstSample = false;
            g_json << "{\"t\":" << f6(bt) << ",\"mark\":" << marks[markIdx] << ",\"heat\":" << f6(s.MeanHeat()) << ",\"burn\":" << f6(s.MeanBurn()) << ",\"flames\":" << s.Flames().size()
                   << ",\"roots\":" << s.FireRoots().size() << ",\"burning\":" << s.BurningCount() << ",\"consumed\":" << s.ConsumedCount() << "}";
            if (marks[markIdx] == 60) { burnAt60 = s.MeanBurn(); heatAt60 = s.MeanHeat(); flamesAt60 = (int)s.Flames().size(); rootsAt60 = (int)s.FireRoots().size(); }
            if (marks[markIdx] == 300) burnAt300 = s.MeanBurn();
            if (marks[markIdx] == 540) burnAt540 = s.MeanBurn();
            ++markIdx;
        }
    }
    const double tOut = s.BurnTime();
    g_json << "],\"burnout\":" << f6(tOut) << ",\"maxHeat\":" << f6(maxHeat) << ",\"maxBurn\":" << f6(maxBurn) << ",\"peakFlames\":" << peakFlames << ",\"peakRoots\":" << peakRoots << "},\n";
    std::snprintf(buf, sizeof(buf), "burnTime=%.3f phase=%ls maxHeat=%.3f maxBurn=%.3f peakFlames=%d peakRoots=%d firstFlameT=%.3f firstRootT=%.3f", tOut, PhaseNameW(s.GetPhase()), maxHeat, maxBurn, peakFlames, peakRoots, firstFlameT, firstRootT);
    check(burnSteps > 60 && maxHeat > 0.5f && peakFlames > 5 && firstFlameT > 0.0 && firstFlameT < 3.0 && firstRootT > 0.0 && firstRootT < 2.0, "burning_heats_from_real_contacts_and_spawns_flames", buf);
    std::snprintf(buf, sizeof(buf), "burn@60s=%.4f (expected ~0.1277) burn@300s=%.4f burn@540s=%.4f", burnAt60, burnAt300, burnAt540);
    check(std::fabs(burnAt60 - 0.1277) < 0.008 && std::fabs(burnAt300 - 0.5926) < 0.015 && std::fabs(burnAt540 - 0.9470) < 0.015, "normalized_burn_curve_60s_300s_540s", buf);
    std::snprintf(buf, sizeof(buf), "at 60 s: heat=%.3f flames=%d roots=%d", heatAt60, flamesAt60, rootsAt60);
    check(heatAt60 > 0.9 && flamesAt60 > 5 && rootsAt60 > 10, "visible_flames_and_contact_roots_at_60s_despite_burn_0.128", buf);
    std::snprintf(buf, sizeof(buf), "burnout=%.4f s, delta from 600=%.4f s, phase=%ls", tOut, tOut - 600.0, PhaseNameW(s.GetPhase()));
    check(s.GetPhase() == Phase::BurnedOut && std::fabs(tOut - 600.0) <= 0.5, "single_batch_burns_out_at_600s", buf);

    // per-log terminal state
    int consumed = 0, consumedBurnOne = 0, activeLeft = 0; std::string ashIds, notConsumed;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
        if (tb.consumed) {
            ++consumed; if (tb.burn >= 1.0 - 1e-12) ++consumedBurnOne;
            if (!ashIds.empty()) ashIds += ","; ashIds += std::to_string(id);
        } else if (tb.bornAt >= 0.0 || tb.burn > 0.0) { if (!notConsumed.empty()) notConsumed += ","; notConsumed += std::to_string(id); }
        if (s.IsBurningMember((std::uint32_t)id)) ++activeLeft;
    }
    std::snprintf(buf, sizeof(buf), "consumed=[%s] burn==1:%d activeMembers=%d BurningCount=%d ConsumedCount=%d notConsumed=[%s]", ashIds.c_str(), consumedBurnOne, activeLeft, s.BurningCount(), s.ConsumedCount(), notConsumed.c_str());
    check(consumed == 6 && consumedBurnOne == 6 && activeLeft == 0 && s.BurningCount() == 0 && s.ConsumedCount() == 6 && s.MeanBurn() == 0.0f, "all_six_logs_consumed_burn_eq_1_terminal_not_active", buf);
    check(s.Flames().empty() && s.FireRoots().empty() && s.MeanHeat() == 0.0f, "no_flame_particles_or_fire_roots_after_all_consumed", "flames=" + std::to_string(s.Flames().size()) + " roots=" + std::to_string(s.FireRoots().size()));
    // [stage8-burnfix] The final collapse replaces every hull with its low coal
    // lump in the consumption step; the lumps then settle under gravity, so wait
    // for the ember bed to come to rest before asserting the all-asleep state.
    int ashSettleSteps = 0;
    for (; ashSettleSteps < 240 && s.AsleepCount() < 15; ++ashSettleSteps) s.StepFixed();
    {
        std::snprintf(buf, sizeof(buf), "emberHeat=%.4f emberCount=%d EmbersWarm=%d asleep=%d active=%d settleSteps=%d", s.EmberHeat(), s.EmberCount(), (int)s.EmbersWarm(), s.AsleepCount(), s.ActiveCount(), ashSettleSteps);
        check(s.EmbersWarm() && s.EmberHeat() > 0.85f && s.EmberCount() == 6 && s.AsleepCount() == 15 && s.ActiveCount() == 0 && s.World().logCount() == 15, "ember_bed_residual_heat_and_ash_bodies_at_rest", buf);
    }
    {
        // render state: consumed logs are fully converted (burn 1), carry ZERO live fire/heat, and spawn no roots
        GameRenderState rs; s.BuildRenderState(rs);
        int ashSlots = 0, ashFlagsOk = 0, ashZeroFire = 0, ashBurnOne = 0; float ashEmberSum = 0.0f; int flagsOk = 0;
        const auto& ids = s.World().logIds();
        for (int i = 0; i < rs.bodyCount; ++i) {
            const int id = (int)ids[(size_t)i];
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            const unsigned fl = (unsigned)std::lround(rs.bodyFuelInfo[i].w);
            if (tb.consumed) {
                ++ashSlots;
                if ((fl & 1u) == 0u && (fl & 2u) != 0u && (fl & 4u) != 0u) ++ashFlagsOk;
                if (rs.bodyFuel[i].z == 0.0f && rs.bodyThermal[i].z == 0.0f && rs.bodyThermal[i].x == 0.0f) ++ashZeroFire;
                if (rs.bodyFuel[i].x == 1.0f && rs.bodyDims[i].z == 1.0f) ++ashBurnOne;
                ashEmberSum += rs.bodyFuel[i].w;
            } else if (fl & 1u) ++flagsOk;
        }
        std::snprintf(buf, sizeof(buf), "roots=%d flames=%d ashSlots=%d flagsOk=%d zeroFire=%d burnOne=%d activeFlags=%d bodyFuel[ash].w.sum=%.3f burningCount=%d consumedCount=%d fuelEnd=%.2f emberHeat=%.3f viewMode=%d",
                      rs.rootCount, rs.flameCount, ashSlots, ashFlagsOk, ashZeroFire, ashBurnOne, flagsOk, ashEmberSum, rs.burningCount, rs.consumedCount, rs.fuelEndClockSeconds, rs.emberHeat, rs.viewMode);
        check(rs.rootCount == 0 && rs.flameCount == 0 && ashSlots == 6 && ashFlagsOk == 6 && ashZeroFire == 6 && ashBurnOne == 6 && flagsOk == 0 && ashEmberSum > 5.0f && rs.burningCount == 0 && rs.consumedCount == 6 && rs.fuelEndClockSeconds == 600.0f && rs.emberHeat > 0.85f && rs.viewMode == 1, "render_state_ash_is_terminal_zero_fire_and_exposes_ember_telemetry", buf);
    }
    {
        // ember bed cools only on the combustion clock, phase stays BurnedOut, no resurrection
        double emberAt[5] = {}; int k = 0;
        for (int i = 0; i < 60 * 900; ++i) {
            s.StepFixed();
            if ((i + 1) % (60 * 180) == 0 && k < 5) emberAt[k++] = s.EmberHeat();
        }
        bool allBurnOne = true; for (int id = 1; id <= 15; ++id) { const SimBody& tb = s.Thermal()[(size_t)(id - 1)]; if (tb.consumed && tb.burn < 1.0 - 1e-12) allBurnOne = false; }
        std::snprintf(buf, sizeof(buf), "emberHeat after 180/360/540/720/900 s = %.4f/%.4f/%.4f/%.4f/%.4f phase=%ls burnClock=%.3f consumed=%d", emberAt[0], emberAt[1], emberAt[2], emberAt[3], emberAt[4], PhaseNameW(s.GetPhase()), s.BurnTime(), s.ConsumedCount());
        check(s.GetPhase() == Phase::BurnedOut && emberAt[0] < 0.80 && emberAt[1] < emberAt[0] && emberAt[2] < emberAt[1] && emberAt[4] < kRekindleEmber && !s.EmbersWarm() && allBurnOne && s.ConsumedCount() == 6 && std::fabs(s.BurnTime() - tOut) < 1e-9, "embers_cool_while_burned_out_without_resurrection", buf);
        g_json << "\"bcool\":{\"emberAfter180\":" << emberAt[0] << ",\"emberAfter360\":" << emberAt[1] << ",\"emberAfter540\":" << emberAt[2] << ",\"emberAfter720\":" << emberAt[3] << ",\"emberAfter900\":" << emberAt[4] << "},\n";
    }

    // ---- 7. refuel at 540 s: add a rack log while Burning -> fire continues past 600 s ----
    {
        GameSession r; r.SetSeed(7.0f); r.SettleAll(600);
        const bool rIgn = PlayToIgnite(r);
        check(rIgn && r.GetPhase() == Phase::Burning, "refuel_scenario_ignites", std::string("phase=") + std::to_string((int)r.GetPhase()));
        StepBurningTo(r, 540.0);
        double minB = 1.0, maxB = 0.0; int mem = 0; double maxBorn = -1.0;
        for (int id = 1; id <= 15; ++id) { const SimBody& tb = r.Thermal()[(size_t)(id - 1)]; if (r.IsBurningMember((std::uint32_t)id)) { ++mem; minB = std::min(minB, tb.burn); maxB = std::max(maxB, tb.burn); maxBorn = std::max(maxBorn, tb.bornAt); } }
        std::snprintf(buf, sizeof(buf), "bt=%.3f phase=%ls members=%d burn[min=%.4f max=%.4f] fuelEnd=%.2f", r.BurnTime(), PhaseNameW(r.GetPhase()), mem, minB, maxB, r.FuelEndTime());
        check(mem == 6 && std::fabs(minB - 0.9497) < 0.01 && std::fabs(maxB - 0.9497) < 0.01 && maxBorn == 0.0 && r.FuelEndTime() == 600.0, "at_540s_six_members_at_95pct_deadline_still_600", buf);
        const bool picked = r.TryPickDefault();
        const uint32_t rid = r.HoldId();
        check(picked && r.IsHolding() && r.GetPhase() == Phase::Burning && rid >= 1 && rid <= 12, "rack_pick_allowed_while_burning", std::string("picked=") + std::to_string((int)picked) + " id=" + std::to_string(rid) + " phaseCode=" + std::to_string((int)r.GetPhase()));
        r.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        r.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool rrel = r.Release(true);
        check(rrel && r.GetPhase() == Phase::Burning && r.BurningCount() == 6, "release_while_burning_keeps_existing_fire", std::string("release=") + std::to_string((int)rrel));
        int joinSteps = -1; double joinClock = -1.0;
        for (int i = 0; i < 240; ++i) {
            r.StepFixed();
            const SimBody& nb = r.Thermal()[(size_t)(rid - 1)];
            if (joinSteps < 0 && r.IsBurningMember(rid) && nb.nsrc > 0) { joinSteps = i + 1; joinClock = r.BurnTime(); }
        }
        // [stage8-burnfix] A landed log can be woken again when a neighbouring
        // shrinking hull is rebuilt (the pile has to settle onto the new hull);
        // it sleeps again ~0.55 s later.  Wait for that sleep before checking.
        int refuelSettleSteps = 0;
        for (; refuelSettleSteps < 240 && !r.World().logPose(rid).sleeping; ++refuelSettleSteps) r.StepFixed();
        const SimBody& nb = r.Thermal()[(size_t)(rid - 1)];
        const LogPose np = r.World().logPose(rid);
        std::snprintf(buf, sizeof(buf), "id=%u joinedContactAtStep=%d bt_join=%.3f refuelSettleSteps=%d rest=(%.4f,%.4f,%.4f) asleep=%d heat=%.4f burn=%.4f clock=%.3f bornAt=%.4f", rid, joinSteps, joinClock, refuelSettleSteps, np.position.x, np.position.y, np.position.z, (int)np.sleeping, nb.heat, nb.burn, nb.burnClock, nb.bornAt);
        check(joinSteps > 0 && r.IsBurningMember(rid) && !nb.consumed && r.IsHolding() == false && np.sleeping && GameSession::InHearth(np.position), "refuel_log_enrolls_lands_in_hearth_and_sleeps", buf);
        // [stage8-burnfix] At 540 s the original six logs have collapsed to low
        // charcoal lumps, so the fresh log lands on the hearth slab in front of
        // them: three slab contact patches (0.6 each) -> equilibrium heat
        // 1-exp(-1.15*1.8) = 0.874 instead of the old invisible-pedestal > 0.9.
        check(nb.heat > 0.8 && nb.burn > 0.004 && nb.burn < 0.02 && nb.burnClock > 2.5 && r.BurningCount() == 7 && std::fabs(nb.bornAt - 540.0) < 0.05, "refuel_log_heats_via_real_contacts_and_starts_own_progress",
              "heat=" + f6(nb.heat) + " burn=" + f6(nb.burn) + " burnClock=" + f6(nb.burnClock) + " bornAt=" + f6(nb.bornAt));
        // originals kept their own clocks, are not reset by the refuel
        bool origOk = true; double origMin = 1.0, origMax = 0.0;
        for (int id = 1; id <= 15; ++id) { if (id == (int)rid) continue; const SimBody& tb = r.Thermal()[(size_t)(id - 1)]; if (tb.bornAt == 0.0 && r.IsBurningMember((std::uint32_t)id)) { origMin = std::min(origMin, tb.burn); origMax = std::max(origMax, tb.burn); if (tb.burnClock < 540.0 || tb.bornAt != 0.0) origOk = false; } }
        check(origOk && origMin > 0.9497 && origMax < 0.97 && r.FuelEndTime() > 1139.0 && r.FuelEndTime() < 1140.5, "refuel_does_not_reset_other_logs_and_extends_fuel_end_to_~1140",
              "origBurn[min=" + f6(origMin) + " max=" + f6(origMax) + "] fuelEnd=" + f6(r.FuelEndTime()));
        {
            GameRenderState rr; r.BuildRenderState(rr);
            int slot = -1; const auto& ids = r.World().logIds();
            for (int i = 0; i < rr.bodyCount; ++i) if ((int)ids[(size_t)i] == (int)rid) slot = i;
            const bool slotOk = slot >= 0 && rr.bodyFuel[slot].z > 0.99f && rr.bodyFuel[slot].w == 0.0f && (std::lround(rr.bodyFuelInfo[slot].w) & 1) != 0 && (std::lround(rr.bodyFuelInfo[slot].w) & 2) == 0 && rr.bodyThermal[slot].z > 0.5f;
            std::snprintf(buf, sizeof(buf), "slot=%d fire=%.3f heat=%.3f flags=%ld burn=%.4f burningCount=%d viewMode=%d", slot, rr.bodyFuel[slot].z, rr.bodyThermal[slot].x, std::lround(rr.bodyFuelInfo[slot].w), rr.bodyFuel[slot].x, rr.burningCount, rr.viewMode);
            check(slotOk && rr.burningCount == 7 && rr.viewMode == 1 && rr.fuelEndClockSeconds > 1139.0f, "render_state_shows_seven_live_members_and_extended_deadline", buf);
        }
        {
            // [stage8-burnfix / stage8-jitterfix] late-burn refuel (540 s, old
            // logs at ~95 % burn = stage 19/20: thin ~2 cm radius remnants).  The
            // fresh log must rest on REAL visible supports: the hearth slab/floor
            // itself or the remaining VISIBLE wood hull of an old log (possibly
            // both).  With the staged collider the deterministic landing point is
            // supported by wood + slab, so every cached contact is verified against
            // its visible support surface (slab top 0.012 / floor 0.0 / highest
            // visible hull vertex of the partner within 35 mm horizontally)
            // instead of assuming slab-only contact.  Invisible full-size hulls
            // would give wood contacts centimetres above the shrunken partner hull
            // -> worstWoodGap > 0.0035 m, which still fails.
            const auto cs = r.LogContactSources(rid);
            const Bounds3 fb = ColliderEnvelope(r.World(), rid);
            int floorP = 0, woodP = 0; float woodW = 0.0f, worstWoodGap = -1.0e9f, worstFloorGap = -1.0e9f;
            for (const auto& c : cs) {
                if (c.other >= 1u && c.other <= 15u) {
                    ++woodP; woodW += c.w;
                    const LogPose partner = r.World().logPose(c.other);
                    const float top = SupportVisibleTopNear(partner, c.x, c.z, 0.035f);
                    worstWoodGap = std::max(worstWoodGap, c.y - top);
                } else if (c.other == 1005u) { ++floorP; worstFloorGap = std::max(worstFloorGap, c.y - 0.012f); }
                else if (c.other == 1001u) { ++floorP; worstFloorGap = std::max(worstFloorGap, c.y - 0.0f); }
            }
            const float bottomGap = fb.mn.y - 0.012f;
            const bool onSlab = (floorP > 0) && worstFloorGap <= 0.0035f && std::fabs(bottomGap) <= 0.0035f;
            const bool onWood = (woodP > 0) && worstWoodGap <= 0.0035f && bottomGap >= -0.005f && bottomGap <= 1.0f;
            std::snprintf(buf, sizeof(buf), "lateRefuel: contacts=%zu floorPatches=%d woodPatches=%d woodWeight=%.2f worstFloorGap=%.5f worstWoodGap=%.5f colliderBottomAboveSlab=%.5f sleeping=%d heat=%.4f",
                          cs.size(), floorP, woodP, woodW, worstFloorGap, worstWoodGap, bottomGap, (int)np.sleeping, nb.heat);
            check(cs.size() >= 1 && (onSlab || onWood) &&
                  (woodP == 0 || worstWoodGap <= 0.0035f) && (floorP == 0 || worstFloorGap <= 0.0035f),
                  "lateburn_refuel_rests_on_visible_wood_or_slab_not_on_the_old_full_hulls", buf);
            g_json << "\"refuelLateBurn\":{\"contacts\":" << cs.size() << ",\"woodPatches\":" << woodP << ",\"woodWeight\":" << f6(woodW)
                   << ",\"worstFloorGap\":" << f6(worstFloorGap) << ",\"worstWoodGap\":" << f6(worstWoodGap) << ",\"colliderBottomAboveSlab\":" << f6(bottomGap) << "},\n";
        }
        // pass the original 600 s deadline: the old six must be consumed, the fresh log still burning
        StepBurningTo(r, 605.0);
        int oldConsumed = 0, oldActive = 0, oldBurnOne = 0; std::string oldIds;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)rid) continue;
            const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed) { ++oldConsumed; if (tb.burn >= 1.0 - 1e-12) ++oldBurnOne; if (!oldIds.empty()) oldIds += ","; oldIds += std::to_string(id); }
            if (r.IsBurningMember((std::uint32_t)id)) ++oldActive;
        }
        const SimBody& nb2 = r.Thermal()[(size_t)(rid - 1)];
        const double burnAt605 = nb2.burn;          // value at the 605 s checkpoint (nb2 is a live reference)
        std::snprintf(buf, sizeof(buf), "bt=%.3f phase=%ls burning=%d consumed=%d fresh{burn=%.4f heat=%.4f clock=%.2f bornAt=%.4f} oldConsumed=%d oldBurnOne=%d oldActive=%d fuelEnd=%.3f",
                      r.BurnTime(), PhaseNameW(r.GetPhase()), r.BurningCount(), r.ConsumedCount(), nb2.burn, nb2.heat, nb2.burnClock, nb2.bornAt, oldConsumed, oldBurnOne, oldActive, r.FuelEndTime());
        check(r.GetPhase() == Phase::Burning && r.BurningCount() == 1 && r.IsBurningMember(rid) && !nb2.consumed && oldConsumed == 6 && oldBurnOne == 6 && oldActive == 0 && r.ConsumedCount() == 6, "past_600s_original_batch_consumed_but_fresh_log_keeps_burning", buf);
        check(nb2.heat > 0.8 && nb2.burn > 0.10 && nb2.burn < 0.20 && r.EmbersWarm() && !r.Flames().empty() && !r.FireRoots().empty(), "fresh_log_and_ember_bed_carry_flames_past_600s",
              "burn=" + f6(nb2.burn) + " flames=" + std::to_string(r.Flames().size()) + " roots=" + std::to_string(r.FireRoots().size()) + " emberHeat=" + f6(r.EmberHeat()));
        {
            GameRenderState rr; r.BuildRenderState(rr);
            int ashes = 0, ashZero = 0, live = 0, liveFire = 0; const auto& ids = r.World().logIds();
            for (int i = 0; i < rr.bodyCount; ++i) {
                const int id = (int)ids[(size_t)i];
                const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
                const unsigned fl = (unsigned)std::lround(rr.bodyFuelInfo[i].w);
                if (tb.consumed) { ++ashes; if (rr.bodyFuel[i].z == 0.0f && rr.bodyThermal[i].x == 0.0f && rr.bodyThermal[i].z == 0.0f) ++ashZero; }
                else if (fl & 1u) { ++live; if (rr.bodyFuel[i].z > 0.5f && rr.bodyThermal[i].z > 0.3f) ++liveFire; }
            }
            std::snprintf(buf, sizeof(buf), "roots=%d flames=%d burningCount=%d ashes=%d ashZeroFire=%d live=%d liveFire=%d fuelEnd=%.2f", rr.rootCount, rr.flameCount, rr.burningCount, ashes, ashZero, live, liveFire, rr.fuelEndClockSeconds);
            check(rr.rootCount > 0 && rr.flameCount > 0 && rr.burningCount == 1 && ashes == 6 && ashZero == 6 && live == 1 && liveFire == 1 && rr.fuelEndClockSeconds > 1139.0f, "render_state_at_605s_only_fresh_log_is_a_live_source", buf);
        }
        const double refuelBornAt = nb2.bornAt;
        const double rEnd = StepToBurnedOut(r);
        // [stage8-burnfix] the last collapse happens at rEnd; let the lumps settle.
        int rEndSettleSteps = 0;
        for (; rEndSettleSteps < 240 && r.AsleepCount() < 15; ++rEndSettleSteps) r.StepFixed();
        std::snprintf(buf, sizeof(buf), "finalBurnClock=%.3f expected bornAt+600=%.3f delta=%.3f phase=%ls consumed=%d burning=%d asleep=%d settleSteps=%d", rEnd, refuelBornAt + 600.0, rEnd - (refuelBornAt + 600.0), PhaseNameW(r.GetPhase()), r.ConsumedCount(), r.BurningCount(), r.AsleepCount(), rEndSettleSteps);
        check(r.GetPhase() == Phase::BurnedOut && std::fabs(rEnd - (refuelBornAt + 600.0)) <= 0.5 && r.ConsumedCount() == 7 && r.BurningCount() == 0 && r.AsleepCount() == 15, "refueled_batch_burns_out_at_own_bornAt_plus_600", buf);
        check(rEnd > 600.0 && r.EmbersWarm(), "refuel_extended_fire_beyond_original_deadline", "extendedBy=" + f6(rEnd - 600.0));
        g_json << "\"refuel\":{\"addedAt\":540.0,\"id\":" << rid << ",\"joinStep\":" << joinSteps << ",\"joinClock\":" << f6(joinClock) << ",\"bornAt\":" << f6(refuelBornAt) << ",\"fuelEnd\":" << f6(refuelBornAt + kBurnTimeMax)
               << ",\"finalBurnClock\":" << f6(rEnd) << ",\"burnAt605\":" << f6(burnAt605) << ",\"consumed\":" << r.ConsumedCount() << "},\n";
    }

    // ---- 8. BurnedOut -> add a log onto warm embers -> rekindle (clock resumes, not reset) ----
    {
        GameSession k; k.SetSeed(7.0f); k.SettleAll(600);
        const bool kIgn = PlayToIgnite(k);
        const double kOut = StepToBurnedOut(k);
        check(kIgn && k.GetPhase() == Phase::BurnedOut && k.EmbersWarm() && k.EmberHeat() > 0.9f, "rekindle_scenario_reaches_burned_out_with_warm_embers", "burnedOutAt=" + f6(kOut) + " emberHeat=" + f6(k.EmberHeat()));
        const bool kpick = k.TryPickDefault();
        const uint32_t kid = k.HoldId();
        check(kpick && k.IsHolding() && k.GetPhase() == Phase::BurnedOut, "rack_pick_allowed_after_burned_out", "id=" + std::to_string(kid));
        k.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        k.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool krel = k.Release(true);
        int rekindleSteps = -1; bool stayedOutInFlight = false; double outClockBeforeRekindle = k.BurnTime();
        for (int i = 0; i < 180; ++i) {
            k.StepFixed();
            if (k.GetPhase() == Phase::BurnedOut) stayedOutInFlight = true;
            if (rekindleSteps < 0 && k.GetPhase() == Phase::Burning) { rekindleSteps = i + 1; break; }
        }
        check(krel && rekindleSteps > 1 && stayedOutInFlight && k.GetPhase() == Phase::Burning, "burned_out_rekindles_when_log_lands_on_warm_embers", "rekindleStep=" + std::to_string(rekindleSteps));
        check(std::fabs(k.BurnTime() - outClockBeforeRekindle) < 1e-9, "rekindle_keeps_paused_burn_clock_then_resumes", "clockAtRekindle=" + f6(k.BurnTime()) + " burnedOutClock=" + f6(outClockBeforeRekindle));
        for (int i = 0; i < 180; ++i) k.StepFixed();
        const SimBody& kb = k.Thermal()[(size_t)(kid - 1)];
        const LogPose kp = k.World().logPose(kid);
        std::snprintf(buf, sizeof(buf), "phase=%ls burning=%d consumed=%d fresh{id=%u heat=%.4f burn=%.4f clock=%.3f bornAt=%.4f} bt=%.3f flames=%zu roots=%zu asleep=%d", PhaseNameW(k.GetPhase()), k.BurningCount(), k.ConsumedCount(), kid, kb.heat, kb.burn, kb.burnClock, kb.bornAt, k.BurnTime(), k.Flames().size(), k.FireRoots().size(), k.AsleepCount());
        check(k.GetPhase() == Phase::Burning && k.BurningCount() == 1 && k.ConsumedCount() == 6 && k.IsBurningMember(kid) && !kb.consumed && kb.heat > 0.8 && kb.burn > 0.003 && k.Flames().size() > 0 && k.FireRoots().size() > 0 && k.AsleepCount() == 15, "rekindled_log_heats_from_embers_and_creates_new_fire", buf);
        check(kp.sleeping && GameSession::InHearth(kp.position) && k.BurnTime() > outClockBeforeRekindle + 2.9 && k.BurnTime() < outClockBeforeRekindle + 3.15, "rekindled_clock_resumes_from_the_pause_value", "bt=" + f6(k.BurnTime()));
        int stillConsumed = 0, resurrected = 0;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)kid) continue;
            const SimBody& tb = k.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed && tb.burn >= 1.0 - 1e-12) ++stillConsumed;
            if (k.IsBurningMember((std::uint32_t)id)) ++resurrected;
        }
        check(stillConsumed == 6 && resurrected == 0, "rekindle_does_not_resurrect_consumed_logs", "stillConsumed=" + std::to_string(stillConsumed) + " resurrected=" + std::to_string(resurrected));
        const double kEndExpected = kb.bornAt + kBurnTimeMax;
        check(std::fabs(k.FuelEndTime() - kEndExpected) < 1e-6 && k.FuelEndTime() > 1200.0, "rekindle_deadline_is_bornAt_plus_600", "fuelEnd=" + f6(k.FuelEndTime()) + " bornAt=" + f6(kb.bornAt));
        {
            GameRenderState kr; k.BuildRenderState(kr);
            int slot = -1; const auto& ids = k.World().logIds();
            for (int i = 0; i < kr.bodyCount; ++i) if ((int)ids[(size_t)i] == (int)kid) slot = i;
            check(slot >= 0 && kr.burningCount == 1 && kr.consumedCount == 6 && kr.rootCount > 0 && kr.bodyFuel[slot].z > 0.9f && kr.bodyFuel[slot].x > 0.003f, "render_state_rekindled_member_is_live_again", "roots=" + std::to_string(kr.rootCount) + " burning=" + std::to_string(kr.burningCount));
        }
        const double kEnd = StepToBurnedOut(k);
        std::snprintf(buf, sizeof(buf), "finalBurnClock=%.3f expected bornAt+600=%.3f delta=%.3f phase=%ls consumed=%d burning=%d", kEnd, kEndExpected, kEnd - kEndExpected, PhaseNameW(k.GetPhase()), k.ConsumedCount(), k.BurningCount());
        check(k.GetPhase() == Phase::BurnedOut && std::fabs(kEnd - kEndExpected) <= 0.5 && k.ConsumedCount() == 7 && k.BurningCount() == 0 && kEnd > 1200.0, "rekindled_batch_burns_out_at_bornAt_plus_600", buf);
        g_json << "\"rekindle\":{\"burnedOutAt\":" << f6(kOut) << ",\"id\":" << kid << ",\"rekindleStep\":" << rekindleSteps << ",\"bornAt\":" << f6(kb.bornAt) << ",\"finalBurnClock\":" << f6(kEnd) << ",\"fuelEnd\":" << f6(kEndExpected) << ",\"consumed\":" << k.ConsumedCount() << "},\n";
    }

    // ---- 9. cold embers: a thrown log lands but does NOT rekindle ----
    {
        GameSession c; c.SetSeed(7.0f); c.SettleAll(600);
        const bool cIgn = PlayToIgnite(c);
        const double cOut = StepToBurnedOut(c);
        for (int i = 0; i < 60 * 800; ++i) c.StepFixed();       // ember bed cools on the combustion clock while BurnedOut
        const float coldEmber = c.EmberHeat();
        check(cIgn && c.GetPhase() == Phase::BurnedOut && coldEmber < kRekindleEmber && !c.EmbersWarm() && std::fabs(c.BurnTime() - cOut) < 1e-9, "cold_embers_fall_below_rekindle_threshold_burnedout_clock_paused", "emberHeat=" + f6(coldEmber) + " burnClock=" + f6(c.BurnTime()));
        const bool cpick = c.TryPickDefault();
        const uint32_t cid = c.HoldId();
        c.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        c.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool crel = c.Release(true);
        for (int i = 0; i < 60 * 6; ++i) c.StepFixed();
        const SimBody& cb = c.Thermal()[(size_t)(cid - 1)];
        const LogPose cp = c.World().logPose(cid);
        std::snprintf(buf, sizeof(buf), "picked=%d id=%u release=%d rest=(%.4f,%.4f,%.4f) asleep=%d inHearth=%d member=%d joined=%d heat=%.4f burn=%.4f clock=%.3f phase=%ls burning=%d burnClock=%.3f",
                      (int)cpick, cid, (int)crel, cp.position.x, cp.position.y, cp.position.z, (int)cp.sleeping, (int)GameSession::InHearth(cp.position), (int)c.IsBurningMember(cid), (int)(cb.bornAt >= 0.0), cb.heat, cb.burn, cb.burnClock, PhaseNameW(c.GetPhase()), c.BurningCount(), c.BurnTime());
        check(cpick && crel && cp.sleeping && GameSession::InHearth(cp.position), "cold_throw_still_physically_lands_in_hearth", buf);
        check(c.GetPhase() == Phase::BurnedOut && c.BurningCount() == 0 && !c.IsBurningMember(cid) && !cb.consumed && cb.bornAt < 0.0 && cb.heat == 0.0 && cb.burn == 0.0 && cb.burnClock == 0.0 && std::fabs(c.BurnTime() - cOut) < 1e-9 && c.ConsumedCount() == 6, "throwing_into_cold_ash_does_not_rekindle_or_heat_the_log", buf);
        g_json << "\"coldEmbers\":{\"burnedOutAt\":" << f6(cOut) << ",\"id\":" << cid << ",\"emberHeat\":" << f6(coldEmber) << ",\"phase\":\"" << (c.GetPhase() == Phase::BurnedOut ? "BurnedOut" : "other") << "\"},\n";
    }

    // ---- 10. determinism: same seed/script -> same pose digest after 300 steps --------
    {
        GameSession a, b;
        a.SetSeed(7.0f); b.SetSeed(7.0f);
        a.SettleAll(600); b.SettleAll(600);
        const uint64_t ha = poseDigest(a), hb = poseDigest(b);
        check(ha == hb, "two_worlds_settle_bit_identical", hex64(ha));
        a.TryPickDefault(); b.TryPickDefault();
        a.SetAimOrientationDeg(150.0f, 20.0f); b.SetAimOrientationDeg(150.0f, 20.0f);
        a.SetAimFromPlane(0.4f, 0.2f); b.SetAimFromPlane(0.4f, 0.2f);
        const float jita = a.World().heldJitterYaw(a.HoldId()), jitb = b.World().heldJitterYaw(b.HoldId());
        a.Release(true); b.Release(true);
        for (int i = 0; i < 300; ++i) { a.StepFixed(); b.StepFixed(); }
        const uint64_t da = poseDigest(a), db = poseDigest(b);
        std::snprintf(buf, sizeof(buf), "jitterA=%.6f jitterB=%.6f digestA=%s digestB=%s", jita, jitb, hex64(da).c_str(), hex64(db).c_str());
        check(da == db && jita == jitb, "same_script_same_quaternion_poses_and_flames", buf);
        g_json << "\"determinism\":{\"poseDigestA\":\"" << hex64(da) << "\",\"poseDigestB\":\"" << hex64(db) << "\",\"jitterDeg\":" << (jita * 180.0f / 3.14159265f) << "},\n";
    }

    // ---- 11. reset restores a fresh world ------------------------------------------
    {
        // reuse the cold-embers session? no: fresh deterministic reset check on a dedicated world
        GameSession z; z.SetSeed(7.0f); z.SettleAll(600); PlayToIgnite(z);
        StepBurningTo(z, 30.0);
        const uint64_t d0 = poseDigest(z);
        z.Reset();
        check(z.GetPhase() == Phase::Gathering && z.PlacedCount() == 0 && z.HoldId() == 0 && z.World().stepIndex() == 0 && z.BurningCount() == 0 && z.ConsumedCount() == 0 && z.EmberHeat() == 0.0f && z.FuelEndTime() == 0.0 && poseDigest(z) != d0, "reset_recreates_pristine_world");
        z.SettleAll(600);
        check(z.AsleepCount() == 15 && z.PlacedCount() == 0 && z.BurnTime() == 0.0, "reset_world_settles_again");
    }

    // =====================================================================
    // 12. [stage8-burnfix] synchronized burn deformation: the Jolt hull and the
    //     rendered mesh shrink with the SAME body-local transform; mass/inertia
    //     follow the remaining hull volume; consumed logs end as low lumps.
    // =====================================================================
    {
        // (a) World API: one hearth log shrunk to 25 / 50 / 75 / 95 / 100 %.
        firelight::stage4::World w(GameSession::MakeConfig());
        for (int i = 0; i < 1200 && !w.allLogsSleeping(); ++i) w.step();
        const std::uint32_t wid = 13;
        const LogPose wp0 = w.logPose(wid);
        const Bounds3 ce0 = ColliderEnvelope(w, wid);
        const Bounds3 ve0 = LogVisualEnvelope(wp0);
        float vol0 = 0.0f, mass0 = 0.0f;
        w.logColliderMetrics(wid, vol0, mass0);
        const float delta0 = BoundsDelta(ce0, ve0);
        bool envOk = w.valid() && w.allLogsSleeping() && delta0 < 0.0025f;
        bool deformOk = envOk;
        bool massOk = true;
        bool monotone = true;
        float prevDiag = BoundsDiag(ce0);
        std::string detail = "id=13 pristine envDelta=" + f6(delta0);
        float envWorst[5] = {}, volFrac[5] = {}, massFrac[5] = {};
        const float tsamp[5] = { 0.25f, 0.50f, 0.75f, 0.95f, 1.00f };
        for (int k = 0; k < 5; ++k) {
            const float t = tsamp[k];
            // [stage8-jitterfix] setLogBurn applies a discrete stage of the curve:
            // the hull AND the rendered scale use burnDeformForStage(stage); the
            // applied progress is burnStageProgress(stage).  The shape is still
            // the same continuous curve sampled at that stage threshold.
            const int stage = firelight::stage4::World::burnStageFor(t);
            const firelight::stage4::BurnDeform want = firelight::stage4::World::burnDeformForStage(stage);
            const float appliedProgress = firelight::stage4::World::burnStageProgress(stage);
            const bool acc = w.setLogBurn(wid, t);
            int st = 0;
            w.step();
            while (!w.logPose(wid).sleeping && st < 900) { w.step(); ++st; }
            const LogPose p = w.logPose(wid);
            const Bounds3 ce = ColliderEnvelope(w, wid);
            const Bounds3 ve = LogVisualEnvelope(p);
            const float delta = BoundsDelta(ce, ve);
            float vol = 0.0f, mass = 0.0f;
            w.logColliderMetrics(wid, vol, mass);
            const float ratio = want.axialScale * want.radialScale * want.radialScale;
            volFrac[k] = vol / vol0; massFrac[k] = mass / mass0; envWorst[k] = delta;
            const bool scalesOk = std::fabs(p.axialScale - want.axialScale) < 1.0e-5f &&
                                  std::fabs(p.radialScale - want.radialScale) < 1.0e-5f &&
                                  std::fabs(p.burnDeform - appliedProgress) < 1.0e-5f &&
                                  w.logBurnStage(wid) == stage;
            const bool ratioOk = std::fabs(volFrac[k] - ratio) < 0.02f * ratio + 1.0e-6f &&
                                 std::fabs(massFrac[k] - ratio) < 0.02f * ratio + 1.0e-6f;
            const float diag = BoundsDiag(ce);
            if (!(acc && scalesOk && delta < 0.0025f && st < 900)) deformOk = false;
            if (!ratioOk) massOk = false;
            if (!(diag < prevDiag - 1.0e-3f)) monotone = false;
            prevDiag = diag;
            char sub[192];
            std::snprintf(sub, sizeof(sub), " | t=%.2f stage=%d/20 applied=%.4f ax=%.4f rad=%.4f envDelta=%.5f volFrac=%.4f diag=%.4f settle=%d",
                          t, stage, p.burnDeform, p.axialScale, p.radialScale, delta, volFrac[k], diag, st);
            detail += sub;
        }
        check(deformOk, "burn_collider_matches_visible_log_envelope_at_25_50_75_95_100", detail);
        check(massOk && monotone, "burn_collider_volume_mass_and_size_follow_the_remaining_hull",
              "massFrac[.25,.5,.75,.95,1]=" + f6(massFrac[0]) + "," + f6(massFrac[1]) + "," + f6(massFrac[2]) + "," + f6(massFrac[3]) + "," + f6(massFrac[4]));
        // determinism of the incremental rebuild: two identical worlds, same requests, same hulls.
        {
            firelight::stage4::World a(GameSession::MakeConfig()), b(GameSession::MakeConfig());
            for (int i = 0; i < 1200 && !(a.allLogsSleeping() && b.allLogsSleeping()); ++i) { a.step(); b.step(); }
            for (int rep = 0; rep < 2; ++rep) {
                for (float t : tsamp) {
                    a.setLogBurn(wid, t); b.setLogBurn(wid, t);
                    for (int s = 0; s < 20; ++s) { a.step(); b.step(); }
                }
            }
            const Bounds3 ba = ColliderEnvelope(a, wid), bb = ColliderEnvelope(b, wid);
            const LogPose pa = a.logPose(wid), pb = b.logPose(wid);
            const bool same = BoundsDelta(ba, bb) == 0.0f && a.logShapeRevision(wid) == b.logShapeRevision(wid) &&
                              pa.position.x == pb.position.x && pa.position.y == pb.position.y && pa.position.z == pb.position.z &&
                              pa.mass == pb.mass;
            std::snprintf(buf, sizeof(buf), "revisionA=%llu revisionB=%llu boundsDelta=%.8f posDelta=(%.8f,%.8f,%.8f)",
                          (unsigned long long)a.logShapeRevision(wid), (unsigned long long)b.logShapeRevision(wid),
                          BoundsDelta(ba, bb), pa.position.x - pb.position.x, pa.position.y - pb.position.y, pa.position.z - pb.position.z);
            check(same, "burn_hull_rebuild_is_deterministic", buf);
        }
        g_json << "\"burnDeform\":{\"worldId\":" << wid << ",\"pristineEnvDelta\":" << f6(delta0)
               << ",\"envDelta\":[" << f6(envWorst[0]) << "," << f6(envWorst[1]) << "," << f6(envWorst[2]) << "," << f6(envWorst[3]) << "," << f6(envWorst[4]) << "]"
               << ",\"volFrac\":[" << f6(volFrac[0]) << "," << f6(volFrac[1]) << "," << f6(volFrac[2]) << "," << f6(volFrac[3]) << "," << f6(volFrac[4]) << "]},\n";
    }
    {
        // (b) Live session: per-log shrink while burning, checked against the GPU frame.
        GameSession b; b.SetSeed(7.0f); b.SettleAll(800);
        const bool bIgn = PlayToIgnite(b);
        firelight::stage4::World& bw = b.World();
        float initVol[16] = {}; Bounds3 initBounds[16] = {}; float initMass[16] = {};
        for (int id = 1; id <= 15; ++id) { const LogPose p = bw.logPose((std::uint32_t)id); initVol[id] = p.volume; initMass[id] = p.mass; initBounds[id] = ColliderEnvelope(bw, (std::uint32_t)id); }
        bool sessOk = bIgn;
        float prevRadial = 1.0e9f, prevVolSum = 1.0e9f;
        float firstRadial = 0.0f, lastRadial = 0.0f, firstVolSum = 0.0f, lastVolSum = 0.0f, worstEnvDelta = 0.0f, worstDimsErr = 0.0f;
        int minMembers = 99;
        const double marks[5] = { 60.0, 180.0, 300.0, 420.0, 540.0 };
        for (int k = 0; k < 5; ++k) {
            StepBurningTo(b, marks[k]);
            GameRenderState rs; b.BuildRenderState(rs);
            const auto& ids = bw.logIds();
            float radialSum = 0.0f, volSum = 0.0f; int nm = 0;
            for (int i = 0; i < rs.bodyCount; ++i) {
                const std::uint32_t id = ids[(size_t)i];
                if (!b.IsBurningMember(id)) continue;
                const LogPose p = bw.logPose(id);
                const float ex = std::fabs(rs.bodyDims[i].x - p.buttRadius * p.radialScale);
                const float ey = std::fabs(rs.bodyDims[i].y - 2.0f * p.halfLength * p.axialScale);
                worstDimsErr = std::max(worstDimsErr, std::max(ex, ey));
                const float d = BoundsDelta(ColliderEnvelope(bw, id), LogRenderEnvelope(rs, i));
                worstEnvDelta = std::max(worstEnvDelta, d);
                radialSum += p.radialScale; volSum += p.volume; ++nm;
            }
            if (nm == 0) { sessOk = false; break; }
            minMembers = std::min(minMembers, nm);
            const float radialMean = radialSum / (float)nm;
            if (k == 0) { firstRadial = radialMean; firstVolSum = volSum; }
            if (k == 4) { lastRadial = radialMean; lastVolSum = volSum; }
            if (!(radialMean < prevRadial - 1.0e-4f) || !(volSum < prevVolSum - 1.0e-5f)) sessOk = false;
            prevRadial = radialMean; prevVolSum = volSum;
        }
        if (!(worstDimsErr < 3.0e-6f && worstEnvDelta < 0.0025f && minMembers == 6)) sessOk = false;
        if (!(firstRadial < 0.92f && lastRadial < 0.45f && lastVolSum < 0.12f * firstVolSum)) sessOk = false;
        std::snprintf(buf, sizeof(buf), "ign=%d members=%d radialMean@60=%.4f @540=%.4f volSumRatio540/60=%.4f worstEnvDelta=%.5f worstDimsErr=%.7f",
                      (int)bIgn, minMembers, firstRadial, lastRadial, lastVolSum / std::max(firstVolSum, 1.0e-9f), worstEnvDelta, worstDimsErr);
        check(sessOk, "live_burning_logs_continuously_shrink_collider_and_rendered_dims_together", buf);
        // Burn out: every consumed log is a low lump collider, not the original log hull.
        const double bOut = StepToBurnedOut(b);
        int settleSteps = 0;
        for (; settleSteps < 360 && b.AsleepCount() < 15; ++settleSteps) b.StepFixed();
        int lumps = 0, lumpsOk = 0; float worstLumpDelta = 0.0f, worstVolFrac = 0.0f, worstMassRatio = 0.0f;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = b.Thermal()[(size_t)(id - 1)];
            if (!tb.consumed) continue;
            ++lumps;
            const LogPose p = bw.logPose((std::uint32_t)id);
            float vol = 0.0f, mass = 0.0f; bw.logColliderMetrics((std::uint32_t)id, vol, mass);
            const Bounds3 ce = ColliderEnvelope(bw, (std::uint32_t)id), ve = LogVisualEnvelope(p);
            const float d = BoundsDelta(ce, ve);
            const float wantRatio = 0.42f * 0.30f * 0.30f;     // axial * radial^2 of burnDeformFor(1)
            const float volRatio = vol / initVol[id];
            worstLumpDelta = std::max(worstLumpDelta, d);
            worstVolFrac = std::max(worstVolFrac, volRatio);
            worstMassRatio = std::max(worstMassRatio, std::fabs(mass / initMass[id] - wantRatio));
            const bool isLump = p.burnDeform >= 1.0f && std::fabs(p.axialScale - 0.42f) < 1.0e-5f &&
                                std::fabs(p.radialScale - 0.30f) < 1.0e-5f &&
                                std::fabs(volRatio - wantRatio) < 0.002f && d < 0.0025f &&
                                BoundsDiag(ce) < 0.62f * BoundsDiag(initBounds[id]);
            if (isLump) ++lumpsOk;
        }
        std::snprintf(buf, sizeof(buf), "burnedOutAt=%.3f phase=%ls settleSteps=%d asleep=%d lumps=%d lumpsOk=%d worstEnvDelta=%.5f worstVolFrac=%.5f (full log = 1.0) worstMassRatioErr=%.6f",
                      bOut, PhaseNameW(b.GetPhase()), settleSteps, b.AsleepCount(), lumps, lumpsOk, worstLumpDelta, worstVolFrac, worstMassRatio);
        check(b.GetPhase() == Phase::BurnedOut && lumps == 6 && lumpsOk == 6 && b.AsleepCount() == 15, "consumed_logs_leave_only_low_lump_colliders_matching_the_visible_coals", buf);
        g_json << "\"burnSession\":{\"ignited\":" << (bIgn ? "true" : "false") << ",\"radialMean60\":" << f6(firstRadial) << ",\"radialMean540\":" << f6(lastRadial)
               << ",\"worstEnvDelta\":" << f6(worstEnvDelta) << ",\"lumpVolumeFraction\":" << f6(worstVolFrac) << ",\"lumpWorstEnvDelta\":" << f6(worstLumpDelta) << "},\n";
    }
    {
        // (c) Mid-burn refuel: a fresh log dropped onto the 300 s pile (old logs
        // still ~half size) must be supported by the VISIBLE remaining logs.  We
        // read the real Jolt contact patches of the fresh log (what thermally
        // supports it) and verify each wood contact lies on the supporting log's
        // rendered hull within 3.5 mm.  The old visual-only build had contacts on
        // full-size hulls while the rendering showed much smaller logs -> fail.
        GameSession m; m.SetSeed(7.0f); m.SettleAll(800);
        const bool mIgn = PlayToIgnite(m);
        StepBurningTo(m, 300.0);
        const bool mpick = m.TryPickDefault();
        const std::uint32_t fid = m.HoldId();
        m.SetAimOrientationDeg(96.0f, -8.0f);
        m.SetAimFromPlane(-0.02f, 0.03f);
        const bool mrel = m.Release(true);
        int msteps = 0;
        for (; msteps < 1500; ++msteps) {
            m.StepFixed();
            const SimBody& ftb = m.Thermal()[(size_t)(std::clamp((int)fid - 1, 0, 14))];
            if (m.World().logPose(fid).sleeping && ftb.burnClock > 2.0) break;
        }
        const LogPose fp = m.World().logPose(fid);
        const SimBody& ftb = m.Thermal()[(size_t)(fid - 1)];
        const auto cs = m.LogContactSources(fid);
        float woodW = 0.0f, woodMaxY = -1.0e9f, worstWoodGap = -1.0e9f, worstFloorGap = -1.0e9f;
        int woodPatches = 0, floorPatches = 0;
        for (const auto& c : cs) {
            if (c.other >= 1u && c.other <= 15u) {
                woodPatches++;
                woodW += c.w;
                woodMaxY = std::max(woodMaxY, c.y);
                const LogPose partner = m.World().logPose(c.other);
                const float top = SupportVisibleTopNear(partner, c.x, c.z, 0.035f);
                worstWoodGap = std::max(worstWoodGap, c.y - top);
            } else if (c.other == 1005u) {
                floorPatches++;
                worstFloorGap = std::max(worstFloorGap, c.y - 0.012f);
            } else if (c.other == 1001u) {
                floorPatches++;
                worstFloorGap = std::max(worstFloorGap, c.y - 0.0f);
            }
        }
        const bool mOk = mIgn && mpick && mrel && fp.sleeping && m.IsBurningMember(fid) && ftb.heat > 0.9f &&
                         woodPatches >= 1 && woodW >= 2.0f && woodMaxY > 0.012f + 0.012f &&
                         worstWoodGap <= 0.0035f && worstFloorGap <= 0.0035f;
        std::snprintf(buf, sizeof(buf), "at=300s id=%u steps=%d rest=(%.4f,%.4f,%.4f) asleep=%d heat=%.4f totalWeight=%.2f woodPatches=%d woodWeight=%.2f woodMaxContactY=%.4f floorPatches=%d worstWoodSupportGap=%.5f worstFloorGap=%.5f",
                      fid, msteps, fp.position.x, fp.position.y, fp.position.z, (int)fp.sleeping, ftb.heat, ftb.total, woodPatches, woodW, woodMaxY, floorPatches, worstWoodGap, worstFloorGap);
        check(mOk, "midburn_refuel_rests_on_the_visible_remaining_logs_not_on_air", buf);
        g_json << "\"refuelMidBurn\":{\"at\":" << f6(m.BurnTime()) << ",\"id\":" << fid << ",\"restY\":" << f6(fp.position.y)
               << ",\"heat\":" << f6(ftb.heat) << ",\"woodPatches\":" << woodPatches << ",\"woodWeight\":" << f6(woodW)
               << ",\"woodMaxContactY\":" << f6(woodMaxY) << ",\"worstWoodSupportGap\":" << f6(worstWoodGap)
               << ",\"worstFloorGap\":" << f6(worstFloorGap) << "},\n";
    }

    // ---- [stage8-jitterfix] staged / hysteretic burn collapse -------------------
    {
        // (a) World API: stage curve is the continuous curve sampled at equal
        // throttle steps; applied shape is HELD between thresholds; one rebuild
        // per stage, and only while the body sleeps (unless it stays awake and
        // falls firelight::stage4::kBurnMaxPendingStages behind); collapse never goes backwards.
        using firelight::stage4::World;
        using firelight::stage4::BurnDeform;
        const std::uint32_t sid = 13;
        World w(GameSession::MakeConfig());
        for (int i = 0; i < 1500 && !w.allLogsSleeping(); ++i) w.step();
        const bool settled0 = w.allLogsSleeping() && w.logBurnStage(sid) == 0 && w.logShapeRevision(sid) == 0;
        const float t1 = World::burnStageProgress(1), t2 = World::burnStageProgress(2),
                    t3 = World::burnStageProgress(3), t4 = World::burnStageProgress(4);
        bool curveOk = (World::burnStageFor(0.0f) == 0 && World::burnStageFor(1.0f) == firelight::stage4::kBurnStageCount);
        float worstCurveErr = 0.0f;
        for (int k = 1; k <= firelight::stage4::kBurnStageCount; ++k) {
            const BurnDeform sd = World::burnDeformForStage(k);
            const BurnDeform cd = World::burnDeformFor(World::burnStageProgress(k));
            worstCurveErr = std::max(worstCurveErr, std::max(std::fabs(sd.axialScale - cd.axialScale), std::fabs(sd.radialScale - cd.radialScale)));
            if (!(sd.axialScale < World::burnDeformForStage(k - 1).axialScale && sd.radialScale < World::burnDeformForStage(k - 1).radialScale)) curveOk = false;
            if (World::burnStageFor(World::burnStageProgress(k)) != k) curveOk = false;
        }
        const BurnDeform d1 = World::burnDeformForStage(1), d2 = World::burnDeformForStage(2);
        w.setLogBurn(sid, t1 * 0.98f);                        // below the stage-1 threshold: held pristine
        const LogPose pb = w.logPose(sid);
        const bool belowHeld = w.logShapeRevision(sid) == 0 && w.logBurnStage(sid) == 0 && w.logBurnApplied(sid) == 0.0f &&
                               pb.radialScale == 1.0f && pb.axialScale == 1.0f;
        w.setLogBurn(sid, t1 + 1.0e-5f);                      // asleep + threshold crossed: exactly one rebuild
        const LogPose p1 = w.logPose(sid);
        const bool firstOk = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1 &&
                             std::fabs(p1.axialScale - d1.axialScale) < 1.0e-6f && std::fabs(p1.radialScale - d1.radialScale) < 1.0e-6f &&
                             std::fabs(p1.burnDeform - t1) < 1.0e-6f;
        w.setLogBurn(sid, t2 * 0.98f);                        // still stage 1: held, no rebuild, same hull/mass
        const LogPose p1b = w.logPose(sid);
        const bool heldOk = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1 && p1b.radialScale == p1.radialScale &&
                            p1b.axialScale == p1.axialScale && p1b.mass == p1.mass && p1b.volume == p1.volume;
        const bool awakeAfterRebuild = !w.logPose(sid).sleeping;   // SetShape(Activate) wakes only the rebuilt body
        w.setLogBurn(sid, t2 + 1.0e-5f);                      // next stage while awake: deferred (pending = 1)
        const bool deferred = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1;
        bool appliedAtRest = false, stayedHeldWhileAwake = true;
        int waited = 0;
        for (; waited < 1200; ++waited) {
            if (w.logPose(sid).sleeping) {
                w.setLogBurn(sid, t2 + 1.0e-5f);
                if (w.logBurnStage(sid) == 2) { appliedAtRest = true; break; }
            }
            w.setLogBurn(sid, t2 + 1.0e-5f);
            if (w.logBurnStage(sid) != 1) stayedHeldWhileAwake = false;     // must not advance while awake with pending == 1
            w.step();
        }
        const LogPose p2 = w.logPose(sid);
        const bool secondOk = appliedAtRest && w.logShapeRevision(sid) == 2 && w.logBurnStage(sid) == 2 &&
                              std::fabs(p2.radialScale - d2.radialScale) < 1.0e-6f && stayedHeldWhileAwake;
        // bounded staleness: a body still awake is reshaped only once it is 2 stages behind.
        const bool awakeNow = !w.logPose(sid).sleeping;
        w.setLogBurn(sid, t3 + 1.0e-5f);                      // pending 1 while awake: still held
        const bool oneMoreDeferred = w.logBurnStage(sid) == 2;
        w.setLogBurn(sid, t4 + 1.0e-5f);                      // pending 2 while awake: applied (bounded staleness)
        const bool staleBoundOk = awakeNow && oneMoreDeferred && w.logBurnStage(sid) == 4 && w.logShapeRevision(sid) == 3;
        w.setLogBurn(sid, 0.0f);                              // a smaller request never grows the hull back
        const bool monotoneOk = w.logBurnStage(sid) == 4 && w.logShapeRevision(sid) == 3 && w.logBurnRequested(sid) == 0.0f;
        std::string sd = "N=" + std::to_string(firelight::stage4::kBurnStageCount) + " settled=" + std::to_string((int)settled0) + " curveOk=" + std::to_string((int)curveOk) +
                         " worstStageCurveErr=" + f6(worstCurveErr) + " belowHeld=" + std::to_string((int)belowHeld) + " first=" + std::to_string((int)firstOk) +
                         " held=" + std::to_string((int)heldOk) + " awakeAfterRebuild=" + std::to_string((int)awakeAfterRebuild) + " deferred=" + std::to_string((int)deferred) +
                         " appliedAtRest=" + std::to_string((int)appliedAtRest) + " waited=" + std::to_string(waited) + " second=" + std::to_string((int)secondOk) +
                         " staleBound=" + std::to_string((int)staleBoundOk) + " monotone=" + std::to_string((int)monotoneOk) +
                         " stage1(ax,rad)=(" + f6(d1.axialScale) + "," + f6(d1.radialScale) + ")";
        check(settled0 && curveOk && worstCurveErr < 2.0e-5f && belowHeld && firstOk && heldOk && awakeAfterRebuild && deferred && secondOk && staleBoundOk && monotoneOk,
              "burn_collapse_is_staged_held_at_rest_and_bounded_when_awake", sd);
        g_json << "\"burnStaging\":{\"stages\":" << firelight::stage4::kBurnStageCount << ",\"maxPendingStages\":" << firelight::stage4::kBurnMaxPendingStages
               << ",\"worstStageCurveErr\":" << f6(worstCurveErr) << ",\"stage1Axial\":" << f6(d1.axialScale) << ",\"stage1Radial\":" << f6(d1.radialScale) << "},\n";
    }
    {
        // (b) Deterministic real session: 3 scripted throws -> ignite -> full 600 s
        // burn, sampled every fixed 1/60 s step.  Quantifies the tremor that the
        // continuous every-3-s rebuild produced (baseline: 1200 rebuilds, ~1200
        // wake bursts, 20 % of fuel-log steps awake, 79 % quiescent) and asserts
        // the staged policy: exactly firelight::stage4::kBurnStageCount rebuilds per log, the pile
        // asleep outside short settling windows after a rebuild, sleeping
        // colliders never stale, and no sleeping log without real contacts.
        GameSession j; j.SetSeed(7.0f); j.SettleAll(1200);
        const bool jIgn = PlayToIgnite(j);
        firelight::stage4::World& jw = j.World();
        LogPose prevPose[16]; bool prevSleeping[16] = {}; bool prevUsable[16] = {}; std::uint64_t prevRev[16] = {};
        for (int id = 1; id <= 15; ++id) {
            const std::uint32_t uid = (std::uint32_t)id;
            prevPose[id] = jw.logPose(uid); prevSleeping[id] = prevPose[id].sleeping;
            prevUsable[id] = prevPose[id].inWorld && !prevPose[id].held;
            prevRev[id] = jw.logShapeRevision(uid);
        }
        long long jSteps = 0, jRebuilds = 0, jBursts = 0, jAwakeFuel = 0, jAsleepFuel = 0, jStepsWithAnyAwake = 0;
        long long jAsleepNoContacts = 0, jAsleepStaleStage = 0, jUnattributedWakes = 0, jAwakeAwayFromRebuild = 0;
        double jPathMm = 0.0, jMaxAwakeStepMm = 0.0;
        long long stepsSinceRebuild = 1000000, quietRun = 0, minQuietRun = 1000000000;
        bool seenAwake = false;
        while (jSteps < 37000 && j.GetPhase() == Phase::Burning) {
            j.StepFixed();
            ++jSteps;
            LogPose cur[16]; bool curUsable[16] = {}; bool rebuildStep = false;
            int fuelAwake = 0;
            for (int id = 1; id <= 15; ++id) {
                const std::uint32_t uid = (std::uint32_t)id;
                cur[id] = jw.logPose(uid);
                curUsable[id] = cur[id].inWorld && !cur[id].held;
                const std::uint64_t rev = jw.logShapeRevision(uid);
                if (rev != prevRev[id]) { rebuildStep = true; jRebuilds += (long long)(rev - prevRev[id]); }
            }
            const long long dSince = rebuildStep ? 0 : stepsSinceRebuild + 1;
            for (int id = 1; id <= 15; ++id) {
                const std::uint32_t uid = (std::uint32_t)id;
                const SimBody& tb = j.Thermal()[(size_t)(id - 1)];
                const bool fuel = tb.bornAt >= 0.0 || tb.consumed;
                const LogPose& p = cur[id];
                if (fuel && curUsable[id]) {
                    double dmm = 0.0;
                    if (prevUsable[id]) {
                        const float dx = p.position.x - prevPose[id].position.x, dy = p.position.y - prevPose[id].position.y, dz = p.position.z - prevPose[id].position.z;
                        dmm = std::sqrt((double)dx * dx + (double)dy * dy + (double)dz * dz) * 1000.0;
                    }
                    if (p.sleeping) {
                        ++jAsleepFuel;
                        if (j.LogContactSources(uid).empty()) ++jAsleepNoContacts;
                        const float want = tb.consumed ? 1.0f : (float)tb.burn;
                        if (jw.logBurnStage(uid) < firelight::stage4::World::burnStageFor(want)) ++jAsleepStaleStage;
                    } else {
                        ++fuelAwake; ++jAwakeFuel;
                        jPathMm += dmm; jMaxAwakeStepMm = std::max(jMaxAwakeStepMm, dmm);
                        if (dSince > 120) ++jAwakeAwayFromRebuild;
                    }
                    if (prevUsable[id] && prevSleeping[id] && !p.sleeping) {     // asleep -> awake
                        ++jBursts;
                        if (dSince > 120) ++jUnattributedWakes;
                    }
                }
                prevPose[id] = p; prevSleeping[id] = p.sleeping; prevUsable[id] = curUsable[id]; prevRev[id] = jw.logShapeRevision(uid);
            }
            stepsSinceRebuild = dSince;
            if (fuelAwake > 0) {
                // quietRun = whole steps with NO awake fuel log since the previous
                // active interval; the smallest such run is the shortest stable phase.
                if (seenAwake && quietRun > 0) minQuietRun = std::min(minQuietRun, quietRun);
                seenAwake = true;
                ++jStepsWithAnyAwake; quietRun = 0;
            } else {
                ++quietRun;
            }
        }
        int stagesEnd[16] = {}; int atFull = 0, fuelLogs = 0; std::uint64_t revSum = 0;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = j.Thermal()[(size_t)(id - 1)];
            if (!(tb.bornAt >= 0.0 || tb.consumed)) continue;
            ++fuelLogs; stagesEnd[id] = jw.logBurnStage((std::uint32_t)id); revSum += jw.logShapeRevision((std::uint32_t)id);
            if (stagesEnd[id] == firelight::stage4::kBurnStageCount) ++atFull;
        }
        const long long fuelSteps = jAwakeFuel + jAsleepFuel;
        const double awakeFrac = fuelSteps > 0 ? (double)jAwakeFuel / (double)fuelSteps : 1.0;
        const double quiescent = jSteps > 0 ? 1.0 - (double)jStepsWithAnyAwake / (double)jSteps : 0.0;
        const double minQuietSec = minQuietRun < 1000000000LL ? (double)minQuietRun / 60.0 : 0.0;
        const bool jitterOk = jIgn && j.GetPhase() == Phase::BurnedOut && fuelLogs == 6 && atFull == 6 &&
                              revSum == (std::uint64_t)(fuelLogs * firelight::stage4::kBurnStageCount) && jBursts <= 14LL * firelight::stage4::kBurnStageCount &&
                              awakeFrac <= 0.08 && quiescent >= 0.90 && jUnattributedWakes == 0 && jAwakeAwayFromRebuild == 0 &&
                              minQuietRun >= 300 && jAsleepNoContacts == 0 && jAsleepStaleStage == 0 && jMaxAwakeStepMm < 25.0;
        char jb[900];
        std::snprintf(jb, sizeof(jb), "ignited=%d steps=%lld btEnd=%.3f rebuilds=%lld (fuelLogs=%d stagesApplied=%d revSum=%llu expected=%d) wakeBursts=%lld "
                      "awakeFrac=%.5f quiescent=%.5f floorQuietSec=%.2f minQuietSec=%.2f unattributedWakes=%lld awakeAwayFromRebuild=%lld "
                      "asleepNoContacts=%lld asleepStaleStage=%lld maxAwakeStepMm=%.4f fuelPathMm=%.2f",
                      (int)jIgn, jSteps, j.BurnTime(), jRebuilds, fuelLogs, atFull, (unsigned long long)revSum, fuelLogs * firelight::stage4::kBurnStageCount, jBursts,
                      awakeFrac, quiescent, firelight::stage4::kBurnMaxPendingStages / 60.0, minQuietSec, jUnattributedWakes, jAwakeAwayFromRebuild,
                      jAsleepNoContacts, jAsleepStaleStage, jMaxAwakeStepMm, jPathMm);
        check(jitterOk, "burning_pile_is_quiescent_between_staged_collapses_no_micro_tremble", jb);
        g_json << "\"burnJitter\":{\"steps\":" << jSteps << ",\"rebuilds\":" << jRebuilds << ",\"wakeBursts\":" << jBursts
               << ",\"awakeFrac\":" << f6(awakeFrac) << ",\"quiescent\":" << f6(quiescent) << ",\"minQuietSec\":" << f6(minQuietSec)
               << ",\"unattributedWakes\":" << jUnattributedWakes << ",\"awakeAwayFromRebuild\":" << jAwakeAwayFromRebuild
               << ",\"asleepNoContacts\":" << jAsleepNoContacts << ",\"asleepStaleStage\":" << jAsleepStaleStage
               << ",\"maxAwakeStepMm\":" << f6(jMaxAwakeStepMm) << ",\"fuelPathMm\":" << jPathMm << "},\n";
    }

    g_json << "\"checks\":[";
    for (size_t i = 0; i < g_checks.size(); ++i) g_json << (i ? "," : "") << g_checks[i];
    g_json << "],\"pass\":" << g_pass << ",\"fail\":" << g_fail << "}\n";
    std::printf("\nRESULT pass=%d fail=%d\n", g_pass, g_fail);
    if (!outPath.empty()) { std::ofstream f(outPath, std::ios::binary); f << g_json.str(); }
    return g_fail == 0 ? 0 : 1;
}

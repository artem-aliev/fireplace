// Firelight earlier throw-fall probe (development tool).
// Replays the deterministic 3-throw script (same numbers as final_game.cpp
// kScriptThrows) and prints the released log's world pose, linear velocity and
// angular velocity at release / mid-flight / first contact / rest.
//
// Usage:
//   Firelight v0.2ThrowFallProbe.exe [--all] [--summary] [--live]
//     --all      print every fixed step of every throw
//     --summary  only one summary line per throw + final pile
//     --live     use the arrow-press composition (12 RIGHT, 1 DOWN/2 UP/3 UP)
//                instead of SetAimOrientationDeg (must give identical poses)
//   The FL_T* env hooks of the sweep phase were removed from final_session.cpp
//   once the constants were baked; only the probe's FL_A<n>* aim overrides remain.
#include "../src/final_session.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

using namespace finalgame;
using firelight::world::LogPose;
using firelight::world::Quat;
using firelight::world::Vec3;

struct T { float x, z, yaw, pitch; };
// Defaults are the earlier script (matches final_game.cpp kScriptThrows);
// FL_A<n>X / FL_A<n>Z / FL_A<n>YAW / FL_A<n>PITCH override them for comparison
// runs against the earlier values (development probe only).
static T kThrows[3] = { { 0.10f, 0.05f, 96.0f, -8.0f }, { -0.08f, 0.05f, 96.0f, 16.0f }, { -0.08f, 0.05f, 96.0f, 24.0f } };
static const int kLivePitch[3] = { -1, 2, 3 };
static const float kCamRight[3] = { 0.997564f, 0.0f, -0.069756f };

static Vec3 axisOf(const LogPose& p) { return GameSession::QRotate(p.orientation, Vec3{ 0.0f, 1.0f, 0.0f }); }
static Vec3 crossOf(const LogPose& p) { return GameSession::QRotate(p.orientation, Vec3{ 1.0f, 0.0f, 0.0f }); }
static Vec3 thirdOf(const LogPose& p) { return GameSession::QRotate(p.orientation, Vec3{ 0.0f, 0.0f, 1.0f }); }
static float dot3(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static float len3(const Vec3& a) { return std::sqrt(dot3(a, a)); }

static void printFrame(const char* tag, int step, uint32_t id, const LogPose& p) {
    const Vec3 a = axisOf(p);
    const Vec3 w = p.angularVelocity;
    const Vec3 camR{ kCamRight[0], kCamRight[1], kCamRight[2] };
    const float wTumble = -(dot3(w, camR));
    const float wAxis = dot3(w, a);
    const float wVert = w.y;
    const float wSpeed = len3(w);
    std::printf("FRAME %-7s throw-step=%3d t=%.4f id=%2u pos=(%+.4f,%+.4f,%+.4f) v=(%+.3f,%+.3f,%+.3f) |v|=%.3f w=(%+.3f,%+.3f,%+.3f) |w|=%.3f wVert=%+.3f wTumble=%+.3f wRoll=%+.3f axis=(%+.3f,%+.3f,%+.3f) |az|=%.3f |ax|=%.3f |ay|=%.3f sleeping=%d\n",
        tag, step, step / 60.0, id, p.position.x, p.position.y, p.position.z, p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, len3(p.linearVelocity),
        w.x, w.y, w.z, wSpeed, wVert, wTumble, wAxis, a.x, a.y, a.z, std::fabs(a.z), std::fabs(a.x), std::fabs(a.y), (int)p.sleeping);
}

int main(int argc, char** argv) {
    bool all = false, summary = false, live = false;
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--all")) all = true;
        else if (!std::strcmp(argv[i], "--summary")) summary = true;
        else if (!std::strcmp(argv[i], "--live")) live = true;
    }
    for (int k = 0; k < 3; ++k) {
        auto envf = [&](const char* name, float defv) {
            char buf[64]; size_t len = 0;
            if (getenv_s(&len, buf, sizeof(buf), name) == 0 && len > 1) return (float)std::atof(buf);
            return defv;
        };
        char name[32];
        std::snprintf(name, sizeof(name), "FL_A%dX", k + 1); kThrows[k].x = envf(name, kThrows[k].x);
        std::snprintf(name, sizeof(name), "FL_A%dZ", k + 1); kThrows[k].z = envf(name, kThrows[k].z);
        std::snprintf(name, sizeof(name), "FL_A%dYAW", k + 1); kThrows[k].yaw = envf(name, kThrows[k].yaw);
        std::snprintf(name, sizeof(name), "FL_A%dPITCH", k + 1); kThrows[k].pitch = envf(name, kThrows[k].pitch);
    }
    GameSession s;
    s.SetSeed(7.0f);
    s.SettleAll(800);
    if (!summary) {
        std::printf("INITIAL settle step=%llu asleep=%d\n", (unsigned long long)s.World().stepIndex(), s.AsleepCount());
        for (uint32_t id : { 10u, 11u, 12u, 13u, 14u, 15u }) {
            const LogPose p = s.World().logPose(id);
            const Vec3 a = axisOf(p);
            std::printf("INITIAL id=%2u pos=(%+.4f,%+.4f,%+.4f) axis=(%+.3f,%+.3f,%+.3f) |az|=%.3f\n", id, p.position.x, p.position.y, p.position.z, a.x, a.y, a.z, std::fabs(a.z));
        }
    }
    for (int k = 0; k < 3; ++k) {
        if (!s.TryPickDefault()) { std::printf("PICKFAIL %d\n", k + 1); return 2; }
        const uint32_t id = s.HoldId();
        if (live) {
            for (int i = 0; i < 12; ++i) s.TurnYaw(+kAimStepDeg);
            for (int i = 0; i < std::abs(kLivePitch[k]); ++i) s.TiltPitch(kLivePitch[k] > 0 ? +kAimStepDeg : -kAimStepDeg);
        } else {
            s.SetAimOrientationDeg(kThrows[k].yaw, kThrows[k].pitch);
        }
        s.SetAimFromPlane(kThrows[k].x, kThrows[k].z);
        const LogPose held = s.World().logPose(id);
        const Vec3 hAxis = axisOf(held);
        if (!summary) {
            std::printf("PICK throw=%d id=%u jitterYaw=%.4f deg heldPos=(%+.4f,%+.4f,%+.4f) heldAxis=(%+.3f,%+.3f,%+.3f) heldCross=(%+.3f,%+.3f,%+.3f) heldThird=(%+.3f,%+.3f,%+.3f)\n",
                k + 1, id, s.World().heldJitterYaw(id) * 57.29578f, held.position.x, held.position.y, held.position.z, hAxis.x, hAxis.y, hAxis.z,
                crossOf(held).x, crossOf(held).y, crossOf(held).z, thirdOf(held).x, thirdOf(held).y, thirdOf(held).z);
        }
        if (!s.Release(true)) { std::printf("RELFAIL %d\n", k + 1); return 2; }
        const ActionInfo ai = s.LastAction();
        if (!summary) {
            std::printf("RELEASE throw=%d id=%u v=(%+.3f,%+.3f,%+.3f) |v|=%.3f w=(%+.3f,%+.3f,%+.3f) |w|=%.3f\n", k + 1, id,
                ai.velocity.x, ai.velocity.y, ai.velocity.z, len3(ai.velocity), ai.angularVelocity.x, ai.angularVelocity.y, ai.angularVelocity.z, len3(ai.angularVelocity));
        }
        LogPose p = s.World().logPose(id);
        if (!summary) printFrame("rel", 0, id, p);
        int steps = 0, contactStep = -1, landedStep = -1;
        float maxW = len3(p.angularVelocity), wAtContact = 0, maxY = p.position.y;
        for (; steps < 1200; ++steps) {
            s.StepFixed();
            p = s.World().logPose(id);
            const int st = steps + 1;
            if (contactStep < 0) {
                for (const auto& c : s.World().contacts())
                    if ((c.bodyA == id || c.bodyB == id) && c.penetration > -0.05f) { contactStep = st; wAtContact = len3(p.angularVelocity); break; }
            }
            if (len3(p.angularVelocity) > maxW && contactStep < 0) maxW = len3(p.angularVelocity);
            if (p.position.y > maxY) maxY = p.position.y;
            if (!summary) {
                const bool sample = all || st <= 6 || st == 8 || st == 10 || st == 12 || st == 15 || st == 18 || st == 24 || st == 30 || st == 36 || st == 42 || st == 48 || st == 54 || st == 60 || st == 72 || st == 90 || st == 120 || (st % 15 == 0);
                if (sample) printFrame("flight", st, id, p);
            }
            if (p.sleeping) { landedStep = st; break; }
        }
        if (!summary) printFrame("rest", steps, id, p);
        const Vec3 a = axisOf(p);
        std::printf("SUMMARY throw=%d id=%u restSteps=%d landedStep=%d contactStep=%d firstContact_t=%.4f asleep=%d inHearth=%d pos=(%+.4f,%+.4f,%+.4f) axis=(%+.3f,%+.3f,%+.3f) |az|=%.3f |ax|=%.3f |ay|=%.3f apexY=%.4f maxFlightW=%.3f wAtFirstContact=%.3f releaseW=%.3f placed=%d settled=%d phase=%d\n",
            k + 1, id, steps, landedStep, contactStep, contactStep > 0 ? contactStep / 60.0 : -1.0, (int)p.sleeping, (int)GameSession::InHearth(p.position),
            p.position.x, p.position.y, p.position.z, a.x, a.y, a.z, std::fabs(a.z), std::fabs(a.x), std::fabs(a.y), maxY, maxW, wAtContact, len3(ai.angularVelocity),
            s.PlacedCount(), s.PlacedSettledCount(), (int)s.GetPhase());
        std::fflush(stdout);
    }
    for (int i = 0; i < 240 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    std::printf("FINAL phase=%d placed=%d settled=%d asleep=%d\n", (int)s.GetPhase(), s.PlacedCount(), s.PlacedSettledCount(), s.AsleepCount());
    for (uint32_t id : { 10u, 11u, 12u }) {
        const LogPose p = s.World().logPose(id);
        const Vec3 a = axisOf(p);
        std::printf("FINAL id=%2u pos=(%+.4f,%+.4f,%+.4f) axis=(%+.3f,%+.3f,%+.3f) |az|=%.3f |ax|=%.3f |ay|=%.3f sleeping=%d inHearth=%d quat=(%+.5f,%+.5f,%+.5f,%+.5f)\n",
            id, p.position.x, p.position.y, p.position.z, a.x, a.y, a.z, std::fabs(a.z), std::fabs(a.x), std::fabs(a.y), (int)p.sleeping, (int)GameSession::InHearth(p.position),
            p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
    }
    return (s.GetPhase() == Phase::ReadyToIgnite && s.PlacedSettledCount() >= 3) ? 0 : 1;
}

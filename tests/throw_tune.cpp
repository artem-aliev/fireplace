// Firelight 3D polish — throw tuning helper (development tool).
// Runs the deterministic 3-throw script (same numbers as final_game.cpp
// kScriptThrows) and prints the rest pose, the world-space log axis and an
// "end-on-ness" score |axis.z| (1 = the butt faces the camera, 0 = the log
// lies sideways across the view).  --live replays the PostMessage live script
// (12 RIGHT + 1 DOWN / 2 UP / 3 UP relative to the picked orientation).
// [throw] The 3D polish forced yaw/tumble spin was removed; the
// logs are now held sideways (yaw 96) over the firebox and dropped gently.
// NAME=value arguments remain inert.
//
// Usage: Firelight v0.2ThrowTune.exe [--live] [--verbose]
#include "../src/final_session.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

using namespace finalgame;
using firelight::world::LogPose;
using firelight::world::Vec3;

struct T { float x, z, yaw, pitch; };
// [throw] sideways hold over the firebox, gentle zero-spin release.
static const T kThrows[3] = { { 0.10f, 0.05f, 96.0f, -8.0f }, { -0.08f, 0.05f, 96.0f, 16.0f }, { -0.08f, 0.05f, 96.0f, 24.0f } };

static Vec3 logAxis(const LogPose& p) {
    // [throw] body +Y rotated by quaternion (x,y,z,w) = R(q) * (0,1,0).
    // The 3D/V version of this helper computed R(q^-1) * (0,1,0) instead
    // (signs of the w terms swapped), i.e. the world->body image of +Y, which is
    // NOT the log's world-space long axis.  Corrected here; the earlier probe
    // (tests/throw_fall_probe.cpp) uses GameSession::QRotate and agrees.
    const float qx = p.orientation.x, qy = p.orientation.y, qz = p.orientation.z, qw = p.orientation.w;
    return { 2.0f * (qx * qy - qw * qz), 1.0f - 2.0f * (qx * qx + qz * qz), 2.0f * (qy * qz + qw * qx) };
}

struct Result { bool ok = false; int id[3] = {}; Vec3 pos[3] = {}; Vec3 axis[3] = {}; int steps[3] = {}; int phase = -1; float maxEnd = 0.0f; float sumEnd = 0.0f; int placed = 0, settled = 0, asleep = 0; };

static Result run(bool verbose) {
    Result r;
    GameSession s; s.SetSeed(7.0f); s.SettleAll(800);
    if (verbose) { std::printf("initial settle step=%llu asleep=%d\n", (unsigned long long)s.World().stepIndex(), s.AsleepCount()); }
    for (int k = 0; k < 3; ++k) {
        if (!s.TryPickDefault()) { std::printf("pick %d failed\n", k); return r; }
        const uint32_t id = s.HoldId();
        s.SetAimOrientationDeg(kThrows[k].yaw, kThrows[k].pitch);
        s.SetAimFromPlane(kThrows[k].x, kThrows[k].z);
        if (!s.Release(true)) { std::printf("release %d failed\n", k); return r; }
        int steps = 0;
        for (; steps < 1200; ++steps) { s.StepFixed(); if (s.World().logPose(id).sleeping) break; }
        const LogPose p = s.World().logPose(id);
        r.id[k] = (int)id; r.pos[k] = p.position; r.axis[k] = logAxis(p); r.steps[k] = steps;
        r.ok = r.ok || k == 0;
        if (verbose) {
            const Vec3 a = r.axis[k];
            std::printf("  throw%d id=%u steps=%d pos=(%.4f,%.4f,%.4f) axis=(%+.3f,%+.3f,%+.3f) |axis.z|=%.3f |axis.x|=%.3f inHearth=%d asleep=%d\n",
                        k + 1, id, steps, p.position.x, p.position.y, p.position.z, a.x, a.y, a.z, std::fabs(a.z), std::fabs(a.x), (int)GameSession::InHearth(p.position), (int)p.sleeping);
        }
    }
    for (int i = 0; i < 240 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    r.phase = (int)s.GetPhase(); r.placed = s.PlacedCount(); r.settled = s.PlacedSettledCount(); r.asleep = s.AsleepCount();
    for (int k = 0; k < 3; ++k) { const float az = std::fabs(r.axis[k].z); r.maxEnd = std::max(r.maxEnd, az); r.sumEnd += az; }
    if (verbose) {
        for (int k = 0; k < 3; ++k) {
            const LogPose p = s.World().logPose((uint32_t)r.id[k]);
            std::printf("  final throw%d pos=(%.4f,%.4f,%.4f) quat=(%.5f,%.5f,%.5f,%.5f)\n", k + 1, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
        }
        std::printf("  RESULT placed=%d settled=%d asleep=%d phase=%d max|axis.z|=%.3f sum|axis.z|=%.3f\n", r.placed, r.settled, r.asleep, r.phase, r.maxEnd, r.sumEnd);
    }
    return r;
}

// Live PostMessage script: arrows are pressed RELATIVE to the picked orientation,
// 12 RIGHT + 1 DOWN / 2 UP / 3 UP, aim targets (0.10,0.05), (-0.08,0.05),
// (-0.08,0.05)  [throw: was 22 RIGHT, z 0.16/0.22].
static Result runLive(bool verbose) {
    Result r;
    GameSession s; s.SetSeed(7.0f); s.SettleAll(800);
    const float aimX[3] = { 0.10f, -0.08f, -0.08f };
    const float aimZ[3] = { 0.05f, 0.05f, 0.05f };
    const int pitchPresses[3] = { -1, 2, 3 };
    for (int k = 0; k < 3; ++k) {
        if (!s.TryPickDefault()) { std::printf("live pick %d failed\n", k); return r; }
        const uint32_t id = s.HoldId();
        for (int i = 0; i < 12; ++i) s.TurnYaw(+kAimStepDeg);
        for (int i = 0; i < std::abs(pitchPresses[k]); ++i) s.TiltPitch(pitchPresses[k] > 0 ? +kAimStepDeg : -kAimStepDeg);
        s.SetAimFromPlane(aimX[k], aimZ[k]);
        if (!s.Release(true)) { std::printf("live release %d failed\n", k); return r; }
        int steps = 0;
        for (; steps < 1500; ++steps) { s.StepFixed(); if (s.PlacedSettledCount() >= k + 1) break; }
        if (k == 2) { for (int i = 0; i < 300 && s.GetPhase() != Phase::ReadyToIgnite; ++i) { s.StepFixed(); ++steps; } }
        const LogPose p = s.World().logPose(id);
        r.id[k] = (int)id; r.pos[k] = p.position; r.axis[k] = logAxis(p); r.steps[k] = steps;
        if (verbose) {
            const Vec3 a = r.axis[k];
            std::printf("  live throw%d id=%u steps=%d pos=(%.4f,%.4f,%.4f) axis=(%+.3f,%+.3f,%+.3f) |axis.z|=%.3f |axis.x|=%.3f inHearth=%d asleep=%d placed=%d settled=%d phase=%d\n",
                        k + 1, id, steps, p.position.x, p.position.y, p.position.z, a.x, a.y, a.z, std::fabs(a.z), std::fabs(a.x), (int)GameSession::InHearth(p.position), (int)p.sleeping, s.PlacedCount(), s.PlacedSettledCount(), (int)s.GetPhase());
        }
    }
    r.phase = (int)s.GetPhase(); r.placed = s.PlacedCount(); r.settled = s.PlacedSettledCount(); r.asleep = s.AsleepCount();
    for (int k = 0; k < 3; ++k) { const float az = std::fabs(r.axis[k].z); r.maxEnd = std::max(r.maxEnd, az); r.sumEnd += az; }
    return r;
}

int main(int argc, char** argv) {
    bool verbose = false;
    bool live = false;
    struct Knob { std::string name; std::vector<std::string> vals; };
    std::vector<Knob> knobs;
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--verbose") { verbose = true; continue; }
        if (a == "--live") { live = true; continue; }
        const size_t eq = a.find('=');
        if (eq == std::string::npos) continue;
        Knob k; k.name = a.substr(0, eq);
        std::string list = a.substr(eq + 1);
        size_t p = 0;
        while (p <= list.size()) { const size_t c = list.find(',', p); k.vals.push_back(list.substr(p, c == std::string::npos ? std::string::npos : c - p)); if (c == std::string::npos) break; p = c + 1; }
        knobs.push_back(k);
    }
    if (knobs.empty()) { if (live) runLive(true); else run(true); return 0; }
    std::vector<size_t> idx(knobs.size(), 0);
    struct Row { std::string tag; Result r; };
    std::vector<Row> rows;
    for (;;) {
        std::string tag;
        for (size_t k = 0; k < knobs.size(); ++k) {
            _putenv_s(knobs[k].name.c_str(), knobs[k].vals[idx[k]].c_str());
            if (k) tag += " ";
            tag += knobs[k].name + "=" + knobs[k].vals[idx[k]];
        }
        const Result r = live ? runLive(false) : run(false);
        rows.push_back({ tag, r });
        std::printf("%s%s -> phase=%d placed=%d/asleep=%d steps=%d,%d,%d maxEndZ=%.3f sumEndZ=%.3f  endZ=[%.2f,%.2f,%.2f] axisZ=[%+.2f,%+.2f,%+.2f] axisX=[%+.2f,%+.2f,%+.2f]\n",
                    live ? "[live] " : "", tag.c_str(), r.phase, r.placed, r.asleep, r.steps[0], r.steps[1], r.steps[2], r.maxEnd, r.sumEnd,
                    std::fabs(r.axis[0].z), std::fabs(r.axis[1].z), std::fabs(r.axis[2].z),
                    r.axis[0].z, r.axis[1].z, r.axis[2].z, r.axis[0].x, r.axis[1].x, r.axis[2].x);
        std::fflush(stdout);
        size_t d = knobs.size();
        while (d > 0) { --d; if (++idx[d] < knobs[d].vals.size()) break; idx[d] = 0; }
        if (d == 0 && idx[0] == 0) {
            bool allZero = true; for (size_t k = 0; k < knobs.size(); ++k) if (idx[k] != 0) allZero = false;
            if (allZero) break;
        }
        bool done = true; for (size_t k = 0; k < knobs.size(); ++k) if (idx[k] != 0) done = false;
        if (done) break;
    }
    return 0;
}

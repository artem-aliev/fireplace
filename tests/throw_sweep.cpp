// Firelight 3D renderer — throw-parameter sweep helper (development tool).
// Finds deterministic, arrow-key-reproducible throw parameters (yaw/pitch in
// multiples of 8 deg) that land rack logs inside the hearth.
// Usage: Firelight v0.2ThrowSweep.exe <stage: 1|2|3> [throw1 x z yaw pitch] [throw2 x z yaw pitch]
#include "../src/final_session.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>

using namespace finalgame;
using firelight::world::LogPose;

struct T { float x, z, yaw, pitch; };

static bool doThrow(GameSession& s, const T& t, bool hard, int& steps, LogPose& out, int maxSteps = 1200) {
    if (!s.TryPickDefault()) return false;
    const uint32_t id = s.HoldId();
    s.SetAimOrientationDeg(t.yaw, t.pitch);
    s.SetAimFromPlane(t.x, t.z);
    if (!s.Release(hard)) return false;
    steps = 0;
    for (int i = 0; i < maxSteps; ++i) {
        s.StepFixed(); ++steps;
        if (s.World().logPose(id).sleeping) break;
    }
    out = s.World().logPose(id);
    return out.sleeping;
}

int main(int argc, char** argv) {
    if (argc < 2) { std::printf("usage: sweep <1|2|3> [t1 x z yaw pitch] [t2 x z yaw pitch]\n"); return 2; }
    const int stage = std::atoi(argv[1]);
    T t1{ 0.10f, 0.16f, 176.0f, -8.0f };
    T t2{ 0.10f, 0.22f, 176.0f, 8.0f };
    int a = 2;
    auto readT = [&](T& t) { if (a + 4 <= argc) { t.x = (float)atof(argv[a]); t.z = (float)atof(argv[a + 1]); t.yaw = (float)atof(argv[a + 2]); t.pitch = (float)atof(argv[a + 3]); a += 4; } };
    readT(t1); readT(t2);

    if (stage == 1) {
        GameSession s; s.SetSeed(7.0f); s.SettleAll(600);
        int steps = 0; LogPose p{};
        const bool ok = doThrow(s, t1, true, steps, p);
        std::printf("t1 (%.2f,%.2f yaw %.0f pitch %.0f): ok=%d steps=%d pos=(%.4f,%.4f,%.4f) inHearth=%d placed=%d\n", t1.x, t1.z, t1.yaw, t1.pitch, (int)ok, steps, p.position.x, p.position.y, p.position.z, (int)GameSession::InHearth(p.position), s.PlacedCount());
        return 0;
    }
    // stage 2: sweep candidates for throw 2 after fixed t1
    struct Cand { float x, z, yaw, pitch; bool hard; };
    std::vector<Cand> cands;
    const float ys[3] = { 176.0f, 184.0f, 168.0f };
    const float ps[4] = { 8.0f, 16.0f, 24.0f, 0.0f };
    for (float y : ys) for (float p : ps) for (float ax : { -0.08f, 0.04f, 0.14f }) for (float az : { 0.14f, 0.22f, 0.30f })
        cands.push_back({ ax, az, y, p, true });
    if (stage == 3) {
        cands.clear();
        for (float y : { 176.0f, 184.0f }) for (float p : { -8.0f, 0.0f }) for (float ax : { -0.08f, 0.04f, 0.14f }) for (float az : { 0.10f, 0.18f, 0.26f })
            cands.push_back({ ax, az, y, p, false });
        for (float y : ys) for (float p : { 0.0f, 8.0f, 16.0f, 24.0f }) for (float ax : { -0.08f, 0.04f, 0.14f }) for (float az : { 0.14f, 0.22f, 0.30f })
            cands.push_back({ ax, az, y, p, true });
    }
    int good = 0;
    for (const Cand& c : cands) {
        GameSession s; s.SetSeed(7.0f); s.SettleAll(600);
        int steps = 0; LogPose p{};
        if (!doThrow(s, t1, true, steps, p)) { std::printf("t1 failed\n"); break; }
        if (stage == 3) {
            if (!doThrow(s, t2, true, steps, p) || !GameSession::InHearth(p.position)) { std::printf("t2 failed pos=(%.4f,%.4f,%.4f)\n", p.position.x, p.position.y, p.position.z); break; }
        }
        const T t2c{ c.x, c.z, c.yaw, c.pitch };
        const bool ok = doThrow(s, t2c, c.hard, steps, p);
        const bool in = GameSession::InHearth(p.position);
        if (stage == 2 && in && ok) {
            ++good;
            std::printf("T2 OK x=%.2f z=%.2f yaw=%.0f pitch=%.0f hard=%d -> steps=%d pos=(%.4f,%.4f,%.4f) placed=%d\n", c.x, c.z, c.yaw, c.pitch, (int)c.hard, steps, p.position.x, p.position.y, p.position.z, s.PlacedCount());
        } else if (stage == 3 && in && ok) {
            std::printf("T3 OK x=%.2f z=%.2f yaw=%.0f pitch=%.0f hard=%d -> steps=%d pos=(%.4f,%.4f,%.4f) placed=%d phase=%d\n", c.x, c.z, c.yaw, c.pitch, (int)c.hard, steps, p.position.x, p.position.y, p.position.z, s.PlacedCount(), (int)s.GetPhase());
        }
    }
    if (stage == 2) std::printf("stage2 good=%d of %zu\n", good, cands.size());
    return 0;
}

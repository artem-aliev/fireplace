// Diagnostic-only probe: reproduces the native selftest's three scripted
// throws and reports which logs ignite and why. Not part of the selftest.
// Usage: HearthProbe.exe [seed=7]
#include "../src/final_session.h"
#include <cstdio>
#include <cstdlib>
using namespace firelight::world;
using namespace finalgame;

struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};

static void dumpAll(const GameSession& s, const char* tag) {
    std::printf("-- %s phase=%d burnTime=%.3f\n", tag, (int)s.GetPhase(), s.BurnTime());
    for (const LogPose& p : s.World().allPoses()) {
        std::printf(" id=%2u pos=(%8.4f,%7.4f,%8.4f) inHearth=%d asleep=%d held=%d\n",
                    p.id, p.position.x, p.position.y, p.position.z,
                    (int)GameSession::InHearth(p.position), (int)p.sleeping, (int)p.held);
    }
}

int main(int argc, char** argv) {
    const float seed = argc > 1 ? (float)std::atof(argv[1]) : 7.0f;
    GameSession s;
    s.SetSeed(seed);
    s.SettleAll(600);
    dumpAll(s, "settled");
    for (int k = 0; k < 3; ++k) {
        if (!s.TryPickDefault()) { std::printf("pick %d failed\n", k); return 2; }
        const uint32_t id = s.HoldId();
        s.SetAimOrientationDeg(kThrows[k].yawDeg, kThrows[k].pitchDeg);
        s.SetAimFromPlane(kThrows[k].aimX, kThrows[k].aimZ);
        if (!s.Release(true)) { std::printf("release %d failed\n", k); return 2; }
        int steps = 0;
        for (; steps < 1500; ++steps) {
            s.StepFixed();
            if (s.World().logPose(id).sleeping) break;
        }
        const LogPose p = s.World().logPose(id);
        std::printf("throw %d id=%u steps=%d pos=(%.4f,%.4f,%.4f) inHearth=%d phase=%d placed=%d settled=%d\n",
                    k + 1, id, steps, p.position.x, p.position.y, p.position.z,
                    (int)GameSession::InHearth(p.position), (int)s.GetPhase(), s.PlacedCount(), s.PlacedSettledCount());
        for (uint32_t j = 10; j <= 15; ++j) {
            const LogPose q = s.World().logPose(j);
            std::printf("   after throw %d: id=%u pos=(%.4f,%.4f,%.4f) asleep=%d inHearth=%d v=(%.3f,%.3f,%.3f)\n",
                        k + 1, j, q.position.x, q.position.y, q.position.z, (int)q.sleeping,
                        (int)GameSession::InHearth(q.position), q.linearVelocity.x, q.linearVelocity.y, q.linearVelocity.z);
        }
    }
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    dumpAll(s, "ready");
    const bool ignited = s.TryIgnite();
    std::printf("ignite=%d phase=%d\n", (int)ignited, (int)s.GetPhase());
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
        std::printf(" id=%2d burningMember=%d heat=%.4f burn=%.4f duration=%.3f bornAt=%.3f consumed=%d\n",
                    id, (int)s.IsBurningMember((uint32_t)id), tb.heat, tb.burn, tb.burnDuration, tb.bornAt, (int)tb.consumed);
    }
    return 0;
}

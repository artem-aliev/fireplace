// Diagnostic-only probe for earlier splitwood rack settling. Not part of the selftest.
#include "../src/final_session.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
using namespace firelight::world;

int main(int argc, char** argv) {
    int maxSteps = argc > 1 ? std::atoi(argv[1]) : 600;
    int every = argc > 2 ? std::atoi(argv[2]) : 60;
    World w(finalgame::GameSession::MakeConfig());
    if (!w.valid()) { std::printf("world invalid: %s\n", w.lastError().c_str()); return 1; }
    std::printf("cfg shelf=%.4f rackHalfWidth=%.4f rackCenter=%.4f\n", w.config().rackShelfY, w.config().rackHalfWidth, w.config().rackCenterX);
    for (const LogPose& p : w.allPoses()) {
        std::printf("variant id=%2u mv=%d %s halfLen=%.4f buttR=%.4f mass=%.4f vol=%.7f\n", p.id, p.meshVariant, p.label.c_str(), p.halfLength, p.buttRadius, p.mass, p.volume);
    }
    for (int step = 0; step < maxSteps; ++step) {
        if (!w.step()) { std::printf("STEP FAILED %s\n", w.lastError().c_str()); return 2; }
        if (step == 0 || (step + 1) % every == 0) {
            const StepStats s = w.lastStepStats();
            std::printf("step=%4d asleep=%2u active=%2u contacts=%u\n", step + 1, s.sleepingLogs, s.activeLogs, s.contactPoints);
            for (const LogPose& p : w.allPoses()) {
                if (!p.inWorld || p.held) continue;
                const float v2 = p.linearVelocity.x * p.linearVelocity.x + p.linearVelocity.y * p.linearVelocity.y + p.linearVelocity.z * p.linearVelocity.z;
                const float w2 = p.angularVelocity.x * p.angularVelocity.x + p.angularVelocity.y * p.angularVelocity.y + p.angularVelocity.z * p.angularVelocity.z;
                std::printf("  id=%2u %s pos=(%.4f,%.4f,%.4f) |v|=%.4f |w|=%.4f sleep=%d\n", p.id, p.label.c_str(), p.position.x, p.position.y, p.position.z, std::sqrt(v2), std::sqrt(w2), (int)p.sleeping);
            }
        }
    }
    return 0;
}

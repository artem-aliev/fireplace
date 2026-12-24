// Diagnostic-only probe (stage14 wood niche): resolve pointer-like rays against
// the live convex hulls of the 12 rack spares after settling, using the same
// GameSession::SpareAtRay() the live hover/pick path calls.
// Input (stdin or file argv[1]): one ray per line: "<label> ox oy oz dx dy dz"
// (metres; direction need not be unit). Usage: RackRayProbe.exe rays.txt
#include "../src/final_session.h"
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
using namespace firelight::world;

int main(int argc, char** argv) {
    finalgame::GameSession s;
    s.SetSeed(7.0f);
    s.SettleAll(800);
    std::ifstream in;
    std::istream* is = &std::cin;
    if (argc > 1) { in.open(argv[1]); if (!in) { std::printf("cannot open %s\n", argv[1]); return 2; } is = &in; }
    std::string line;
    while (std::getline(*is, line)) {
        if (line.empty() || line[0] == '#') continue;
        std::istringstream ss(line);
        std::string label; double v[6];
        if (!(ss >> label >> v[0] >> v[1] >> v[2] >> v[3] >> v[4] >> v[5])) continue;
        const Vec3 o{ (float)v[0], (float)v[1], (float)v[2] };
        const Vec3 d{ (float)v[3], (float)v[4], (float)v[5] };
        const LogPose lp11 = s.World().logPose(11);
        std::printf("dbg[%s] o=(%.4f %.4f %.4f) d=(%.6f %.6f %.6f) pose11=(%.4f %.4f %.4f) inWorld=%d\n", label.c_str(), o.x, o.y, o.z, d.x, d.y, d.z, lp11.position.x, lp11.position.y, lp11.position.z, (int)lp11.inWorld);
        float t = 0.0f;
        const uint32_t id = s.SpareAtRay(o, d, &t);
        std::printf("%s -> spare=%u t=%.4f", label.c_str(), id, t);
        // diagnostic: raw per-id hull rays and the spare predicate
        for (uint32_t k = 1; k <= 12; ++k) {
            float tk = 0.0f;
            if (s.World().raycastLog(k, o, d, tk)) std::printf(" raw%u=%.4f", k, tk);
        }
        std::printf(" rackSpares=%d asleep=%d\n", (int)s.RackSpareIds().size(), (int)s.AsleepCount());
    }
    return 0;
}

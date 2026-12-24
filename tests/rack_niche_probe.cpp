// Diagnostic-only probe (stage14 wood niche): settled rack poses, world AABBs
// of the live render hulls, and the static box table. Not part of the selftest.
// Usage: RackNicheProbe.exe [steps=800] [seed=7]
#include "../src/final_session.h"
#include "../src/splitwood_collision.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
using namespace firelight::world;

static void rot(const Quat& q, const Vec3& v, Vec3& o) {
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    o = { v.x + q.w * tx + (q.y * tz - q.z * ty),
          v.y + q.w * ty + (q.z * tx - q.x * tz),
          v.z + q.w * tz + (q.x * ty - q.y * tx) };
}

int main(int argc, char** argv) {
    const int steps = argc > 1 ? std::atoi(argv[1]) : 800;
    const float seed = argc > 2 ? (float)std::atof(argv[2]) : 7.0f;
    finalgame::GameSession s;
    s.SetSeed(seed);
    s.SettleAll(steps);
    const World& w = s.World();
    std::printf("{\"seed\":%.3f,\"steps\":%d,\"sleeping\":%d,\"boxes\":[\n", seed, steps, (int)s.AsleepCount());
    bool first = true;
    for (const StaticBox& b : w.staticBoxes()) {
        std::printf("%s{\"label\":\"%s\",\"id\":%u,\"min\":[%.5f,%.5f,%.5f],\"max\":[%.5f,%.5f,%.5f]}", first ? "" : ",\n", b.label.c_str(), b.id,
                    b.min.x, b.min.y, b.min.z, b.max.x, b.max.y, b.max.z);
        first = false;
    }
    std::printf("\n],\"logs\":[\n");
    first = true;
    for (const LogPose& p : w.allPoses()) {
        if (!p.inWorld || p.held) continue;
        const auto& mv = splitwood_assets::kVariants[p.meshVariant];
        const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
        const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
        Vec3 mn{ 1e9f, 1e9f, 1e9f }, mx{ -1e9f, -1e9f, -1e9f };
        for (std::size_t hi = 0; hi < mv.hull_count; ++hi) {
            const splitwood_assets::Vertex hv = mv.hull[hi];
            const float lx = -hv.y * kr, ly = hv.x * kx, lz = hv.z * kr;
            Vec3 o;
            rot(p.orientation, Vec3{ lx, ly, lz }, o);
            const float X = p.position.x + o.x, Y = p.position.y + o.y, Z = p.position.z + o.z;
            mn.x = std::min(mn.x, X); mn.y = std::min(mn.y, Y); mn.z = std::min(mn.z, Z);
            mx.x = std::max(mx.x, X); mx.y = std::max(mx.y, Y); mx.z = std::max(mx.z, Z);
        }
        std::printf("%s{\"id\":%u,\"label\":\"%s\",\"variant\":%d,\"pos\":[%.5f,%.5f,%.5f],\"half\":[%.5f,%.5f,%.5f],\"aabbMin\":[%.5f,%.5f,%.5f],\"aabbMax\":[%.5f,%.5f,%.5f]}",
                    first ? "" : ",\n", p.id, p.label.c_str(), p.meshVariant, p.position.x, p.position.y, p.position.z,
                    p.halfLength, p.buttRadius, p.tipRadius, mn.x, mn.y, mn.z, mx.x, mx.y, mx.z);
        first = false;
    }
    std::printf("\n]}\n");
    return 0;
}

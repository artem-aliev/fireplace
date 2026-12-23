// collapse drop probe: deterministic "add a fresh log onto the burning /
// coal pile" experiment.  Replays the scripted pre-roll (3 throws -> ignite ->
// burn to --burn-at [-> burn out + settle]), then performs ONE scripted refuel
// throw with the SAME GameSession/World code the exe renders with, and records
// every log's pose/velocity at every fixed 1/60 s step after the release.
//
// It exists to MEASURE the user-visible defect of stage8: embers keep too much
// elasticity and are flung when a heavy fresh log lands on them.  Metrics:
//  * arrival: first fuel-contact step, incoming vertical speed, max upward
//    velocity after impact, max rebound of the lowest collider point, number
//    of upward vertical-velocity excursions (bounces), sleep time;
//  * every fuel log (burning or consumed): max upward velocity, max upward
//    displacement, max speed/displacement, number of coals displaced by
//    > 2 / 5 / 20 mm, in the first 0.5 s after impact and over the whole window.
//
// Usage:
//   drop_probe.exe --out <dir> --label coals [--burn-at 540] [--after-burnout]
//                  [--settle-after 3] [--aim-x 0.10] [--aim-z 0.05] [--yaw 96]
//                  [--pitch -8] [--observe 4]
#include "../src/final_session.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace finalgame;
using firelight::world::LogPose;
using firelight::world::Quat;
using firelight::world::Vec3;

struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};

static float vlen(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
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

struct Sample {
    float x = 0, y = 0, z = 0;
    float vx = 0, vy = 0, vz = 0;
    float speed = 0;
    float minY = 0;      // lowest collider point (from World::logColliderBounds)
    bool sleeping = false;
    bool valid = false;
    int stage = 0;
    int contactLogs = 0, contactFuel = 0, contactStatic = 0;
};

int main(int argc, char** argv) {
    std::string outDir = ".";
    std::string label = "drop";
    double burnAt = 540.0;
    bool afterBurnout = false;
    double settleAfter = 3.0;
    float aimX = 0.10f, aimZ = 0.05f, yaw = 96.0f, pitch = -8.0f;
    double observe = 4.0;
    double burnScale = 1.0;
    bool writeCsv = true;
    for (int i = 1; i < argc; ++i) {
        auto next = [&](const char* n) -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "missing %s\n", n); std::exit(2); } return argv[++i]; };
        std::string a = argv[i];
        if (a == "--out") outDir = next("--out");
        else if (a == "--label") label = next("--label");
        else if (a == "--burn-at") burnAt = std::atof(next("--burn-at").c_str());
        else if (a == "--after-burnout") afterBurnout = true;
        else if (a == "--settle-after") settleAfter = std::atof(next("--settle-after").c_str());
        else if (a == "--aim-x") aimX = (float)std::atof(next("--aim-x").c_str());
        else if (a == "--aim-z") aimZ = (float)std::atof(next("--aim-z").c_str());
        else if (a == "--yaw") yaw = (float)std::atof(next("--yaw").c_str());
        else if (a == "--pitch") pitch = (float)std::atof(next("--pitch").c_str());
        else if (a == "--observe") observe = std::atof(next("--observe").c_str());
        else if (a == "--burn-scale") burnScale = std::atof(next("--burn-scale").c_str());
        else if (a == "--no-csv") writeCsv = false;
        else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    std::filesystem::create_directories(outDir);
    _putenv_s("FIRELIGHT_BURN_SCALE", std::to_string(burnScale).c_str());

    GameSession s;
    s.SetSeed(7.0f);
    const bool initSettled = s.SettleAll(1200);
    const bool ignited = PlayToIgnite(s);
    if (!ignited) { std::fprintf(stderr, "ignite failed\n"); return 3; }
    int guard = 0;
    while (s.GetPhase() == Phase::Burning && s.BurnTime() < burnAt && guard++ < 60 * 3000) s.StepFixed();
    if (afterBurnout) {
        while (s.GetPhase() == Phase::Burning && guard++ < 60 * 3000) s.StepFixed();
        for (int i = 0; i < (int)std::llround(settleAfter * 60.0); ++i) s.StepFixed();
    }
    const double btAtRelease = s.BurnTime();

    bool preFuel[16] = {};
    LogPose pre[16];
    int preStage[16] = {};
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
        preFuel[id] = (tb.bornAt >= 0.0) || tb.consumed;
        pre[id] = s.World().logPose((std::uint32_t)id);
        preStage[id] = s.World().logBurnStage((std::uint32_t)id);
    }

    // ---- the refuel throw (same API calls as the capture script) ----
    if (!s.TryPickDefault()) { std::fprintf(stderr, "no spare to pick\n"); return 3; }
    const uint32_t arrival = s.HoldId();
    s.SetAimOrientationDeg(yaw, pitch);
    s.SetAimFromPlane(aimX, aimZ);
    const LogPose held = s.World().logPose(arrival);
    if (!s.Release(true)) { std::fprintf(stderr, "release failed: %s\n", s.World().lastError().c_str()); return 3; }
    const ActionInfo rel = s.LastAction();
    const double btRelease = s.BurnTime();

    const int nSteps = (int)std::llround(observe * 60.0);
    std::ofstream csv(writeCsv ? (outDir + "/" + label + "-steps.csv") : std::string("NUL"));
    csv << "step,bt,phase,id,fuel,arrival,stage,x,y,z,vx,vy,vz,speed,angSpeed,asleep,minY,contactLogs,contactFuel,contactStatic,stability\n";

    std::vector<Sample> hist[16];
    for (int id = 1; id <= 15; ++id) hist[id].reserve((size_t)nSteps + 1);
    auto sampleOf = [&](int id, int& cLogs, int& cFuel, int& cStatic) {
        const std::uint32_t uid = (std::uint32_t)id;
        const LogPose p = s.World().logPose(uid);
        Sample sm;
        sm.x = p.position.x; sm.y = p.position.y; sm.z = p.position.z;
        sm.vx = p.linearVelocity.x; sm.vy = p.linearVelocity.y; sm.vz = p.linearVelocity.z;
        sm.speed = vlen(p.linearVelocity);
        sm.sleeping = p.sleeping;
        sm.valid = p.inWorld && !p.held;
        sm.stage = s.World().logBurnStage(uid);
        Vec3 mn{}, mx{};
        sm.minY = s.World().logColliderBounds(uid, mn, mx) ? mn.y : p.position.y;
        cLogs = cFuel = cStatic = 0;
        for (const auto& c : s.LogContactSources(uid)) {
            if (c.other >= 1u && c.other <= 15u) {
                ++cLogs;
                const SimBody& otb = s.Thermal()[(size_t)(c.other - 1)];
                if ((otb.bornAt >= 0.0) || otb.consumed) ++cFuel;
            } else if (c.other >= 1000u) ++cStatic;
        }
        sm.contactLogs = cLogs; sm.contactFuel = cFuel; sm.contactStatic = cStatic;
        return sm;
    };
    // sample at step 0 (right after release, before any physics step)
    {
        int cl = 0, cf = 0, cs = 0;
        for (int id = 1; id <= 15; ++id) {
            Sample sm = sampleOf(id, cl, cf, cs);
            hist[id].push_back(sm);
            const LogPose& p = pre[id];
            csv << 0 << ',' << btRelease << ',' << (int)s.GetPhase() << ',' << id << ',' << (int)preFuel[id] << ',' << (int)((uint32_t)id == arrival) << ','
                << sm.stage << ',' << sm.x << ',' << sm.y << ',' << sm.z << ',' << sm.vx << ',' << sm.vy << ',' << sm.vz << ',' << sm.speed << ",0," << (int)sm.sleeping << ',' << sm.minY << ','
                << sm.contactLogs << ',' << sm.contactFuel << ',' << sm.contactStatic << ",0\n";
        }
    }

    int step = 0;
    for (; step < nSteps; ++step) {
        s.StepFixed();
        int cl = 0, cf = 0, cs = 0;
        for (int id = 1; id <= 15; ++id) {
            Sample sm = sampleOf(id, cl, cf, cs);
            hist[id].push_back(sm);
            const LogPose p = s.World().logPose((std::uint32_t)id);
            const float ang = vlen(p.angularVelocity);
            csv << step << ',' << s.BurnTime() << ',' << (int)s.GetPhase() << ',' << id << ',' << (int)preFuel[id] << ',' << (int)((uint32_t)id == arrival) << ','
                << sm.stage << ',' << sm.x << ',' << sm.y << ',' << sm.z << ',' << sm.vx << ',' << sm.vy << ',' << sm.vz << ',' << sm.speed << ',' << ang << ',' << (int)sm.sleeping << ',' << sm.minY << ','
                << sm.contactLogs << ',' << sm.contactFuel << ',' << sm.contactStatic << ",0\n";
        }
    }
    csv.close();

    // ---- metrics ----
    const int aId = (int)arrival;
    const auto& A = hist[aId];
    int impact = -1; // first step with a real contact point on a fuel log (wood/coal)
    for (int k = 0; k <= nSteps; ++k) if (A[k].contactFuel > 0) { impact = k; break; }
    int impactAnyLog = -1, impactStatic = -1;
    for (int k = 0; k <= nSteps; ++k) {
        if (impactAnyLog < 0 && A[k].contactLogs > 0) impactAnyLog = k;
        if (impactStatic < 0 && A[k].contactStatic > 0) impactStatic = k;
    }
    // arrival bounce metrics, measured from the impact step onward
    int from = impact >= 0 ? impact : 0;
    int to = std::min(nSteps, from + 30); // first 0.5 s after impact
    double arrMinVyBefore = 0.0, arrMaxVyAfter = 0.0, arrMaxSpeedAfter = 0.0;
    double arrMinYBefore = 1e9, arrMaxMinYAfter = -1e9;
    for (int k = 0; k <= std::max(0, from); ++k) arrMinYBefore = std::min(arrMinYBefore, (double)A[k].minY);
    const double impactMinY = (double)A[from].minY;
    for (int k = 0; k <= nSteps; ++k) {
        if (k <= from) arrMinVyBefore = std::min(arrMinVyBefore, (double)A[k].vy);
        if (k >= from) { arrMaxVyAfter = std::max(arrMaxVyAfter, (double)A[k].vy); arrMaxSpeedAfter = std::max(arrMaxSpeedAfter, (double)A[k].speed); }
        if (k >= from && k <= to) arrMaxMinYAfter = std::max(arrMaxMinYAfter, (double)A[k].minY);
    }
    // upward velocity excursions (vy > 0.01) and sign changes, whole window after impact
    int arrUpExcursions = 0, arrVySignChanges = 0, arrBouncePeaksOver0p05 = 0;
    {
        bool wasUp = false;
        for (int k = from; k <= nSteps; ++k) {
            const bool up = A[k].vy > 0.01;
            if (up && !wasUp) ++arrUpExcursions;
            wasUp = up;
            if (k > from) {
                const double a = A[k - 1].vy, b = A[k].vy;
                if ((a < -0.01 && b > 0.01) || (a > 0.01 && b < -0.01)) ++arrVySignChanges;
            }
        }
        for (int k = from + 1; k < nSteps; ++k)
            if (A[k].vy > 0.05 && A[k].vy >= A[k - 1].vy && A[k].vy >= A[k + 1].vy) ++arrBouncePeaksOver0p05;
    }
    int arrSleepStep = -1;
    for (int k = nSteps; k >= 0; --k) if (!A[k].sleeping || k == 0) { arrSleepStep = (k < nSteps) ? k + 1 : -1; break; }
    int arrContactSteps = 0;
    for (int k = 0; k <= nSteps; ++k) if (A[k].contactFuel > 0) ++arrContactSteps;

    auto signChanges = [&](const std::vector<Sample>& h, int k0, int k1) {
        int n = 0;
        for (int k = std::max(1, k0); k <= k1 && k < (int)h.size(); ++k) {
            const double a = h[k - 1].vy, b = h[k].vy;
            if ((a < -0.01 && b > 0.01) || (a > 0.01 && b < -0.01)) ++n;
        }
        return n;
    };
    auto upExcursions = [&](const std::vector<Sample>& h, int k0, int k1) {
        int n = 0; bool wasUp = false;
        for (int k = k0; k <= k1 && k < (int)h.size(); ++k) {
            const bool up = h[k].vy > 0.01;
            if (up && !wasUp) ++n;
            wasUp = up;
        }
        return n;
    };

    FILE* f = std::fopen((outDir + "/" + label + "-summary.json").c_str(), "wb");
    if (!f) { std::fprintf(stderr, "cannot write summary\n"); return 3; }
    std::fprintf(f, "{\n");
    std::fprintf(f, "  \"label\": \"%s\", \"burnAt\": %.4f, \"afterBurnout\": %s, \"btAtRelease\": %.4f, \"btRelease\": %.4f,\n",
                 label.c_str(), burnAt, afterBurnout ? "true" : "false", btAtRelease, btRelease);
    std::fprintf(f, "  \"burnScale\": %.4g, \"initSettled\": %s, \"ignited\": %s, \"observeSteps\": %d,\n", s.BurnScale(), initSettled ? "true" : "false", ignited ? "true" : "false", nSteps);
    std::fprintf(f, "  \"throw\": {\"aimX\": %.4f, \"aimZ\": %.4f, \"yaw\": %.3f, \"pitch\": %.3f, \"vx\": %.5f, \"vy\": %.5f, \"vz\": %.5f, \"speed\": %.5f, \"heldY\": %.5f},\n",
                 aimX, aimZ, yaw, pitch, rel.velocity.x, rel.velocity.y, rel.velocity.z, vlen(rel.velocity), held.position.y);
    std::fprintf(f, "  \"arrival\": {\"id\": %u, \"stageAtRelease\": %d, \"impactStep\": %d, \"impactAnyLogStep\": %d, \"impactStaticStep\": %d,\n", arrival, preStage[aId], impact, impactAnyLog, impactStatic);
    std::fprintf(f, "    \"minVyBeforeImpact\": %.6f, \"maxVyAfterImpact\": %.6f, \"maxSpeedAfterImpact\": %.6f,\n", arrMinVyBefore, arrMaxVyAfter, arrMaxSpeedAfter);
    std::fprintf(f, "    \"impactMinY\": %.6f, \"reboundHeightFirst0p5sMm\": %.6f, \"minYBeforeImpact\": %.6f,\n", impactMinY, (arrMaxMinYAfter - impactMinY) * 1000.0, arrMinYBefore);
    std::fprintf(f, "    \"upExcursions\": %d, \"vySignChanges\": %d, \"upwardPeaksOver0p05\": %d, \"contactFuelSteps\": %d, \"sleepStep\": %d,\n", arrUpExcursions, arrVySignChanges, arrBouncePeaksOver0p05, arrContactSteps, arrSleepStep);
    // arrival's rebound over the whole window: max lowest-point height after impact minus the minimum lowest point up to and including impact
    double arrMinYToImpact = 1e9, arrMaxYAfter = -1e9;
    for (int k = 0; k <= nSteps; ++k) { if (k <= from) arrMinYToImpact = std::min(arrMinYToImpact, (double)A[k].minY); if (k >= from) arrMaxYAfter = std::max(arrMaxYAfter, (double)A[k].minY); }
    double endX = A[nSteps].x, endY = A[nSteps].y, endZ = A[nSteps].z;
    std::fprintf(f, "    \"upDispMaxWholeMm\": %.6f, \"endPos\": [%.5f, %.5f, %.5f], \"endStage\": %d, \"endAsleep\": %s},\n",
                 (arrMaxYAfter - arrMinYToImpact) * 1000.0, endX, endY, endZ, A[nSteps].stage, A[nSteps].sleeping ? "true" : "false");
    (void)arrMinYBefore;

    std::fprintf(f, "  \"fuel\": [\n");
    bool first = true;
    for (int id = 1; id <= 15; ++id) {
        if (id == aId || !preFuel[id]) continue;
        const auto& H = hist[id];
        const double x0 = pre[id].position.x, y0 = pre[id].position.y, z0 = pre[id].position.z;
        double maxUpVy = -1e9, maxUpVy05 = -1e9, maxSpeed = 0, maxSpeed05 = 0, maxUpDisp = 0, maxDisp = 0, maxHoriz = 0, maxUpDisp05 = 0;
        int maxStage = 0; int firstMoveStep = -1; int sleepAfter = -1; int upExc05 = 0, signChangesAll = 0;
        for (int k = 0; k <= nSteps; ++k) {
            const Sample& sm = H[k];
            const double dx = sm.x - x0, dy = sm.y - y0, dz = sm.z - z0;
            const double dist = std::sqrt(dx * dx + dy * dy + dz * dz), horiz = std::sqrt(dx * dx + dz * dz);
            maxUpVy = std::max(maxUpVy, (double)sm.vy);
            maxSpeed = std::max(maxSpeed, (double)sm.speed);
            maxUpDisp = std::max(maxUpDisp, dy);
            maxDisp = std::max(maxDisp, dist);
            maxHoriz = std::max(maxHoriz, horiz);
            maxStage = std::max(maxStage, sm.stage);
            if (k >= from && k <= from + 30) {
                maxUpVy05 = std::max(maxUpVy05, (double)sm.vy);
                maxSpeed05 = std::max(maxSpeed05, (double)sm.speed);
                maxUpDisp05 = std::max(maxUpDisp05, dy);
            }
            if (firstMoveStep < 0 && dist > 0.0005) firstMoveStep = k;
        }
        for (int k = nSteps; k >= 1; --k) if (H[k].sleeping && H[k - 1].sleeping) { /* still asleep */ } else { sleepAfter = k; break; }
        // steps until asleep again (first k>=1 from which it stays asleep to the end)
        sleepAfter = -1;
        for (int k = 1; k <= nSteps; ++k) { bool allAsleep = true; for (int j = k; j <= nSteps; ++j) if (!H[j].sleeping) { allAsleep = false; break; } if (allAsleep) { sleepAfter = k; break; } }
        upExc05 = upExcursions(H, from, from + 30);
        signChangesAll = signChanges(H, 0, nSteps);
        std::fprintf(f, "    %s{\"id\": %d, \"stageAtRelease\": %d, \"stageMax\": %d, \"maxUpVy\": %.6f, \"maxUpVyFirst0p5s\": %.6f, \"maxSpeed\": %.6f, \"maxSpeedFirst0p5s\": %.6f, "
                        "\"maxUpDispMm\": %.6f, \"maxUpDispFirst0p5sMm\": %.6f, \"maxDispMm\": %.6f, \"maxHorizDispMm\": %.6f, \"firstMoveStep\": %d, \"asleepFromStep\": %d, "
                        "\"upExcursionsFirst0p5s\": %d, \"vySignChanges\": %d, \"prePos\": [%.5f, %.5f, %.5f], \"preAsleep\": %s}",
                     first ? "" : ",\n", id, preStage[id], maxStage, maxUpVy, maxUpVy05, maxSpeed, maxSpeed05,
                     maxUpDisp * 1000.0, maxUpDisp05 * 1000.0, maxDisp * 1000.0, maxHoriz * 1000.0, firstMoveStep, sleepAfter,
                     upExc05, signChangesAll, x0, y0, z0, pre[id].sleeping ? "true" : "false");
        first = false;
    }
    std::fprintf(f, "\n  ]\n}\n");
    std::fclose(f);

    std::printf("DROP %s: burnAt=%.1f afterBurnout=%d bt=%.2f arrival=%u (stage %d) impactStep=%d (anyLog=%d static=%d) | minVyBefore=%.3f maxVyAfter=%.3f reboundH(0.5s)=%.2fmm upExcursions=%d signChanges=%d sleepStep=%d\n",
                label.c_str(), burnAt, (int)afterBurnout, btRelease, arrival, preStage[aId], impact, impactAnyLog, impactStatic,
                arrMinVyBefore, arrMaxVyAfter, (arrMaxMinYAfter - impactMinY) * 1000.0, arrUpExcursions, arrVySignChanges, arrSleepStep);
    std::printf("  fuel coals pre-release (id:stage):");
    for (int id = 1; id <= 15; ++id) if (id != aId && preFuel[id]) std::printf(" %d:%d", id, preStage[id]);
    std::printf("\n");
    (void)arrContactSteps; (void)signChanges; (void)upExcursions;
    std::fflush(stdout);
    return 0;
}

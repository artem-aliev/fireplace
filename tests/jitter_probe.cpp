// jitter audit scratch probe: per-fixed-step motion / sleep / rebuild telemetry
// for the deterministic scripted burn (same three throws as --capture).
//
// Links the SAME final_session.obj + Jolt stage4_physics.obj that are linked into
// Firelight.exe, so the simulated session is bit-identical to a deterministic
// capture of the shipped exe.  No rendering, no wall clock, no randomness:
// identical arguments -> identical CSV/JSON.
//
// Usage:
//   jitter_probe.exe --out <dir> --label burn1x [--burn-scale 1] [--mode burn|refuel|multi]
//                    [--refuel-at 300] [--stop-burn 600] [--extra-settle 4]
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

static const float kDeg = 57.29577951308232f;

struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};

static float vlen(const Vec3& v) { return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z); }
static float quatAngleDeg(const Quat& a, const Quat& b) {
    double d = (double)a.x * b.x + (double)a.y * b.y + (double)a.z * b.z + (double)a.w * b.w;
    if (d < 0.0) d = -d;
    if (d > 1.0) d = 1.0;
    return (float)(2.0 * std::acos(d) * 57.29577951308232);
}

struct Burst {
    std::uint32_t id = 0;
    long long startStep = 0, endStep = 0;
    double startBt = 0, endBt = 0;
    double dispMm = 0, rotDeg = 0, pathMm = 0;
    double peakLin = 0, peakAng = 0, peakDposMm = 0, peakDangDeg = 0;
    int stepsSinceRebuild = -1;     // global rebuilds within the last 30 steps at burst start
    int revStart = 0, revEnd = 0;
    bool closed = false;
};

struct Track {
    bool have = false;
    Vec3 pos{}; Quat q{ 0, 0, 0, 1 };
    bool asleep = false, inWorld = false, held = false;
    float applied = 0, axial = 1, radial = 1, linSpeed = 0, angSpeed = 0;
    std::uint64_t rev = 0;
    // cumulative per-log counters (burn window)
    long long awakeSteps = 0, asleepSteps = 0, wakeTransitions = 0, rebuilds = 0, asleepNoContacts = 0;
    double pathMm = 0, maxAwakeDposMm = 0, maxAwakeDangDeg = 0, maxAwakeLin = 0, maxAwakeAng = 0;
    long long awakeDposOver0p05mm = 0, awakeDposOver0p25mm = 0, awakeRotOver0p05deg = 0;
    bool inBurst = false;
    Burst cur;
    std::vector<Burst> bursts;
};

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

static bool PlayToIgnite(GameSession& s, int* throwSteps = nullptr) {
    for (int k = 0; k < 3; ++k) {
        int st = 0;
        if (ScriptedThrowToRest(s, kThrows[k], &st) == 0) return false;
        if (throwSteps) throwSteps[k] = st;
    }
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    if (s.GetPhase() != Phase::ReadyToIgnite) return false;
    return s.TryIgnite();
}

// (Burst needs a start pose; keep it in a parallel struct to avoid float noise.)
struct BurstStart { Vec3 pos{}; Quat q{ 0, 0, 0, 1 }; double pathMm = 0; };

int main(int argc, char** argv) {
    std::string outDir = ".";
    std::string label = "burn";
    std::string mode = "burn";
    double burnScale = 1.0;
    double refuelAt = 300.0;
    double stopBurn = 600.0;
    double extraSettle = 5.0;
    for (int i = 1; i < argc; ++i) {
        auto next = [&](const char* n) -> std::string { if (i + 1 >= argc) { std::fprintf(stderr, "missing %s\n", n); std::exit(2); } return argv[++i]; };
        std::string a = argv[i];
        if (a == "--out") outDir = next("--out");
        else if (a == "--label") label = next("--label");
        else if (a == "--mode") mode = next("--mode");
        else if (a == "--burn-scale") burnScale = std::atof(next("--burn-scale").c_str());
        else if (a == "--refuel-at") refuelAt = std::atof(next("--refuel-at").c_str());
        else if (a == "--stop-burn") stopBurn = std::atof(next("--stop-burn").c_str());
        else if (a == "--extra-settle") extraSettle = std::atof(next("--extra-settle").c_str());
        else { std::fprintf(stderr, "unknown arg %s\n", a.c_str()); return 2; }
    }
    std::filesystem::create_directories(outDir);
    _putenv_s("FIRELIGHT_BURN_SCALE", std::to_string(burnScale).c_str());

    GameSession s;
    s.SetSeed(7.0f);
    const bool initSettled = s.SettleAll(1200);
    int throwSteps[3] = { 0, 0, 0 };
    const bool ignited = PlayToIgnite(s, throwSteps);
    const double actualScale = s.BurnScale();

    Track tr[16];
    BurstStart bs[16];
    for (int id = 1; id <= 15; ++id) {
        const LogPose p = s.World().logPose((std::uint32_t)id);
        Track& t = tr[id];
        t.have = true; t.pos = p.position; t.q = p.orientation; t.asleep = p.sleeping; t.inWorld = p.inWorld; t.held = p.held;
        t.applied = p.burnDeform; t.axial = p.axialScale; t.radial = p.radialScale; t.rev = s.World().logShapeRevision((std::uint32_t)id);
        t.linSpeed = vlen(p.linearVelocity); t.angSpeed = vlen(p.angularVelocity);
    }

    std::ofstream csv(outDir + "/" + label + "-steps.csv");
    csv << "step,bt,phase,burning,consumed,fuelAsleep,fuelAwake,anyAwake,revTotal,pendingStageSum,maxAwakeStepDposMm,maxAwakeStepDangDeg,maxFuelSpeed,rebuildsThisStep,wakesThisStep,asleepNoContacts\n";
    std::ofstream bursts(outDir + "/" + label + "-bursts.csv");
    bursts << "id,startStep,endStep,startBt,endBt,durationSteps,dispMm,rotDeg,pathMm,peakLinSpeed,peakAngSpeed,peakStepDposMm,peakStepDangDeg,revStart,revEnd,stepsSinceRebuild\n";

    long long step = 0;
    long long sinceAnyRebuild = 1000000;
    int stepsSinceRebuildAtBurst = -1;
    long long totalRebuilds = 0, totalWakes = 0, totalAsleepNoContacts = 0;
    double maxAwakeStepDposMm = 0, maxAwakeStepDangDeg = 0, maxFuelSpeed = 0;
    long long fuelAwakeSteps = 0, fuelAsleepSteps = 0, anyAwakeSteps = 0;
    double sumPathMm = 0;
    long long rebuiltSteps = 0;
    std::vector<double> rebuildStepGapsMm; // unused
    const std::uint64_t rev0[16] = { 0 };
    (void)rev0;
    std::uint64_t revBase[16] = {};
    for (int id = 1; id <= 15; ++id) revBase[id] = tr[id].rev;

    auto runOneStep = [&](bool inBurnWindow) {
        const double btBefore = s.BurnTime();
        s.StepFixed();
        ++step;
        const double bt = s.BurnTime();
        int rebuilding = 0, waking = 0, fuelAsleep = 0, fuelAwake = 0, anyAwake = 0;
        double stepMaxDpos = 0, stepMaxDang = 0, stepMaxFuelSpeed = 0;
        std::uint64_t revTotal = 0;
        int asleepNoC = 0;
        int pendingSum = 0;
        for (int id = 1; id <= 15; ++id) {
            Track& t = tr[id];
            const LogPose p = s.World().logPose((std::uint32_t)id);
            const std::uint64_t rev = s.World().logShapeRevision((std::uint32_t)id);
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            const bool fuel = tb.bornAt >= 0.0 || tb.consumed || s.IsBurningMember((std::uint32_t)id);
            const float lin = vlen(p.linearVelocity), ang = vlen(p.angularVelocity);
            double dposMm = 0, dangDeg = 0;
            if (p.inWorld && !p.held && t.inWorld && !t.held) {
                dposMm = std::sqrt((p.position.x - t.pos.x) * (p.position.x - t.pos.x) + (p.position.y - t.pos.y) * (p.position.y - t.pos.y) + (p.position.z - t.pos.z) * (p.position.z - t.pos.z)) * 1000.0;
                dangDeg = quatAngleDeg(p.orientation, t.q);
            }
            if (rev != t.rev) { ++rebuilding; t.rebuilds += (long long)(rev - t.rev); }
            revTotal += rev;
            if (inBurnWindow) {
                float want = 0.0f;
                if (tb.consumed) want = 1.0f;
                else if (s.IsBurningMember((std::uint32_t)id)) want = (float)tb.burn;
                const int pending = firelight::world::World::burnStageFor(want) - s.World().logBurnStage((std::uint32_t)id);
                if (pending > 0) pendingSum += pending;
            }
            if (inBurnWindow) {
                if (fuel) {
                    if (p.sleeping) ++fuelAsleep; else ++fuelAwake;
                    if (p.sleeping) t.asleepSteps += p.inWorld && !p.held ? 1 : 0;
                    if (!p.sleeping && p.inWorld) t.awakeSteps++;
                }
                if (!p.sleeping && p.inWorld) ++anyAwake;
                // wake burst bookkeeping (fuel logs only; a rack log should never wake)
                if (fuel && p.inWorld && !p.held) {
                    if (p.sleeping && t.inWorld) {
                        if (p.sleeping && !t.asleep) waking++;
                    }
                    if (!p.sleeping && t.asleep) {
                        // asleep -> awake this step
                        t.wakeTransitions++;
                        if (!t.inBurst) {
                            t.inBurst = true;
                            t.cur = Burst{};
                            t.cur.id = (std::uint32_t)id; t.cur.startStep = step; t.cur.startBt = bt;
                            t.cur.revStart = (int)t.rev;
                            t.cur.stepsSinceRebuild = sinceAnyRebuild <= 30 ? (int)sinceAnyRebuild : -1;
                            bs[id] = BurstStart{}; bs[id].pos = t.pos; bs[id].q = t.q;
                        }
                        waking++;
                    }
                    if (!p.sleeping) {
                        Burst& b = t.cur;
                        b.peakLin = std::max(b.peakLin, (double)lin);
                        b.peakAng = std::max(b.peakAng, (double)ang);
                        b.peakDposMm = std::max(b.peakDposMm, dposMm);
                        b.peakDangDeg = std::max(b.peakDangDeg, dangDeg);
                        bs[id].pathMm += dposMm;
                        t.pathMm += dposMm;
                        t.maxAwakeDposMm = std::max(t.maxAwakeDposMm, dposMm);
                        t.maxAwakeDangDeg = std::max(t.maxAwakeDangDeg, dangDeg);
                        t.maxAwakeLin = std::max(t.maxAwakeLin, (double)lin);
                        t.maxAwakeAng = std::max(t.maxAwakeAng, (double)ang);
                        if (dposMm > 0.05) t.awakeDposOver0p05mm++;
                        if (dposMm > 0.25) t.awakeDposOver0p25mm++;
                        if (dangDeg > 0.05) t.awakeRotOver0p05deg++;
                        sumPathMm += dposMm;
                    }
                    // burst closes once the body is asleep again
                    if (p.sleeping && t.inBurst) {
                        Burst b = t.cur;
                        b.endStep = step; b.endBt = bt; b.closed = true;
                        b.dispMm = std::sqrt((p.position.x - bs[id].pos.x) * (p.position.x - bs[id].pos.x) + (p.position.y - bs[id].pos.y) * (p.position.y - bs[id].pos.y) + (p.position.z - bs[id].pos.z) * (p.position.z - bs[id].pos.z)) * 1000.0;
                        b.rotDeg = quatAngleDeg(p.orientation, bs[id].q);
                        b.pathMm = bs[id].pathMm;
                        b.revEnd = (int)rev;
                        t.bursts.push_back(b);
                        t.inBurst = false;
                    }
                    if (id >= 1 && p.sleeping && p.inWorld && !p.held) {
                        // cached real Jolt contacts must exist for a sleeping fuel body
                        if (s.LogContactSources((std::uint32_t)id).empty()) { t.asleepNoContacts++; asleepNoC++; }
                    }
                }
                if (p.inWorld && !p.held && !p.sleeping) {
                    stepMaxDpos = std::max(stepMaxDpos, dposMm);
                    stepMaxDang = std::max(stepMaxDang, dangDeg);
                    if (fuel) stepMaxFuelSpeed = std::max(stepMaxFuelSpeed, (double)lin);
                }
            }
            t.pos = p.position; t.q = p.orientation; t.asleep = p.sleeping; t.inWorld = p.inWorld; t.held = p.held;
            t.applied = p.burnDeform; t.axial = p.axialScale; t.radial = p.radialScale; t.rev = rev;
            t.linSpeed = lin; t.angSpeed = ang;
        }
        if (inBurnWindow && rebuilding > 0) {
            // this step's rebuild happened after the physics update inside StepFixed:
            // attribute wake bursts that started on this same step to it.
            for (int id = 1; id <= 15; ++id)
                if (tr[id].inBurst && tr[id].cur.startStep == step) tr[id].cur.stepsSinceRebuild = 0;
        }
        if (inBurnWindow) {
            if (rebuilding > 0) sinceAnyRebuild = 0; else ++sinceAnyRebuild;
            totalRebuilds += rebuilding;
            totalWakes += waking;
            totalAsleepNoContacts += asleepNoC;
            fuelAsleepSteps += fuelAsleep; fuelAwakeSteps += fuelAwake;
            if (anyAwake > 0) ++anyAwakeSteps;
            if (rebuilding > 0) ++rebuiltSteps;
            maxAwakeStepDposMm = std::max(maxAwakeStepDposMm, stepMaxDpos);
            maxAwakeStepDangDeg = std::max(maxAwakeStepDangDeg, stepMaxDang);
            maxFuelSpeed = std::max(maxFuelSpeed, stepMaxFuelSpeed);
        }
        csv << step << ',' << bt << ',' << (int)s.GetPhase() << ',' << s.BurningCount() << ',' << s.ConsumedCount() << ','
            << fuelAsleep << ',' << fuelAwake << ',' << anyAwake << ',' << revTotal << ',' << pendingSum << ','
            << stepMaxDpos << ',' << stepMaxDang << ',' << stepMaxFuelSpeed << ',' << rebuilding << ',' << waking << ',' << asleepNoC << '\n';
        (void)btBefore;
    };

    // ---- burn window: StepFixed until the whole batch is consumed / BurnedOut,
    //      or until stopBurn clock seconds have passed (capture-style stop).
    if (mode == "burn") {
        long long guard = 0;
        const long long maxSteps = (long long)((stopBurn + 2.0) * 60.0 / std::max(1.0, burnScale)) + 2000;
        while (s.GetPhase() == Phase::Burning && s.BurnTime() < stopBurn + 1.0 && guard++ < maxSteps) runOneStep(true);
        // let the final lumps settle (this is the BurnedOut step loop the capture also does)
        const long long settleSteps = (long long)(extraSettle * 60.0);
        for (long long i = 0; i < settleSteps; ++i) runOneStep(s.GetPhase() == Phase::BurnedOut);
    } else if (mode == "refuel") {
        long long guard = 0;
        while (s.GetPhase() == Phase::Burning && s.BurnTime() < refuelAt && guard++ < 60 * 2000) runOneStep(true);
        int st = 0;
        const std::uint32_t rid = ScriptedThrowToRest(s, kThrows[0], &st);
        for (int i = 0; i < 180; ++i) runOneStep(true);   // settle the new arrival
        // 3 s observation window after landing: jitter of all logs
        for (int i = 0; i < 180; ++i) runOneStep(true);
        const LogPose fp = s.World().logPose(rid);
        std::printf("REFUEL id=%u burnAt=%.2f landedSettleSteps=%d asleep=%d heat=%.3f pos=(%.4f,%.4f,%.4f)\n", rid, refuelAt, st,
                    (int)fp.sleeping, s.Thermal()[(size_t)(rid - 1)].heat, fp.position.x, fp.position.y, fp.position.z);
        // late-burn fresh log check only in probe JSON summary
    } else if (mode == "multi") {
        struct Slot { double at; Throw t; };
        const Slot slots[5] = {
            { 120.0, { 0.10f, 0.03f, 96.0f, -8.0f } }, { 220.0, { -0.12f, 0.04f, 96.0f, 8.0f } },
            { 320.0, { 0.02f, -0.02f, 96.0f, 0.0f } }, { 420.0, { 0.22f, 0.04f, 96.0f, 6.0f } },
            { 520.0, { -0.22f, 0.05f, 96.0f, -4.0f } },
        };
        long long guard = 0;
        for (const Slot& sl : slots) {
            while (s.GetPhase() == Phase::Burning && s.BurnTime() < sl.at && guard++ < 60 * 1800) runOneStep(true);
            ScriptedThrowToRest(s, sl.t);
        }
        while (s.GetPhase() == Phase::Burning && s.BurnTime() < stopBurn + 1.0 && guard++ < 60 * 1800) runOneStep(true);
        for (long long i = 0; i < (long long)(extraSettle * 60.0); ++i) runOneStep(s.GetPhase() == Phase::BurnedOut);
    }
    csv.close();

    // close any open burst at the end of the window (not asleep when observation stopped)
    for (int id = 1; id <= 15; ++id) {
        Track& t = tr[id];
        if (t.inBurst) {
            Burst b = t.cur;
            b.endStep = step; b.endBt = s.BurnTime(); b.closed = false;
            b.dispMm = std::sqrt((t.pos.x - bs[id].pos.x) * (t.pos.x - bs[id].pos.x) + (t.pos.y - bs[id].pos.y) * (t.pos.y - bs[id].pos.y) + (t.pos.z - bs[id].pos.z) * (t.pos.z - bs[id].pos.z)) * 1000.0;
            b.rotDeg = quatAngleDeg(t.q, bs[id].q);
            b.pathMm = bs[id].pathMm;
            b.revEnd = (int)t.rev;
            t.bursts.push_back(b);
            t.inBurst = false;
        }
        for (const Burst& b : t.bursts) {
            bursts << b.id << ',' << b.startStep << ',' << b.endStep << ',' << b.startBt << ',' << b.endBt << ',' << (b.endStep - b.startStep) << ','
                   << b.dispMm << ',' << b.rotDeg << ',' << b.pathMm << ',' << b.peakLin << ',' << b.peakAng << ',' << b.peakDposMm << ',' << b.peakDangDeg << ','
                   << b.revStart << ',' << b.revEnd << ',' << b.stepsSinceRebuild << '\n';
        }
    }
    bursts.close();

    // ---- summary ----
    FILE* f = std::fopen((outDir + "/" + label + "-summary.json").c_str(), "wb");
    if (!f) { std::fprintf(stderr, "cannot write summary\n"); return 3; }
    std::fprintf(f, "{\n");
    std::fprintf(f, "  \"label\": \"%s\", \"mode\": \"%s\", \"burnScale\": %.6g, \"sessionBurnScale\": %.6g,\n", label.c_str(), mode.c_str(), burnScale, actualScale);
    std::fprintf(f, "  \"steps\": %lld, \"physicsSeconds\": %.4f, \"burnClockEnd\": %.4f, \"phaseEnd\": \"%ls\", \"initialSettled\": %s, \"ignited\": %s,\n",
                 step, (double)step / 60.0, s.BurnTime(), PhaseNameW(s.GetPhase()), initSettled ? "true" : "false", ignited ? "true" : "false");
    std::fprintf(f, "  \"fuelAwakeSteps\": %lld, \"fuelAsleepSteps\": %lld, \"stepsWithAnyAwakeFuel\": %lld, \"stepsWithRebuild\": %lld,\n", fuelAwakeSteps, fuelAsleepSteps, anyAwakeSteps, rebuiltSteps);
    std::fprintf(f, "  \"quiescentFraction\": %.6f, \"fuelAwakeFraction\": %.6f,\n", step > 0 ? 1.0 - (double)anyAwakeSteps / (double)step : 0.0,
                 (fuelAwakeSteps + fuelAsleepSteps) > 0 ? (double)fuelAwakeSteps / (double)(fuelAwakeSteps + fuelAsleepSteps) : 0.0);
    std::fprintf(f, "  \"shapeRebuilds\": %lld, \"wakeTransitions\": %lld, \"awakeStepSumPathMm\": %.4f,\n", totalRebuilds, totalWakes, sumPathMm);
    std::fprintf(f, "  \"maxAwakeStepDposMm\": %.6f, \"maxAwakeStepDangDeg\": %.6f, \"maxFuelSpeedMps\": %.6f,\n", maxAwakeStepDposMm, maxAwakeStepDangDeg, maxFuelSpeed);
    std::fprintf(f, "  \"asleepFuelWithZeroCachedContacts\": %lld,\n", totalAsleepNoContacts);
    std::fprintf(f, "  \"logs\": [\n");
    for (int id = 1; id <= 15; ++id) {
        const Track& t = tr[id];
        double burstDisp = 0; int nb = (int)t.bursts.size();
        double sumBurstDisp = 0, sumBurstRot = 0, maxBurstDisp = 0, maxBurstRot = 0, sumBurstDur = 0; int micro = 0, afterRebuild = 0;
        for (const Burst& b : t.bursts) {
            sumBurstDisp += b.dispMm; sumBurstRot += b.rotDeg; maxBurstDisp = std::max(maxBurstDisp, b.dispMm); maxBurstRot = std::max(maxBurstRot, b.rotDeg);
            sumBurstDur += (double)(b.endStep - b.startStep);
            if (b.dispMm < 1.0 && b.rotDeg < 0.25) ++micro;
            if (b.stepsSinceRebuild >= 0) ++afterRebuild;
        }
        std::fprintf(f, "    {\"id\": %d, \"rebuilds\": %lld, \"shapeRevision\": %llu, \"wakeTransitions\": %lld, \"awakeSteps\": %lld, \"asleepSteps\": %lld, \"asleepNoContacts\": %lld, "
                     "\"pathMm\": %.6f, \"maxAwakeStepDposMm\": %.6f, \"maxAwakeStepDangDeg\": %.6f, \"maxAwakeLinMps\": %.6f, \"maxAwakeAngRad\": %.6f, "
                     "\"awakeStepsDposOver0p05mm\": %lld, \"awakeStepsDposOver0p25mm\": %lld, \"awakeStepsRotOver0p05deg\": %lld, "
                     "\"bursts\": %d, \"microBurstsLt1mmLt0p25deg\": %d, \"burstsStartedWithin30StepsOfRebuild\": %d, \"burstSumDispMm\": %.6f, \"burstSumRotDeg\": %.6f, "
                     "\"burstMaxDispMm\": %.6f, \"burstMaxRotDeg\": %.6f, \"burstSumDurationSteps\": %.1f, \"stageEnd\": %d, \"appliedBurnEnd\": %.6f, \"axialEnd\": %.6f, \"radialEnd\": %.6f}%s\n",
                     id, t.rebuilds, (unsigned long long)t.rev, t.wakeTransitions, t.awakeSteps, t.asleepSteps, t.asleepNoContacts,
                     t.pathMm, t.maxAwakeDposMm, t.maxAwakeDangDeg, t.maxAwakeLin, t.maxAwakeAng,
                     t.awakeDposOver0p05mm, t.awakeDposOver0p25mm, t.awakeRotOver0p05deg,
                     nb, micro, afterRebuild, sumBurstDisp, sumBurstRot, maxBurstDisp, maxBurstRot, sumBurstDur, s.World().logBurnStage((std::uint32_t)id), t.applied, t.axial, t.radial, id < 15 ? "," : "");
        (void)burstDisp;
    }
    std::fprintf(f, "  ]\n}\n");
    std::fclose(f);

    std::printf("JITTER %s: scale=%.3f steps=%lld phys=%.3fs btEnd=%.3f phase=%ls | rebuilds=%lld (steps w/ rebuild=%lld) wakeTransitions=%lld | fuel awake steps=%lld asleep=%lld quiescent=%.4f awakeFrac=%.4f | path=%.3f mm | maxAwakeStepDpos=%.5f mm dang=%.5f deg | asleepNoContacts=%lld\n",
                label.c_str(), actualScale, step, (double)step / 60.0, s.BurnTime(), PhaseNameW(s.GetPhase()), totalRebuilds, rebuiltSteps, totalWakes,
                fuelAwakeSteps, fuelAsleepSteps, step > 0 ? 1.0 - (double)anyAwakeSteps / (double)step : 0.0,
                (fuelAwakeSteps + fuelAsleepSteps) > 0 ? (double)fuelAwakeSteps / (double)(fuelAwakeSteps + fuelAsleepSteps) : 0.0,
                sumPathMm, maxAwakeStepDposMm, maxAwakeStepDangDeg, totalAsleepNoContacts);
    for (int id = 1; id <= 15; ++id) {
        const Track& t = tr[id];
        if (t.rebuilds == 0 && t.awakeSteps == 0) continue;
        int micro = 0, after = 0; double maxD = 0, sumD = 0;
        for (const Burst& b : t.bursts) { sumD += b.dispMm; maxD = std::max(maxD, b.dispMm); if (b.dispMm < 1.0 && b.rotDeg < 0.25) ++micro; if (b.stepsSinceRebuild >= 0) ++after; }
        std::printf("  id=%2d reb=%3lld wakes=%3lld awakeSteps=%5lld pathMm=%9.3f bursts=%3d micro=%3d afterRebuild=%3d sumBurstDisp=%9.3f maxBurstDisp=%.4f maxAwakeStep=%.5f mm/%.5f deg\n",
                    id, t.rebuilds, t.wakeTransitions, t.awakeSteps, t.pathMm, (int)t.bursts.size(), micro, after, sumD, maxD, t.maxAwakeDposMm, t.maxAwakeDangDeg);
    }
    std::fflush(stdout);
    return 0;
}

#include "final_session.h"
#include "splitwood_collision.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdlib>
#include <limits>

namespace finalgame {
namespace {

using firelight::world::Contact;
using firelight::world::LogPose;
using firelight::world::Quat;
using firelight::world::Vec3;

// Must match firelight_render.hlsl (MESH_CENTRE_X / MESH_HALF_LEN / MESH_SCALE_R).
constexpr float kMeshCentreX = 0.011f;
constexpr float kMeshHalfLen = 0.231f;
constexpr float kMeshScaleR = 0.080f;
constexpr float kPiF = 3.14159265358979323846f;

inline float Clamp01(float v) { return std::max(0.0f, std::min(1.0f, v)); }
inline float Smooth(float e0, float e1, float x) {
    if (e1 <= e0) return x >= e1 ? 1.0f : 0.0f;
    float t = Clamp01((x - e0) / (e1 - e0));
    return t * t * (3.0f - 2.0f * t);
}
constexpr float kDeg = kPiF / 180.0f;

// [mass-sized burn] Normalized burn curve: concave so the wood toasts/chars early
// but is fully converted exactly at u = 1.  u is now the LOG'S OWN normalized
// progress: u_i = burnClock_i / burnDuration_i, where the per-log
// burnDuration_i comes from its pristine wood mass (see BurnDurationForMass
// in final_session.h).  For the 0.80 kg reference log:
//   u = 0.1 (60 s)  -> 0.128,   u = 0.5 (300 s) -> 0.593,
//   u = 0.9 (540 s) -> 0.908,   u = 1.0 (600 s) -> 1.000.
// A lighter log reaches u = 0.5 earlier (e.g. a 0.35 kg kindling piece after
// ~182 s), a heavier one later (a 1.27 kg half-log after ~396 s).
double BurnCurve(double u) {
    if (!(u > 0.0)) return 0.0;
    if (u >= 1.0) return 1.0;
    return 1.0 - std::pow(1.0 - u, 1.30);
}

// [burn] Flame growth signal for a log, driven by its effective hot
// seconds (NOT by the slow normalized burn).  It deliberately follows the old
// stage6 burn trajectory for the first ~15 s (2 s: 0.16, 6 s: 0.52, 12 s: 0.80)
// so the accepted early flame sizing is preserved while the physical burn is a
// 10-minute curve.
double FlameGrow(double hotSeconds) {
    if (!(hotSeconds > 0.0)) return 0.0;
    return 1.0 - std::exp(-std::pow(hotSeconds / 8.0, 1.25));
}

// Flames die down over the final ~18 % of a log's normalized burn
// (from burn 0.82 to 1.0; ~492..600 s for the reference 0.80 kg log, earlier
// for lighter logs / later for heavier ones because burn is per-log normalized).
float FlameFade(double burn) { return 1.0f - Smooth(0.82f, 1.0f, (float)burn); }

Quat qConj(const Quat& q) { return { -q.x, -q.y, -q.z, q.w }; }
Vec3 vAdd(const Vec3& a, const Vec3& b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
Vec3 vScale(const Vec3& a, float s) { return { a.x * s, a.y * s, a.z * s }; }

// [burn geometry] There is no presentation-only burn mirror any more.
// The Jolt hull and the rendered mesh are deformed by the same body-local
// scale (world::World::burnDeformFor -> LogPose::axialScale/radialScale), so
// Jolt contact points reported for the shrunken hull already lie on the
// visible remaining log.  Flame roots use them directly.

// [throw] Deterministic zero-mean dither in [-1, 1) for one release
// channel.  Uses only the pickup serial, the log id and the channel index, so
// it is independent of wall clock / OS randomness and identical on replay.
float ThrowDither(std::uint32_t serial, std::uint32_t logId, std::uint32_t channel) {
    std::uint64_t h = (std::uint64_t)serial * 0x9E3779B97F4A7C15ull
                    ^ (std::uint64_t)logId * 0xB7E151628AED2A6Bull
                    ^ ((std::uint64_t)channel + 1u) * 0x94D049BB133111EBull;
    h ^= h >> 30; h *= 0xBF58476D1CE4E5B9ull;
    h ^= h >> 27; h *= 0x94D049BB133111EBull;
    h ^= h >> 31;
    return (float)((double)(h >> 11) * (1.0 / 9007199254740992.0) * 2.0 - 1.0);
}

} // namespace

const wchar_t* PhaseNameW(Phase p) {
    switch (p) {
    case Phase::Gathering: return L"Gathering";
    case Phase::ReadyToIgnite: return L"ReadyToIgnite";
    case Phase::Burning: return L"Burning";
    case Phase::BurnedOut: return L"BurnedOut";
    }
    return L"Unknown";
}

// [mass-sized burn] Mass -> full-burn duration of ONE log on the combustion clock.
//   duration = clamp(kBurnRefDuration * (massKg / kBurnRefMassKg)^kBurnMassExponent,
//                    kBurnDurationMin, kBurnDurationMax)
// The exponent (0.60) and reference mass (0.80 kg) are documented in
// final_session.h.  This is the only place the mapping lives; the session calls
// it once per log at enrollment with the log's pristine Jolt hull mass.
double BurnDurationForMass(double massKg) {
    const double m = (std::isfinite(massKg) && massKg > 0.0) ? massKg : kBurnRefMassKg;
    const double raw = kBurnRefDuration * std::pow(m / kBurnRefMassKg, kBurnMassExponent);
    return std::clamp(raw, kBurnDurationMin, kBurnDurationMax);
}

// -----------------------------------------------------------------------------
// Quaternion helpers (Hamilton product: QMul(a,b) applies b first, then a)
// -----------------------------------------------------------------------------
Quat GameSession::QMul(const Quat& a, const Quat& b) {
    return {
        a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
        a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
        a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
        a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z
    };
}
Quat GameSession::QAxisAngle(float ax, float ay, float az, float radians) {
    const float n = std::sqrt(ax * ax + ay * ay + az * az);
    if (!(n > 1.0e-12f)) return Quat{};
    const float s = std::sin(radians * 0.5f) / n;
    return { ax * s, ay * s, az * s, std::cos(radians * 0.5f) };
}
Vec3 GameSession::QRotate(const Quat& q, const Vec3& v) {
    // v' = v + 2*w*cross(q.xyz,v) + 2*cross(q.xyz, cross(q.xyz,v))
    const float tx = 2.0f * (q.y * v.z - q.z * v.y);
    const float ty = 2.0f * (q.z * v.x - q.x * v.z);
    const float tz = 2.0f * (q.x * v.y - q.y * v.x);
    return {
        v.x + q.w * tx + (q.y * tz - q.z * ty),
        v.y + q.w * ty + (q.z * tx - q.x * tz),
        v.z + q.w * tz + (q.x * ty - q.y * tx)
    };
}

// -----------------------------------------------------------------------------
// World configuration aligned with the legacy/3D fireplace environment
// (env_render.hlsl): firebox half width 0.47 at the jamb, back wall z=-0.46,
// facade front plane z=+0.035, ash bed rising to ~0.10 at the centre, stone
// hearth / room floor at y=0.  Hearth logs rest on the raised firebox floor at
// y=0.03, which puts the bottom-log centres at 0.094 m — the legacy pile
// height.  The rack keeps the 3D physics prototype's exact 12-log
// close-packed layout (pitch 0.122, shelf top 0.24) at x=1.10, in front of the
// brick facade on the right side of the hearth.
// -----------------------------------------------------------------------------
firelight::world::WorldConfig GameSession::MakeConfig() {
    firelight::world::WorldConfig c{};
    c.floorY = 0.0f;
    // [final] The hearth slab must support the whole three-log starter
    // pile: with hearthFrontZ = 0.05 the front bottom log (centre z = +0.059)
    // tipped off the 3 cm slab edge during initial settling.  The slab now
    // reaches z = 0.14 (the cheeks with it), the floor is 12 mm above the
    // environment's y = 0 surface — the logs sit at the legacy pile height.
    c.hearthHalfWidth = 0.465f;
    c.hearthBackZ = -0.45f;
    c.hearthFrontZ = 0.14f;
    c.hearthFloorY = 0.012f;
    c.wallThickness = 0.03f;
    c.wallTopY = 0.80f;
    // [stage14 wood niche] The rack is no longer a cabinet standing in front of
    // the wall: three thick timber shelves are built into the arched niche in
    // the wall right of the fireplace (env_render.hlsl E_NICHE_* / E_SHELF_*).
    // The 12 spares rest fully inside the recess (z -0.52..-0.02, facade at
    // +0.035) with ~20 cm of air on both sides and ~4 cm between rows.
    c.rackCenterX = 1.11f;
    c.rackHalfWidth = 0.40f;
    c.rackShelfY = 0.19f;
    c.rackShelfThickness = 0.042f;
    c.rackBackZ = -0.52f;
    c.rackFrontZ = -0.02f;
    c.rackBoardThickness = 0.025f;      // legacy cabinet field, no longer emitted
    c.rackSideHeight = 0.36f;           // legacy cabinet field
    c.rackBackHeight = 0.36f;           // legacy cabinet field
    c.rackLipHeight = 0.035f;           // legacy cabinet field
    c.rackRowPitch = 0.135f;
    c.rackTierThickness = 0.035f;
    c.jitterDegrees = 10.0f;          // deterministic ±10 deg pickup yaw jitter
    c.jitterSeed = 417ull;
    c.workerThreads = 4;
    return c;
}

bool GameSession::InHearth(const Vec3& p) {
    return p.x > -0.455f && p.x < 0.455f && p.z > -0.445f && p.z < 0.135f && p.y > 0.02f && p.y < 0.62f;
}
bool GameSession::InHearth(const LogPose& p) { return InHearth(p.position); }

// -----------------------------------------------------------------------------
// Lifecycle
// -----------------------------------------------------------------------------
GameSession::GameSession() { Reset(); }
GameSession::~GameSession() = default;

void GameSession::Reset() {
    world_.reset();
    world_ = std::make_unique<firelight::world::World>(MakeConfig());
    thermal_.assign(world_->logCount(), SimBody{});
    flames_.clear();
    fireRoots_.clear();            // [contact fire]
    fireRootPatchCount_ = 0;
    fireRootCandCount_ = 0;
    flameAcc_ = 0.0;
    accum_ = 0.0;
    burnTime_ = 0.0;
    // [collapse waves] The next wave is wave 1 at t = kBurnWaveIntervalSec; the
    // initial interval [0, interval) is wave 0 and must not rebuild anything (all targets
    // are still pristine wood).
    lastCollapseWave_ = 0;
    // [burn] Test/capture acceleration of the combustion clock only.
    // Physics, Jolt dt and rendering stay real-time; default (unset / 1.0)
    // is the production mass-sized burn (600 s for the 0.80 kg reference log).
    // Accepted range 0.01 .. 1000.
    burnScale_ = 1.0;
    if (const char* env = std::getenv("FIRELIGHT_BURN_SCALE")) {
        char* end = nullptr;
        const double v = std::strtod(env, &end);
        if (end && end != env && std::isfinite(v) && v > 0.0) burnScale_ = std::clamp(v, 0.01, 1000.0);
    }
    phase_ = Phase::Gathering;
    heldId_ = 0;
    aimQuat_ = Quat{};
    aimX_ = kAimDefaultX; aimZ_ = kAimDefaultZ;
    std::memset(burning_, 0, sizeof(burning_));
    for (int i = 0; i < 16; ++i) contactCache_[i].clear();
    for (int i = 0; i < 16; ++i) rootCache_[i].clear();
    for (int i = 0; i < 16; ++i) noContactSteps_[i] = 0;
    for (int i = 0; i < 16; ++i) shapeRevSeen_[i] = 0;
    fireRefValid_ = false;
    fireRef_ = Vec3{};
    // [fire-wave stability] a new world starts a new flame-emission budget
    fireRootEmissionBudget_ = 0.0;
    fireRootBudgetValid_ = false;
    fireRootBudgetBirthTime_ = 0.0;
    last_ = ActionInfo{};
    lastRefill_ = RefillReport{};
    hoverId_ = 0;
    CameraRightAxis(kCameraAzimuthDeg, camRight_[0], camRight_[1], camRight_[2]);
    Reseed();
}

void GameSession::SetSeed(float s) { seed_ = s; Reseed(); }

void GameSession::Reseed() {
    uint32_t a = (uint32_t)std::max(0.0f, seed_ * 1000.0f + 0.5f);
    rng_ = Lcg((a * 2654435761u) ^ 0x9E3779B9u);
}

void GameSession::SetCameraRight(float x, float y, float z) {
    const float n = std::sqrt(x * x + y * y + z * z);
    if (n > 1.0e-8f) { camRight_[0] = x / n; camRight_[1] = y / n; camRight_[2] = z / n; }
}

// -----------------------------------------------------------------------------
// Clock
// -----------------------------------------------------------------------------
void GameSession::Advance(float dtWallSeconds) {
    if (!(dtWallSeconds > 0.0f) || !std::isfinite(dtWallSeconds)) return;
    if (!world_ || !world_->valid()) return;
    const double fixedDt = world_->config().fixedDt;
    accum_ += std::min((double)dtWallSeconds, (double)kMaxFrameDt);
    int guard = 0;
    while (accum_ >= fixedDt && guard++ < 4) {
        StepFixed();
        accum_ -= fixedDt;
    }
    if (accum_ < 0.0) accum_ = 0.0;
}

bool GameSession::SettleAll(int maxSteps) {
    if (!world_ || !world_->valid()) return false;
    for (int i = 0; i < maxSteps; ++i) {
        if (world_->allLogsSleeping()) break;
        StepFixed();
    }
    return world_->allLogsSleeping();
}

void GameSession::StepFixed() {
    if (!world_ || !world_->valid()) return;
    if (!world_->step()) return;
    const double dt = world_->config().fixedDt;
    const double cdt = dt * burnScale_;          // [burn] combustion-clock seconds
    // [burn] Enrollment must happen BEFORE the contact cache is weighted
    // so that a log which has just landed / was dropped into the hearth is seen
    // as a heat source by its neighbours in the very same step.
    if (phase_ == Phase::Burning) EnrollHearthLogs();
    RefreshContactCache();
    if (phase_ == Phase::Burning) {
        burnTime_ += cdt;
        UpdateThermal(cdt);
        UpdateEmbers(cdt);
        SyncBurnShapes();         // [burn geometry] collider+visual burn deformation follows per-log burn
        UpdateFireRoots();       // [contact fire] real contacts -> flame tongues
        UpdateFlames((float)dt); // flame particles stay a real-time cosmetic effect
    } else if (phase_ == Phase::BurnedOut) {
        // [burn] The ember bed keeps cooling and existing flame particles
        // finish their lives; no new heat is generated and no new flames spawn.
        UpdateEmbers(cdt);
        SyncBurnShapes();         // [burn geometry] consumed logs stay at their final low-ember shape
        UpdateFlames((float)dt);
    }
    UpdatePhase();
}

void GameSession::UpdatePhase() {
    const int placed = FreshPlacedCount();
    const int settled = FreshPlacedSettledCount();
    if (phase_ == Phase::Gathering) {
        if (placed >= kPlacedNeeded && settled >= kPlacedNeeded) phase_ = Phase::ReadyToIgnite;
    } else if (phase_ == Phase::ReadyToIgnite) {
        if (placed < kPlacedNeeded) {
            // [gameplay] The laid pile dissolved.  On a pristine hearth we
            // are back in Gathering; on a hearth that already holds terminal
            // ash from an earlier fire we are simply BurnedOut again (still
            // ignitable as soon as 3 fresh settled logs lie in the firebox).
            phase_ = (ConsumedCount() > 0) ? Phase::BurnedOut : Phase::Gathering;
        }
    } else if (phase_ == Phase::Burning) {
        // [burn] The phase ends ONLY when there is no active burnable
        // fuel left.  There is no timer cutoff: each log is consumed at its own
        // bornAt + per-log burnDuration (burn -> 1, terminal ash), while any log
        // added in time keeps Burning alive for its own mass-sized horizon.
        // [mass-sized burn] Logs that started together no longer end together.
        if (BurningCount() == 0) phase_ = Phase::BurnedOut;
    } else if (phase_ == Phase::BurnedOut) {
        // [burn] Rekindle: a fresh log touching the hearth/pile while
        // the ember bed is still warm re-enters Burning with its own horizon.
        if (EmbersWarm() && TryRekindle()) phase_ = Phase::Burning;
        // [gameplay] Cold-restart path for indefinite play: once the rack
        // has been reloaded and the player has laid a fresh pile of 3 settled
        // logs into the (possibly cold) hearth, the normal ignition gate opens
        // again.  Space/Enter/click then enrolls ONLY those fresh logs at the
        // current combustion clock; the old ash stays terminal.
        else if (settled >= kPlacedNeeded) phase_ = Phase::ReadyToIgnite;
    }
}

// -----------------------------------------------------------------------------
// [burn] Combustion membership / consumption / ember bed
// -----------------------------------------------------------------------------
void GameSession::EnrollLog(std::uint32_t id) {
    if (id < 1 || id > 15) return;
    SimBody& tb = thermal_[(size_t)(id - 1)];
    if (burning_[id - 1] || tb.consumed) return;
    burning_[id - 1] = true;
    tb.bornAt = burnTime_;
    tb.age = 0.0;
    tb.burnClock = 0.0;
    tb.burn = 0.0;
    // [mass-sized burn] Fix this log's full-burn horizon from the PRISTINE wood it
    // is made of.  A never-ignited log has not been reshaped, so logPose().mass
    // is its original Jolt hull mass (split-wood variant scaled to THIS log's
    // own length/radius spec x 560 kg/m^3).  It is read once here, so later
    // staged hull shrinkage / mass loss never changes the horizon, and refuel /
    // rekindle logs get their own duration at their own enrollment.
    {
        const double pristineMass = (double)world_->logPose(id).mass;
        tb.burnMassKg = (std::isfinite(pristineMass) && pristineMass > 0.0) ? pristineMass : kBurnRefMassKg;
        tb.burnDuration = BurnDurationForMass(tb.burnMassKg);
    }
    tb.heat = 0.0;
    tb.total = 0.0;
    tb.nsrc = 0;
    for (ContactSource& s : tb.src) s = ContactSource{};
}

void GameSession::EnrollHearthLogs() {
    if (!world_ || !world_->valid() || phase_ != Phase::Burning) return;
    for (std::uint32_t id = 1; id <= 15; ++id) {
        if (burning_[id - 1] || thermal_[(size_t)(id - 1)].consumed) continue;
        const LogPose p = world_->logPose(id);
        if (!p.inWorld || p.held) continue;
        if (InHearth(p.position)) EnrollLog(id);   // in flight over the hearth is OK: heat only comes from real contacts
    }
}

void GameSession::ConsumeLog(std::uint32_t id) {
    if (id < 1 || id > 15) return;
    SimBody& tb = thermal_[(size_t)(id - 1)];
    // The last live heat becomes the residual ember heat of the ash pile.
    tb.emberHeat = std::clamp(tb.heat, 0.55, 1.0);
    tb.ashAge = 0.0;
    tb.consumed = true;
    // [mass-sized burn] Terminal clock value is this log's own horizon, not 600.
    tb.burnClock = tb.burnDuration;
    tb.burn = 1.0;
    tb.heat = 0.0;
    tb.total = 0.0;
    tb.nsrc = 0;
    for (ContactSource& s : tb.src) s = ContactSource{};
    burning_[id - 1] = false;
    // [collapse waves] Keep the resting-support contact cache until the
    // terminal stage-20 hull is really applied (next shared wave, or the
    // end-of-fire flush in SyncBurnShapes).  Until then the body still has its
    // stage-19 hull and is asleep; clearing the cache here would make it a
    // sleeping log without recorded contacts for up to one wave interval.
    // SyncBurnShapes clears both caches at the terminal SetShape, which
    // activates the body so Jolt re-reports its real contacts before it sleeps
    // again.  Thermal / flame / glow paths already skip consumed logs, so the
    // retained cache never feeds heat or fire.
    noContactSteps_[id] = 0;
}

// [burn geometry / jitter audit] Drive the physics burn deformation from
// the SAME per-log thermal burn the renderer receives.  world::World rebuilds
// the log's Jolt convex hull only when the requested progress reaches the next
// discrete collapse stage (kBurnStageCount equal steps of the shrink curve) and
// the body is asleep, or when the final t == 1 consumption is applied; an awake
// body is held at its applied stage until it sleeps unless it falls
// kBurnMaxPendingStages behind.  Between stages the collider AND the rendered
// scale stay at exactly the same applied stage value, so the pile sleeps without
// being touched; one rebuild then lets gravity settle it on the new hull.  The
// old per-~3-s rebuild + wake-everything-in-reach policy was the visible micro
// tremble.  Nothing here moves a body by hand: the pose stays the Jolt pose.
//
// [collapse waves] v0.2/v0.3 fed every log's continuously advancing target to
// World::setLogBurn on every step, so each log crossed its own stage thresholds
// at a different time; Jolt's SetShape(Activate) then woke the whole resting
// contact island ~105 times instead of the ~20 shared pulses of the v0.1 600 s
// burn.  The collider / mesh stage is now applied only on shared wall-clock
// waves (kBurnWaveIntervalSec of the global burn clock); per-log mass-sized
// horizons still drive heat, char colour and the final consumption deadline:
//   * non-wave steps: burning logs are not reshaped at all; the applied stage
//     is held exactly in both the collider and the rendered dimensions;
//   * a wave step (shared wave index changed): every burning log snaps to its
//     own current target stage in the SAME fixed step, forced even if a body is
//     still awake (no split/delayed rebuild).  A light log therefore advances
//     ~2 stages per wave and a heavy one ~1 - still one pile-wide pulse;
//   * a log's own finish deadline still ends its burn/heat immediately, but its
//     terminal stage-20 ember lump is applied at the next shared wave (so even
//     the six final collapses ride the wave instead of adding six lone wakes
//     within a few seconds of a wave).  The pause at ~stage 19 is a ~10 %
//     volume difference from the final lump, still a low ember body, and its
//     collider equals its rendered dimensions the whole time.  Once no burning
//     member is left the remaining terminal lumps are flushed at once, so a
//     fire always ends with every consumed log at stage 20;
//   * logs enrolled later (refuel / rekindle) join the next global wave; their
//     age / burnClock / burn are untouched, so distinct finish times remain.
// The World-level staged/hysteretic policy stays as it was for direct API
// callers; only the wave call passes applyWhileAwake=true.
void GameSession::SyncBurnShapes() {
    if (!world_ || !world_->valid()) return;
    const long long wave = BurnWaveIndexAt(burnTime_);
    const bool waveDue = (wave != lastCollapseWave_);
    lastCollapseWave_ = wave;
    bool anyBurning = false;
    for (int i = 0; i < 16; ++i) if (burning_[i]) { anyBurning = true; break; }
    // BurnedOut (or the very step the last member is consumed): no later wave
    // will come for the fire, so terminal lumps must be complete now.
    const bool flushTerminal = (phase_ != Phase::Burning) || !anyBurning;
    for (std::uint32_t id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        float target = 0.0f;
        bool apply = false, force = false;
        if (tb.consumed) {
            // Terminal low ember lump: next shared wave, not a lone off-wave
            // wake at the finish deadline.  World::setLogBurn already applies
            // t == 1 immediately (finalCollapse bypasses the awake gate).
            if (!waveDue && !flushTerminal) continue;
            target = 1.0f;
            apply = true;
        } else if (burning_[id - 1]) {
            // Burning logs are reshaped ONLY at shared global waves.  Between
            // waves the applied stage is held exactly (collider == visuals).
            if (!waveDue) continue;
            target = Clamp01((float)tb.burn);
            apply = true;
            force = true;                     // one island pulse per wave, no split/delayed rebuild
        } else {
            continue;                         // never-ignited wood stays pristine
        }
        if (!apply) continue;
        if (!world_->setLogBurn(id, target, force)) continue;
        const std::uint64_t rev = world_->logShapeRevision(id);
        if (rev != shapeRevSeen_[id - 1]) {
            shapeRevSeen_[id - 1] = rev;
            // Jolt invalidated this body's contact cache in SetShape and the
            // body was activated, so the next listener pass reports contacts
            // on the new hull and replaces the cached points.  Restart the
            // active-without-contact grace timer; consumed logs drop their
            // caches entirely (they are no longer thermal/flame sources).
            noContactSteps_[id - 1] = 0;
            if (tb.consumed) { contactCache_[id].clear(); rootCache_[id].clear(); }
        }
    }
}

bool GameSession::TryRekindle() {
    if (!world_ || !world_->valid()) return false;
    bool any = false;
    for (std::uint32_t id = 1; id <= 15; ++id) {
        SimBody& tb = thermal_[(size_t)(id - 1)];
        if (tb.consumed || burning_[id - 1]) continue;
        const LogPose p = world_->logPose(id);
        if (!p.inWorld || p.held) continue;
        if (!InHearth(p.position)) continue;
        // A rekindle needs a REAL touch on the ember bed / pile: contactCache_
        // is filled from this step's Jolt listener (and kept while asleep).
        if (contactCache_[id].empty()) continue;
        EnrollLog(id);
        last_ = ActionInfo{};
        last_.action = "rekindle";
        last_.logId = id;
        last_.x = p.position.x; last_.y = p.position.y; last_.z = p.position.z;
        any = true;
    }
    if (any) fireRootBudgetValid_ = false;   // [fire-wave stability] rekindle starts a fresh budget
    return any;
}

// -----------------------------------------------------------------------------
// Gameplay
// -----------------------------------------------------------------------------
// [gameplay] A rack spare is a rack-origin log (id 1..12) that is fresh
// wood: not a burning member, not consumed ash, not held, in the world and
// resting in the rack region.  The spatial rule is the one suggestPickLog /
// RackRemainingCount already use.  Refilled logs are ordinary spares again.
bool GameSession::IsRackSpare(std::uint32_t id) const {
    if (!world_ || !world_->valid() || id < 1u || id > 12u) return false;
    if (burning_[id - 1u] || thermal_[(size_t)(id - 1u)].consumed) return false;
    if (heldId_ == id) return false;
    const LogPose p = world_->logPose(id);
    if (!p.inWorld || p.held) return false;
    const firelight::world::WorldConfig& cfg = world_->config();
    return p.position.x >= cfg.rackCenterX - cfg.rackHalfWidth - 0.02f;
}

std::vector<std::uint32_t> GameSession::RackSpareIds() const {
    std::vector<std::uint32_t> out;
    for (std::uint32_t id = 1; id <= 12; ++id) {
        if (IsRackSpare(id)) out.push_back(id);
    }
    return out;
}

// Exact point-select: cast the pointer ray against the live convex hull of
// every pickable spare and keep the nearest hit (what the player sees first).
std::uint32_t GameSession::SpareAtRay(const Vec3& rayOrigin, const Vec3& rayDirection, float* outDistance) const {
    std::uint32_t best = 0;
    float bestT = std::numeric_limits<float>::infinity();
    if (world_ && world_->valid()) {
        for (std::uint32_t id = 1; id <= 12; ++id) {
            if (!IsRackSpare(id)) continue;
            float t = 0.0f;
            if (world_->raycastLog(id, rayOrigin, rayDirection, t) && t < bestT) {
                bestT = t;
                best = id;
            }
        }
    }
    if (outDistance) *outDistance = best ? bestT : 0.0f;
    return best;
}

bool GameSession::TryPickAtRay(const Vec3& rayOrigin, const Vec3& rayDirection, std::uint32_t& outId, float* outDistance) {
    outId = 0;
    float bestT = 0.0f;
    const std::uint32_t id = SpareAtRay(rayOrigin, rayDirection, &bestT);
    if (outDistance) *outDistance = id ? bestT : 0.0f;
    if (id == 0) return false;
    if (!TryPickSpare(id)) return false;
    outId = id;
    return true;
}

std::uint32_t GameSession::DefaultSpareId() const {
    if (!world_ || !world_->valid()) return 0;
    // Preferred: the legacy front/top rule.  It could only name a non-spare if
    // a burning rack-origin log had been knocked into the rack region; then
    // fall back to the highest, then furthest-forward genuine spare.
    const std::uint32_t suggested = world_->suggestPickLog();
    if (IsRackSpare(suggested)) return suggested;
    std::uint32_t best = 0;
    float bestY = -1.0e9f, bestZ = -1.0e9f;
    for (std::uint32_t id = 1; id <= 12; ++id) {
        if (!IsRackSpare(id)) continue;
        const LogPose p = world_->logPose(id);
        if (p.position.y > bestY + 1.0e-4f ||
            (std::fabs(p.position.y - bestY) <= 1.0e-4f && p.position.z > bestZ + 1.0e-6f)) {
            bestY = p.position.y; bestZ = p.position.z; best = id;
        }
    }
    return best;
}

bool GameSession::TryPickDefault() {
    if (!world_ || !world_->valid() || heldId_ != 0) return false;
    // [burn] Refueling is allowed in every phase: spare logs can be taken
    // from the right-hand rack during Burning and again after BurnedOut.
    // IsRackSpare() only accepts fresh rack logs still resting at the rack, so
    // a burning / consumed / dropped hearth log can never be picked or re-burned.
    return TryPickSpare(DefaultSpareId());
}

bool GameSession::TryPickSpare(std::uint32_t id) {
    if (!world_ || !world_->valid() || heldId_ != 0) return false;
    if (!IsRackSpare(id)) return false;
    LogPose before;
    if (!world_->queryLogPose(id, before)) return false;
    if (!world_->pickup(id)) return false;
    // [burn] A taken log must not carry stale rack-support contacts into
    // its flight: they would otherwise warm it (wallContact) and could trigger a
    // BurnedOut rekindle while it is still airborne above the embers.  Contacts
    // are rebuilt from real Jolt touches after the release.
    contactCache_[id].clear();
    rootCache_[id].clear();
    noContactSteps_[id] = 0;
    heldId_ = id;
    aimQuat_ = before.orientation;     // the held log keeps its picked orientation + jitter
    pickupQuat_ = before.orientation;
    aimYawDeg_ = 0.0f;
    aimPitchDeg_ = 0.0f;
    aimX_ = std::clamp(before.position.x, kAimMinX, kAimMaxX);
    aimZ_ = std::clamp(before.position.z, kAimMinZ, kAimMaxZ);
    last_ = ActionInfo{};
    last_.action = "pick";
    last_.logId = id;
    last_.x = before.position.x; last_.y = before.position.y; last_.z = before.position.z;
    last_.jitterYawDeg = world_->heldJitterYaw(id) * (180.0f / kPiF);
    hoverId_ = 0;
    return true;
}

void GameSession::SetAimFromPlane(float worldX, float worldZ) {
    // The mouse ray is quantised to a 5 mm control grid on the hold plane: the
    // motion stays smooth at 1600x900 (>= 0.9 px per step) and the live mouse
    // reproduces the exact aim points of the deterministic --capture script.
    auto snap = [](float v, float lo, float hi) {
        if (!std::isfinite(v)) return lo;
        // integer millimetres, rounded to 5 mm, divided back: 160 mm -> 160/1000
        // is the correctly rounded float 0.16f, identical to the capture script's literals.
        const float mm = std::round(v * 200.0f) * 5.0f;
        return std::clamp(mm / 1000.0f, lo, hi);
    };
    aimX_ = snap(worldX, kAimMinX, kAimMaxX);
    aimZ_ = snap(worldZ, kAimMinZ, kAimMaxZ);
    if (heldId_ != 0) ApplyHeld();
}

bool GameSession::SetAimOrientationDeg(float yawDeg, float pitchDeg) {
    if (heldId_ == 0 || !std::isfinite(yawDeg) || !std::isfinite(pitchDeg)) return false;
    aimYawDeg_ = yawDeg;
    aimPitchDeg_ = std::clamp(pitchDeg, -kPitchLimitDeg, kPitchLimitDeg);
    RebuildAimQuat();
    ApplyHeld();
    return true;
}

// aimQuat_ = R_camRight(pitch) * R_worldY(yaw) * pickedOrientation   (all quaternions)
void GameSession::RebuildAimQuat() {
    const Quat qy = QAxisAngle(0.0f, 1.0f, 0.0f, aimYawDeg_ * kDeg);
    const Quat qp = QAxisAngle(camRight_[0], camRight_[1], camRight_[2], aimPitchDeg_ * kDeg);
    aimQuat_ = QMul(qp, QMul(qy, pickupQuat_));
}

void GameSession::ApplyHeld() {
    if (heldId_ == 0) return;
    world_->updateHeld(heldId_, Vec3{ aimX_, kHoldPlaneY, aimZ_ }, aimQuat_);
}

bool GameSession::TurnYaw(float degrees) {
    if (heldId_ == 0 || !std::isfinite(degrees)) return false;
    // yaw about world +Y; the composition is rebuilt from the picked orientation
    // so that yaw/pitch are independent, bounded controls (no accumulated drift).
    aimYawDeg_ += degrees;
    while (aimYawDeg_ > 180.0f) aimYawDeg_ -= 360.0f;
    while (aimYawDeg_ <= -180.0f) aimYawDeg_ += 360.0f;
    RebuildAimQuat();
    ApplyHeld();
    return true;
}

bool GameSession::TiltPitch(float degrees) {
    if (heldId_ == 0 || !std::isfinite(degrees)) return false;
    const float next = std::clamp(aimPitchDeg_ + degrees, -kPitchLimitDeg, kPitchLimitDeg);
    if (next == aimPitchDeg_) return false;
    aimPitchDeg_ = next;
    RebuildAimQuat();
    ApplyHeld();
    return true;
}

bool GameSession::Release(bool throwIt) {
    if (heldId_ == 0 || !world_ || !world_->valid()) return false;
    const std::uint32_t id = heldId_;
    LogPose heldPose;
    world_->queryLogPose(id, heldPose);
    const Vec3 axis = QRotate(aimQuat_, Vec3{ 0.0f, 1.0f, 0.0f });
    Vec3 v{}, w{};
    if (throwIt) {
        // [throw] Gentle, mostly vertical release in the held (chosen)
        // orientation: no forced spin.  A tiny deterministic dither supplies the
        // natural difference between throws without any screen-parallel twirl.
        const std::uint32_t serial = (std::uint32_t)world_->pickupSerial();
        const float dYaw    = ThrowDither(serial, id, 0) * kThrowYawJitter;
        const float dTumble = ThrowDither(serial, id, 1) * kThrowTumbleJitter;
        const float dRoll   = ThrowDither(serial, id, 2) * kThrowRollJitter;
        const float dSide   = ThrowDither(serial, id, 3) * kThrowSideJitter;
        const float dLift   = ThrowDither(serial, id, 4) * kThrowLiftJitter;
        v = vScale(axis, kThrowSpeed);
        v.x += camRight_[0] * dSide;
        v.y += kThrowArcUp + camRight_[1] * dSide + dLift;
        v.z += camRight_[2] * dSide;
        w = Vec3{ camRight_[0] * (-dTumble) + axis.x * dRoll,
                  camRight_[1] * (-dTumble) + axis.y * dRoll + dYaw,
                  camRight_[2] * (-dTumble) + axis.z * dRoll };
    }
    if (!world_->releaseHeld(id, v, w)) return false;
    heldId_ = 0;
    hoverId_ = 0;              // recomputed by the host from the pointer ray
    last_ = ActionInfo{};
    last_.action = "release";
    last_.logId = id;
    last_.x = heldPose.position.x; last_.y = heldPose.position.y; last_.z = heldPose.position.z;
    last_.velocity = v; last_.angularVelocity = w;
    last_.yawDeg = std::atan2(axis.x, axis.z) * (180.0f / kPiF);
    last_.pitchDeg = std::asin(std::clamp(axis.y, -1.0f, 1.0f)) * (180.0f / kPiF);
    return true;
}

bool GameSession::TryIgnite() {
    if (phase_ != Phase::ReadyToIgnite || !world_ || !world_->valid()) return false;
    // Validate first, then mutate (a refused ignition must leave no trace).
    std::uint32_t ids[16] = {};
    int n = 0;
    Vec3 c{};
    for (std::uint32_t id : world_->logIds()) {
        const LogPose p = world_->logPose(id);
        if (!(id >= 1 && id <= 15) || p.held || !p.inWorld || !InHearth(p.position)) continue;
        const size_t ti = (size_t)(id - 1u);
        // [gameplay] Only FRESH fuel is enrolled.  Terminal ash and already
        // burning members are skipped; the combustion history of the world is
        // never erased by (re)ignition.
        if (thermal_[ti].consumed || burning_[ti]) continue;
        ids[n++] = id;
        c = vAdd(c, p.position);
    }
    if (n < kPlacedNeeded) return false;
    // NB: contactCache_ / rootCache_ are deliberately NOT cleared: the logs are
    // asleep, so their retained resting-support manifolds are the only contact
    // evidence Jolt gives us until something wakes them.
    // [gameplay] Do NOT zero burnTime_ / thermal_ here.  On a pristine
    // hearth burnTime_ is already 0, so the first ignition is unchanged
    // (bornAt == 0).  After a fire the clock continues: newly laid logs get
    // bornAt = current burnTime_ (their own 600 s horizon) while old ash keeps
    // its terminal record and residual ember heat.
    for (int i = 0; i < n; ++i) EnrollLog(ids[i]);
    fireRef_ = vScale(c, 1.0f / (float)n);
    fireRefValid_ = true;
    phase_ = Phase::Burning;
    flameAcc_ = 0.0;
    flames_.clear();
    fireRoots_.clear();
    fireRootBudgetValid_ = false;     // [fire-wave stability] first frame sets the budget
    fireRootPatchCount_ = 0;
    fireRootCandCount_ = 0;
    last_ = ActionInfo{};
    last_.action = "ignite";
    last_.x = fireRef_.x; last_.y = fireRef_.y; last_.z = fireRef_.z;
    return true;
}

// -----------------------------------------------------------------------------
// [gameplay] R key — reload the RIGHT-HAND RACK, not the world.
//
// The rack holds at most 12 spares and the Jolt world owns exactly 15 fixed
// log bodies (12 rack-origin ids 1..12 + 3 hearth-origin ids 13..15), so an
// indefinite number of reloads is possible only by RECYCLING spent bodies:
//   * a rack-origin log that is fresh and outside the hearth (still on/in the
//     rack or dropped elsewhere) is re-seated at its canonical rack pose;
//   * a consumed rack-origin log (ash / fused ember lump) is revived as a
//     pristine full-size rack spare - coldest ash first, so a warm ember bed is
//     the last thing taken - until the rack is full again or no spent rack log
//     is left.
// Everything else is deliberately untouched:
//   * burning members keep pose, hull, heat, burnClock, bornAt, age and embers;
//   * consumed logs that were not recycled keep their ash body + emberHeat;
//   * fresh logs already lying in the hearth (the player's pile) stay put;
//   * the held log stays in hand, held; the burn clock, phase, Flame/fire-root
//     state, RNG streams, pickup serial and the Jolt step counter are unchanged.
// Only physics is re-seated: revived/re-seated bodies are real dynamic Jolt
// bodies at the canonical default pose and settle by gravity (and whatever ash
// was resting on a recycled lump falls with them - Jolt handles it because
// respawnRackLog() wakes every dynamic log and releases fused lumps).
// -----------------------------------------------------------------------------
RefillReport GameSession::RefillRack() {
    RefillReport rep;
    lastRefill_ = RefillReport{};
    if (!world_ || !world_->valid()) return rep;

    // Pass 1: fresh rack-origin wood.  Logs in the hand / in the hearth are
    // left alone; every other fresh rack-origin log is returned to its
    // canonical rack slot (it was never ignited, so it stays pristine wood).
    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        const size_t ti = (size_t)(id - 1u);
        if (burning_[ti]) { ++rep.keptBurning; continue; }         // live member: keep everything
        if (heldId_ == id) { ++rep.keptHeld; continue; }
        if (thermal_[ti].consumed) continue;                      // ash: handled in pass 2
        const LogPose p = world_->logPose(id);
        if (p.held) { ++rep.keptHeld; continue; }
        if (InHearth(p.position)) { ++rep.keptHearth; continue; }  // player's placed pile stays
        if (!world_->respawnRackLog(id)) continue;
        // A never-ignited log has no thermal state, but clear any residue so a
        // recycled body can never inherit stale contacts / timers.
        thermal_[ti] = SimBody{};
        contactCache_[id].clear();
        rootCache_[id].clear();
        noContactSteps_[id] = 0;
        shapeRevSeen_[ti] = world_->logShapeRevision(id);
        ++rep.reseated;
    }

    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        if (IsRackSpare(id)) ++rep.rackSpares;
    }
    const int missing = std::max(0, 12 - rep.rackSpares);

    // Pass 2: revive spent rack-origin logs, coldest ash first (emberHeat
    // ascending, then id) so the warmest embers stay as the bed if possible.
    std::vector<std::uint32_t> spent;
    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        if (thermal_[(size_t)(id - 1u)].consumed) spent.push_back(id);
    }
    std::stable_sort(spent.begin(), spent.end(), [this](std::uint32_t a, std::uint32_t b) {
        const double ea = thermal_[(size_t)(a - 1u)].emberHeat;
        const double eb = thermal_[(size_t)(b - 1u)].emberHeat;
        if (ea != eb) return ea < eb;
        return a < b;
    });
    int slot = 0;
    for (std::uint32_t id : spent) {
        if (slot >= missing) break;
        if (!world_->respawnRackLog(id)) continue;
        const size_t ti = (size_t)(id - 1u);
        thermal_[ti] = SimBody{};
        burning_[ti] = false;
        contactCache_[id].clear();
        rootCache_[id].clear();
        noContactSteps_[id] = 0;
        shapeRevSeen_[ti] = world_->logShapeRevision(id);
        ++rep.recycled;
        ++rep.rackSpares;
        ++slot;
    }
    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        if (thermal_[(size_t)(id - 1u)].consumed) ++rep.ashLeft;
    }
    // A pick/aim action in progress is unaffected; only the transient hover
    // hint is re-validated lazily by HoverId().
    lastRefill_ = rep;
    last_ = ActionInfo{};
    last_.action = "refill";
    return rep;
}

// -----------------------------------------------------------------------------
// Queries
// -----------------------------------------------------------------------------
int GameSession::PlacedCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (std::uint32_t id : world_->logIds()) {
        if (id < 1 || id > 12) continue;                 // rack spares only
        const LogPose p = world_->logPose(id);
        if (!p.held && p.inWorld && InHearth(p.position)) ++n;
    }
    return n;
}
int GameSession::PlacedSettledCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (std::uint32_t id : world_->logIds()) {
        if (id < 1 || id > 12) continue;
        const LogPose p = world_->logPose(id);
        if (!p.held && p.inWorld && p.sleeping && InHearth(p.position)) ++n;
    }
    return n;
}
// [gameplay] fresh (non-ash, non-burning) rack-origin logs in the firebox
int GameSession::FreshPlacedCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        if (burning_[id - 1u] || thermal_[(size_t)(id - 1u)].consumed) continue;
        const LogPose p = world_->logPose(id);
        if (!p.held && p.inWorld && InHearth(p.position)) ++n;
    }
    return n;
}
int GameSession::FreshPlacedSettledCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (std::uint32_t id = 1u; id <= 12u; ++id) {
        if (burning_[id - 1u] || thermal_[(size_t)(id - 1u)].consumed) continue;
        const LogPose p = world_->logPose(id);
        if (!p.held && p.inWorld && p.sleeping && InHearth(p.position)) ++n;
    }
    return n;
}
int GameSession::HearthOriginCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (std::uint32_t id : world_->logIds()) {
        if (id < 13 || id > 15) continue;
        const LogPose p = world_->logPose(id);
        if (!p.held && p.inWorld) ++n;
    }
    return n;
}
// [burn geometry] "в поленнице N / 12": rack logs still resting at the rack
// (same spatial test suggestPickLog uses).  Shrinking colliders let the pile
// slump, so the old "12 - PlacedCount()" could claim a full rack with an empty
// rack and "в топке 0" while six logs were visibly burning.
int GameSession::RackRemainingCount() const {
    if (!world_ || !world_->valid()) return 0;
    const firelight::world::WorldConfig& cfg = world_->config();
    int n = 0;
    for (std::uint32_t id : world_->logIds()) {
        if (id < 1 || id > 12) continue;
        const LogPose p = world_->logPose(id);
        if (p.held || !p.inWorld) continue;
        if (p.position.x >= cfg.rackCenterX - cfg.rackHalfWidth - 0.02f) ++n;
    }
    return n;
}
// [burn geometry] "в топке N": before ignition = rack logs placed in the
// hearth (strict InHearth); once lit = burning members + terminal ash.
int GameSession::FireboxLogCount() const {
    return std::max(PlacedCount(), BurningCount() + ConsumedCount());
}
int GameSession::AsleepCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (const LogPose& p : world_->allPoses()) if (p.inWorld && p.sleeping) ++n;
    return n;
}
int GameSession::ActiveCount() const {
    if (!world_ || !world_->valid()) return 0;
    int n = 0;
    for (const LogPose& p : world_->allPoses()) if (p.inWorld && !p.sleeping) ++n;
    return n;
}
int GameSession::BurningCount() const {
    int n = 0;
    for (int id = 1; id <= 15; ++id) if (burning_[id - 1]) ++n;
    return n;
}
int GameSession::ConsumedCount() const {
    int n = 0;
    for (int id = 1; id <= 15; ++id) if (thermal_[(size_t)(id - 1)].consumed) ++n;
    return n;
}
int GameSession::EmberCount() const {
    int n = 0;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        if (tb.consumed && tb.emberHeat > 0.05) ++n;
    }
    return n;
}
bool GameSession::IsConsumed(std::uint32_t id) const {
    return id >= 1 && id <= 15 && thermal_[(size_t)(id - 1)].consumed;
}
bool GameSession::IsBurningMember(std::uint32_t id) const {
    return id >= 1 && id <= 15 && burning_[id - 1];
}
float GameSession::EmberHeat() const {
    float m = 0.0f;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        if (tb.consumed) m = std::max(m, (float)tb.emberHeat);
    }
    return m;
}
double GameSession::FuelEndTime() const {
    double end = 0.0;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        // [mass-sized burn] per-log horizon: a lighter log contributes an earlier
        // deadline, a heavier one a later deadline.  The projected end of the
        // fire is the latest of them (refuel adds a new bornAt + duration).
        if (tb.bornAt >= 0.0) end = std::max(end, tb.bornAt + tb.burnDuration);
    }
    return end;
}
float GameSession::MeanHeat() const {
    double s = 0.0; int n = 0;
    for (int id = 1; id <= 15; ++id) if (burning_[id - 1]) { s += thermal_[(size_t)(id - 1)].heat; ++n; }
    return n > 0 ? (float)(s / (double)n) : 0.0f;
}
float GameSession::MeanBurn() const {
    double s = 0.0; int n = 0;
    for (int id = 1; id <= 15; ++id) if (burning_[id - 1]) { s += thermal_[(size_t)(id - 1)].burn; ++n; }
    return n > 0 ? (float)(s / (double)n) : 0.0f;
}
void GameSession::AimAngles(float& yawDeg, float& pitchDeg) const {
    const Vec3 axis = QRotate(aimQuat_, Vec3{ 0.0f, 1.0f, 0.0f });
    yawDeg = std::atan2(axis.x, axis.z) * (180.0f / kPiF);
    pitchDeg = std::asin(std::clamp(axis.y, -1.0f, 1.0f)) * (180.0f / kPiF);
}
bool GameSession::FireAnchor(float& x, float& y, float& z) const {
    if (!fireRefValid_) return false;
    x = fireRef_.x; y = fireRef_.y; z = fireRef_.z;
    return true;
}

// -----------------------------------------------------------------------------
// Thermal model: REAL 3D Jolt contacts of the burning hearth logs
// -----------------------------------------------------------------------------
// -----------------------------------------------------------------------------
// Contact cache: merge the Jolt listener contacts of this step per log.
// -----------------------------------------------------------------------------
void GameSession::RefreshContactCache() {
    if (!world_ || !world_->valid()) return;
    struct Raw { float x, y, z, w; std::uint32_t other; };
    std::vector<std::vector<Raw>> raw(16);
    auto addRaw = [&](std::uint32_t id, const Vec3& p, double w, std::uint32_t other) {
        if (id < 1 || id > 15) return;
        raw[id].push_back({ p.x, p.y, p.z, (float)w, other });
    };
    // [burn] The cache stores the same GEOMETRIC contact weights as stage6.
    // The cache is intentionally kept for sleeping logs (Jolt only reports
    // contacts for active bodies): those retained resting-support contacts are
    // what lets an untouched pile keep its heat after ignition / refuel.
    for (const Contact& c : world_->contacts()) {
        if ((double)c.penetration < tp_.contactPenMin) continue;
        const bool aLog = c.bodyA >= 1 && c.bodyA <= 15;
        const bool bLog = c.bodyB >= 1 && c.bodyB <= 15;
        if (aLog && bLog) {
            addRaw(c.bodyA, c.point, tp_.woodContact, c.bodyB);
            addRaw(c.bodyB, c.point, tp_.woodContact, c.bodyA);
        } else if (aLog != bLog) {
            const std::uint32_t logId = aLog ? c.bodyA : c.bodyB;
            const std::uint32_t sid = aLog ? c.bodyB : c.bodyA;
            const double w = (sid == 1001 || sid == 1005) ? tp_.floorContact : tp_.wallContact;
            addRaw(logId, c.point, w, sid);
        }
    }
    // Merge raw listener contacts into patches: weighted centroid within
    // `radius`, strongest first, capped at `cap`.  Two views are produced:
    //   * contactCache_ : the thermal view, exactly as before (2 cm merge, top 3);
    //   * rootCache_    : [contact fire] the fuller support manifold used
    //                     only to place flame tongues (1.2 cm merge, up to 8).
    // Keeping them separate means the thermal / burn timing is untouched.
    auto mergePatches = [](const std::vector<Raw>& rv, float radius, size_t cap) {
        std::vector<CachedContact> cl;
        for (const Raw& r : rv) {
            bool merged = false;
            for (CachedContact& m : cl) {
                const float dx = m.x - r.x, dy = m.y - r.y, dz = m.z - r.z;
                if (std::sqrt(dx * dx + dy * dy + dz * dz) < radius) {
                    const float ww = m.w + r.w;
                    m.x = (m.x * m.w + r.x * r.w) / ww;
                    m.y = (m.y * m.w + r.y * r.w) / ww;
                    m.z = (m.z * m.w + r.z * r.w) / ww;
                    m.w = ww; m.other = (r.w > m.w - r.w) ? r.other : m.other;
                    merged = true; break;
                }
            }
            if (!merged) cl.push_back({ r.x, r.y, r.z, r.w, r.other });
        }
        std::sort(cl.begin(), cl.end(), [](const CachedContact& a, const CachedContact& b) { return a.w > b.w; });
        if (cl.size() > cap) cl.resize(cap);
        return cl;
    };
    for (int id = 1; id <= 15; ++id) {
        std::vector<CachedContact> cl = mergePatches(raw[(size_t)id], 0.02f, 3);
        std::vector<CachedContact> clAll = mergePatches(raw[(size_t)id], 0.012f, 8);
        const LogPose pose = world_->logPose((std::uint32_t)id);
        if (!pose.inWorld || pose.held) { contactCache_[id].clear(); rootCache_[id].clear(); noContactSteps_[id] = 0; continue; }
        if (!cl.empty()) {
            contactCache_[id] = cl;      // fresh listener contacts (active body)
            rootCache_[id] = clAll;      // [contact fire] richer root sites
            noContactSteps_[id] = 0;
        } else if (!pose.sleeping) {
            // Jolt calls the contact listener only for ACTIVE bodies; a sleeping
            // log keeps its last support contacts.  An active log that reports
            // no contacts (in flight / rolling free) loses them after a 0.25 s
            // grace period so a single contact-free micro-step before sleep
            // cannot leave a resting log without its heat source.
            if (noContactSteps_[id] < 15) ++noContactSteps_[id];
            else { contactCache_[id].clear(); rootCache_[id].clear(); }
        }
    }
}

std::vector<GameSession::LogContactSource> GameSession::LogContactSources(std::uint32_t id) const
{
    std::vector<LogContactSource> out;
    if (id < 1 || id > 15) return out;
    for (const CachedContact& c : contactCache_[id]) out.push_back({ c.x, c.y, c.z, c.w, c.other });
    return out;
}

// [burn] Called only while Burning, with dt already on the combustion
// clock (physics fixed dt * FIRELIGHT_BURN_SCALE).
void GameSession::UpdateThermal(double dt) {
    if (!(dt > 0.0)) return;
    for (int id = 1; id <= 15; ++id) {
        SimBody& tb = thermal_[(size_t)(id - 1)];
        if (!burning_[id - 1] || tb.consumed) {
            // Never-ignited logs and terminal ash have no live heat.  (Their burn
            // progress is preserved: 0 for cold wood, 1.0 for consumed ash.)
            tb.heat = 0.0; tb.total = 0.0; tb.nsrc = 0;
            for (ContactSource& s : tb.src) s = ContactSource{};
            continue;
        }
        const std::vector<CachedContact>& cl = contactCache_[(size_t)id];
        // [burn] UpdateThermal only runs while Burning, so every log here is
        // already an ignited member: heat comes from the geometric weights of its
        // REAL contacts (wood-wood 1.0 per patch, hearth/room floor 0.60, walls 0.12),
        // exactly as in stage6.  A burning log resting on consumed ash therefore
        // keeps burning on that support even after the ash's ember glow has cooled;
        // it is NOT dependent on the emberHeat visual decay.  Airborne / contact-free
        // logs lose their target and their clock pauses.  (Rekindling from BurnedOut
        // is gated separately by EmbersWarm() in TryRekindle before any heat runs.)
        double tot = 0.0;
        for (const CachedContact& r : cl) tot += r.w;
        const int keep = std::min((int)cl.size(), 3);
        tb.nsrc = keep;
        tb.total = tot;
        for (int k = 0; k < keep; ++k)
            tb.src[k] = { cl[(size_t)k].x, cl[(size_t)k].y, cl[(size_t)k].z, cl[(size_t)k].w,
                          cl[(size_t)k].other, 0.0f };
        // Contact heat (real Jolt contacts only; cached support contacts while asleep).
        const double target = 1.0 - std::exp(-tp_.heatRate * tot);
        const double tau = (target > tb.heat) ? tp_.heatUpTau : tp_.heatDownTau;
        tb.heat += (target - tb.heat) * (1.0 - std::exp(-dt / tau));
        if (tb.heat < 0.0) tb.heat = 0.0;
        tb.age += dt;
        // The heat gate is unchanged from stage6: no contact -> heat decays ->
        // gate falls -> the combustion clock pauses (smoldering hold, no
        // extinction and no progress).  No timer can force completion.
        if (tb.heat > 0.08) {
            double gate = std::clamp((tb.heat - 0.08) / 0.42, 0.0, 1.0);
            gate = gate * gate * (3.0 - 2.0 * gate);
            tb.burnClock += dt * gate;
        }
        // [mass-sized burn] Normalized to THIS log's own full-burn duration.  All
        // downstream consumers of burn (staged collider rebuild, burn material
        // stage, char shader, fuse-at-rest gate via the final stage) therefore
        // see each log's individual progress: same-size simultaneous logs no
        // longer reach stage k on the same step.
        if (tb.burnClock >= tb.burnDuration) {
            ConsumeLog((std::uint32_t)id);        // sets emberHeat from the last live heat, burn = 1.0
        } else {
            tb.burn = BurnCurve(tb.burnClock / tb.burnDuration);
        }
    }
    // [char] The thermal loop above only changes heat / burn / clock.
    // Hotness of each cached contact is then derived from the settled state and
    // forwarded to the renderer (gBodyContactHeat) so the char-spread shader
    // starts charring where the Jolt contacts actually burn.  Pure function of
    // the state: it consumes no RNG and does not feed back into physics.
    UpdateContactHeat();
}

// [char] Per-contact thermal hotness: the same formula the contact-rooted
// flame tongues use in UpdateFireRoots (wood-wood: sqrt(fire_a * fire_b);
// ember-bed / floor / consumed-ash partner: fire_a * (0.35 + 0.65 * floorHeat)).
// Cold walls, rack boards and unknown partners stay at 0.  Contact weights and
// the contact cache itself are untouched, so the thermal model, the per-log
// mass-sized clocks, refuel and rekindle keep their stage9 stepping behaviour.
void GameSession::UpdateContactHeat() {
    float fireOf[16] = {};
    float activeBed = 0.0f;
    float emberMax = 0.0f;
    int nBurn = 0;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        if (tb.consumed) { emberMax = std::max(emberMax, (float)tb.emberHeat); continue; }
        if (!burning_[id - 1]) continue;
        const float fade = FlameFade(tb.burn);
        fireOf[id] = Smooth(0.0f, 0.9f, (float)tb.burnClock) * (0.25f + 0.75f * (float)tb.heat) * fade;
        activeBed += (float)(FlameGrow(tb.burnClock) * (0.35 + 0.65 * tb.heat));
        ++nBurn;
    }
    float floorHeat = 0.0f;
    if (nBurn > 0) {
        activeBed /= (float)nBurn;
        floorHeat = Smooth(0.06f, 0.42f, std::max(activeBed, emberMax));   // ember bed heat
    }
    for (int id = 1; id <= 15; ++id) {
        SimBody& tb = thermal_[(size_t)(id - 1)];
        for (ContactSource& s : tb.src) s.hot = 0.0f;
        if (!burning_[id - 1] || tb.consumed) continue;
        for (int k = 0; k < tb.nsrc && k < 3; ++k) {
            ContactSource& s = tb.src[k];
            const std::uint32_t other = s.other;
            float hot = 0.0f;
            if (other >= 1u && other <= 15u && other != (std::uint32_t)id) {
                if (burning_[other - 1]) hot = std::sqrt(fireOf[id] * fireOf[other]);
                else if (thermal_[(size_t)(other - 1)].consumed) hot = fireOf[id] * (0.35f + 0.65f * floorHeat);
            } else if (other == 1001u || other == 1005u) {
                hot = fireOf[id] * (0.35f + 0.65f * floorHeat);
            }
            s.hot = std::clamp(hot, 0.0f, 1.0f);
        }
    }
}

// [burn] Ember bed: after consumption the Jolt body stays where it is
// (ash skeleton); its residual heat decays on the combustion clock.  Runs in
// Burning (while later logs still burn) and BurnedOut (rekindle window).
void GameSession::UpdateEmbers(double dt) {
    if (!(dt > 0.0)) return;
    for (int id = 1; id <= 15; ++id) {
        SimBody& tb = thermal_[(size_t)(id - 1)];
        if (!tb.consumed) continue;
        tb.ashAge += dt;
        if (tb.emberHeat > 0.0) {
            tb.emberHeat *= std::exp(-dt / kEmberTau);
            if (tb.emberHeat < 1.0e-4) tb.emberHeat = 0.0;
        }
    }
}

// -----------------------------------------------------------------------------
// [contact fire] Contact-rooted flame tongues.
//
// Every tongue foot is a REAL contact point from the Jolt listener cache:
//   * wood-wood: both logs burning; hot = sqrt(fire_a * fire_b);
//   * wood-floor (static collider 1001 or 1005): the log is burning and the
//     ember bed is warm; hot = fire_a * (0.35 + 0.65 * floorHeat).
// The old visible fire was the final-v13 12-tongue volume translated to the
// pile centroid; these tongues instead start on the contact seam itself and
// rise from it.  Style (phase/speed/lean/sway) and size are deterministic
// position hashes.  A wood-wood contact patch carries 1..3 tongues whose feet
// lie within the 2 cm patch merge radius of the same contact point (main foot
// = the exact Jolt contact point, satellites offset by 8..20 mm inside the
// same patch).
// -----------------------------------------------------------------------------
namespace {
uint32_t rootHash(float x, float y, float z) {
    uint32_t h = 2166136261u;
    auto mix = [&h](float v) {
        uint32_t u = (uint32_t)(int32_t)std::lround(v * 1000.0f);
        u ^= u >> 16; u *= 0x7feb352du; u ^= u >> 15; u *= 0x846ca68bu; u ^= u >> 16;
        h = (h ^ u) * 16777619u; h ^= h >> 13;
    };
    mix(x); mix(y); mix(z);
    return h;
}
float hash01(uint32_t& s) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return (float)(s >> 8) / 16777216.0f; }
} // namespace

void GameSession::UpdateFireRoots() {
    fireRoots_.clear();
    if (phase_ != Phase::Burning || !world_ || !world_->valid()) return;

    // [burn] Flame production is decoupled from the slow normalized burn:
    //   fireOf   : active flame strength (established in <1 s of hot time, fades
    //              over the last ~18 % of burn).  Consumed logs are NOT members
    //              (burning_[] is false) and never contribute here.
    //   growOf   : tongue growth signal matching the old stage6 burn trajectory
    //              in the first ~15 s, so early flames keep their accepted size.
    //   floorHeat: ember-bed heat = mean active growth OR residual ember heat of
    //              consumed logs (so a refueled log on ash still has hot seams).
    float fireOf[16] = {};
    float growOf[16] = {};
    float activeBed = 0.0f;
    float emberMax = 0.0f;
    int nBurn = 0;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        if (tb.consumed) { emberMax = std::max(emberMax, (float)tb.emberHeat); continue; }
        if (!burning_[id - 1]) continue;
        const float fade = FlameFade(tb.burn);
        fireOf[id] = Smooth(0.0f, 0.9f, (float)tb.burnClock) * (0.25f + 0.75f * (float)tb.heat) * fade;
        growOf[id] = (float)FlameGrow(tb.burnClock) * fade;
        activeBed += (float)(FlameGrow(tb.burnClock) * (0.35 + 0.65 * tb.heat));
        ++nBurn;
    }
    if (nBurn == 0) return;
    activeBed /= (float)nBurn;
    const float floorHeat = Smooth(0.06f, 0.42f, std::max(activeBed, emberMax));   // ember bed heat

    // [burn geometry] Every cc below is a real Jolt contact on the burn-scaled
    // hull, which is the same surface the vertex shader draws.  The flame foot
    // is the contact point itself (no presentation-only remapping).

    struct Cand { float x, y, z, hot, grow; uint32_t a, b; int kind; float score; };
    std::vector<Cand> cand;
    cand.reserve(48);
    for (int id = 1; id <= 15; ++id) {
        if (!burning_[id - 1]) continue;
        for (const CachedContact& cc : rootCache_[id]) {
            const uint32_t other = cc.other;
            if (other >= 1 && other <= 15) {
                if (other == (uint32_t)id) continue;
                if (burning_[other - 1]) {
                    // wood-wood: both logs are active burning members
                    const float hot = std::sqrt(fireOf[id] * fireOf[other]);
                    if (hot >= 0.02f) {
                        const float grow = 0.5f * (growOf[id] + growOf[other]);
                        cand.push_back({ cc.x, cc.y, cc.z, hot, grow, (uint32_t)id, other, 0, hot });
                    } else if (fireOf[id] >= 0.02f) {
                        // [burn] The partner is still a member but has already
            // died down to its last embers (final seconds of its own burn life).
                        // A fresh, healthy log touching it must keep its seam fire: treat
                        // that contact like an ember-bed seam (kind 1) instead of
                        // dropping it until the partner is formally consumed.
                        const float hotBed = fireOf[id] * (0.35f + 0.65f * floorHeat);
                        if (hotBed >= 0.02f) {
                            cand.push_back({ cc.x, cc.y, cc.z, hotBed, growOf[id], (uint32_t)id, other, 1, hotBed * 0.70f });
                        }
                    }
                } else if (thermal_[(size_t)(other - 1)].consumed) {
                    // wood-ember: the other log is terminal ash; its ember-bed
                    // heat feeds a flame tongue at the seam (kind 1 = bed seam).
                    // The consumed log itself is never a candidate source: this
                    // branch runs only from the ACTIVE log's own contact cache.
                    const float hot = fireOf[id] * (0.35f + 0.65f * floorHeat);
                    if (hot < 0.02f) continue;
                    cand.push_back({ cc.x, cc.y, cc.z, hot, growOf[id], (std::uint32_t)id, other, 1, hot * 0.70f });
                }
            } else if (other == 1001u || other == 1005u) {
                const float hot = fireOf[id] * (0.35f + 0.65f * floorHeat);
                if (hot < 0.02f) continue;
                cand.push_back({ cc.x, cc.y, cc.z, hot, growOf[id], (uint32_t)id, other, 1, hot * 0.70f });
            }
        }
    }
    // strongest contacts first (deterministic stable sort), then drop duplicates:
    // both logs of a wood-wood pair carry the same contact point in their cache.
    std::stable_sort(cand.begin(), cand.end(), [](const Cand& a, const Cand& b) { return a.score > b.score; });
    std::vector<Cand> uniq;
    uniq.reserve(cand.size());
    for (const Cand& c : cand) {
        bool dup = false;
        for (const Cand& u : uniq) {
            const float dx = c.x - u.x, dy = c.y - u.y, dz = c.z - u.z;
            if (dx * dx + dy * dy + dz * dz < 0.010f * 0.010f) { dup = true; break; }
        }
        if (!dup) uniq.push_back(c);
    }
    fireRootPatchCount_ = (int)uniq.size();
    fireRootCandCount_ = (int)cand.size();
    // Build one tongue for a contact patch.  s = 0 is the main tongue whose foot
    // is the exact Jolt contact point; s > 0 is a satellite tongue whose foot is
    // offset 8..20 mm (still inside the 2 cm contact patch) to give the seam a
    // small cluster of varied flamelets instead of one symmetric teardrop.
    auto makeRoot = [&floorHeat](const Cand& c, int s) {
        FireRoot r;
        uint32_t hs = rootHash(c.x, c.y, c.z);
        const float r1 = hash01(hs), r2 = hash01(hs);
        const bool floor = c.kind == 1;
        float ox = 0.0f, oz = 0.0f;
        if (s > 0) {
            const float ang = (float)s * 2.399963f + r1 * 6.2831853f;
            const float rad = 0.008f + 0.012f * r2;
            ox = std::cos(ang) * rad;
            oz = std::sin(ang) * rad * 0.8f;
        }
        r.x = c.x + ox; r.y = c.y; r.z = c.z + oz;
        r.a = c.a; r.b = c.b; r.kind = floor ? 1.0f : 0.0f; r.main = (s == 0);
        r.hot = c.hot * (s == 0 ? 1.0f : 0.82f);
        r.seed = (float)(1u + (hs % 997u)) + (float)s * 31.0f;
        uint32_t ss = hs ^ (0x9E3779B9u * (uint32_t)(s + 1));
        const float u0 = hash01(ss), u1 = hash01(ss), u2 = hash01(ss), u3 = hash01(ss);
        const float u4 = hash01(ss), u5 = hash01(ss), u6 = hash01(ss);
        if (!floor) {
            // [contact fire] growth with the fire: at ignition small licking
            // tongues; by bt 5-7 they are longer/wider and their crown fuses.
            // [burn] c.grow is the fast flame-growth signal (hot seconds),
            // not the slow normalized burn progress (whose clock is mass-sized).
            r.H = (0.185f + 0.115f * u0) * (0.40f + 0.50f * c.hot + 1.05f * c.grow);
            r.W = (0.040f + 0.024f * u1) * (0.78f + 0.30f * c.hot);
        } else {
            r.H = (0.060f + 0.060f * u0) * (0.55f + 0.45f * c.hot) * (0.70f + 0.45f * floorHeat);
            r.W = (0.024f + 0.018f * u1) * (0.78f + 0.30f * c.hot);
        }
        if (s > 0) { r.H *= 0.62f + 0.22f * u4; r.W *= 0.70f + 0.20f * u5; }
        // [fire] Smaller visible fire inside the enlarged volumetric bounds.
        // The contact foot (r.x/r.y/r.z) and the zero-at-the-foot sway/lean stay
        // anchored to the same real Jolt contact; only the tongue's height, width
        // and lateral reach above the seam are reduced.  Growth with burn/hot is
        // preserved (these are pure scale factors on the existing formula).
        r.H *= 0.78f;          // tongue height (m): shorter flames
        r.W *= 0.86f;          // half-width (m): narrower flames
        r.leanX *= 0.86f; r.leanZ *= 0.86f; r.swayAmp *= 0.86f;   // keep lean/sway proportional
        r.phase = u2 * 6.2831853f;
        r.speed = 0.82f + 0.60f * u3;
        r.leanX = (u4 * 2.0f - 1.0f) * 0.050f * (floor ? 0.5f : 1.0f);
        r.leanZ = (u5 * 2.0f - 1.0f) * 0.030f * (floor ? 0.5f : 1.0f);
        r.swayAmp = 0.030f + 0.014f * u6;
        r.intensity = std::clamp(c.hot * (0.80f + 0.25f * c.grow) * (s == 0 ? 1.0f : 0.85f), 0.04f, 1.0f);
        return r;
    };
    // Pass 1: exactly one main tongue per real contact patch (diversity first).
    for (const Cand& c : uniq) {
        if ((int)fireRoots_.size() >= kFinalMaxFireRoots) break;
        fireRoots_.push_back(makeRoot(c, 0));
    }
    // Pass 2: satellite tongues inside the same patches while budget remains.
    // Front-most patches (largest z, i.e. facing the camera) are served first
    // so the visible seam clusters get their extra varied flamelets; the feet
    // still lie inside the real contact patch (offset 8..20 mm from the point).
    std::vector<Cand> front = uniq;
    std::stable_sort(front.begin(), front.end(), [](const Cand& a, const Cand& b) { return a.z > b.z; });
    for (int s = 1; s <= 2; ++s) {
        for (const Cand& c : front) {
            if ((int)fireRoots_.size() >= kFinalMaxFireRoots) break;
            if (c.kind == 1) continue;                 // floor seams: one tongue per contact
            uint32_t hs0 = rootHash(c.x, c.y, c.z);
            const float r0 = hash01(hs0);
            const int nSub = (r0 < 0.30f) ? 1 : (r0 < 0.78f ? 2 : 3);
            if (s >= nSub) continue;
            fireRoots_.push_back(makeRoot(c, s));
        }
        if ((int)fireRoots_.size() >= kFinalMaxFireRoots) break;
    }

    // [fire-wave stability] Bound the total flame-root emission so a wave's
    // contact-cache regeneration cannot multiply the fire.  rawEmission is the
    // sum over exactly the real roots just built (height * intensity); the
    // budget may rise by at most kFireRootRiseAbsPerSec (ignition only) +
    // kFireRootRiseRelPerSec * budget per combustion second and falls
    // immediately to the raw value whenever the fire really loses emission.
    // Intensities (not heights, positions, seeds or counts) are scaled, so
    // every tongue stays anchored to its real Jolt contact and the normal
    // heat/fire curves still drive the long-term brightness.  At the default
    // burn scale the budget moves slowly enough that a contact refresh cannot
    // flash; at a test-accelerated burn scale the same rule applies per
    // combustion second, matching the accelerated fire.
    constexpr double kFireRootRiseAbsPerSec = 4.0;    // emission units / combustion s, first 6 s only
    constexpr double kFireRootRiseSeedSeconds = 6.0;  // natural ignition ramp window after ignite/rekindle
    constexpr double kFireRootRiseRelPerSec = 0.06;   // +6 % of the current budget / combustion s
    double rawEmission = 0.0;
    for (const FireRoot& r : fireRoots_) rawEmission += (double)r.H * (double)r.intensity;
    const double cdt = world_->config().fixedDt * burnScale_;
    if (!fireRootBudgetValid_) {
        fireRootEmissionBudget_ = rawEmission;
        fireRootBudgetValid_ = true;
        fireRootBudgetBirthTime_ = burnTime_;
    } else if (rawEmission <= fireRootEmissionBudget_) {
        fireRootEmissionBudget_ = rawEmission;                    // real drop / fade: immediate
    } else {
        const bool seedPhase = (burnTime_ - fireRootBudgetBirthTime_) < kFireRootRiseSeedSeconds;
        const double absRise = seedPhase ? kFireRootRiseAbsPerSec : 0.0;
        const double maxRise = (absRise + kFireRootRiseRelPerSec * fireRootEmissionBudget_) * cdt;
        fireRootEmissionBudget_ = std::min(rawEmission, fireRootEmissionBudget_ + maxRise);
    }
    if (rawEmission > 1.0e-12 && fireRootEmissionBudget_ < rawEmission) {
        const float gain = (float)(fireRootEmissionBudget_ / rawEmission);
        for (FireRoot& r : fireRoots_) r.intensity *= gain;
    }
}

// -----------------------------------------------------------------------------
// Flame particles: roots at the REAL Jolt contacts / hot log tops
// -----------------------------------------------------------------------------
void GameSession::UpdateFlames(float dt) {
    const float time = (float)world_->timeSeconds();
    {
        std::vector<Flame> alive;
        alive.reserve(flames_.size());
        for (Flame f : flames_) {
            f.age += dt;
            if (f.age >= f.life) continue;
            f.vy += 0.10f * dt;
            const float sway = std::sin(time * 7.3f + f.seed * 17.3f + f.age * 8.0f) * 0.030f
                             + std::sin(time * 13.1f + f.seed * 5.1f) * 0.015f;
            f.x += (f.vx + sway) * dt;
            f.y += f.vy * dt;
            f.z += f.vz * dt;
            alive.push_back(f);
        }
        flames_.swap(alive);
    }
    if (phase_ != Phase::Burning) return;

    float fireOf[16] = {};
    float fireSum = 0.0f;
    for (int id = 1; id <= 15; ++id) {
        if (!burning_[id - 1]) continue;
        const SimBody& tb = thermal_[(size_t)(id - 1)];
        // [burn] Same active-flame signal as UpdateFireRoots: fast
        // establishment, slow normalized burn (per-log mass-sized horizon),
        // fade over the last ~18 %.
        fireOf[id] = Smooth(0.0f, 0.9f, (float)tb.burnClock) * (0.25f + 0.75f * (float)tb.heat) * FlameFade(tb.burn);
        fireSum += fireOf[id];
    }
    if (fireSum <= 1.0e-4f) return;

    struct Candidate { float x, y, z, w, hot; };
    std::vector<Candidate> cand;
    cand.reserve(64);
    // [burn geometry] Contact points below are on the burn-scaled hull = the
    // rendered remaining log; no separate visual mapping exists any more.

    // 1) real wood-wood contacts of burning hearth logs (Jolt contact points,
    //    kept from the last active step while the pile is asleep)
    for (int id = 1; id <= 15; ++id) {
        if (!burning_[id - 1]) continue;
        for (const CachedContact& cc : contactCache_[id]) {
            if (cc.other < 1 || cc.other > 15 || cc.other == (std::uint32_t)id) continue;
            if (id > (int)cc.other) continue;              // one candidate per pair
            if (!burning_[cc.other - 1]) continue;
            const float hot = std::sqrt(fireOf[id] * fireOf[cc.other]);
            if (hot < 0.005f) continue;
            cand.push_back({ cc.x, cc.y + 0.004f, cc.z, 0.65f + 3.8f * hot, hot });
        }
    }
    // 2) hot top surfaces of burning logs (3D: axis + world-up radial)
    for (int id = 1; id <= 15; ++id) {
        if (!burning_[id - 1]) continue;
        const float hot = fireOf[id];
        if (hot < 0.01f) continue;
        const LogPose p = world_->logPose((std::uint32_t)id);
        Vec3 axis = QRotate(p.orientation, Vec3{ 0.0f, 1.0f, 0.0f });
        Vec3 radial{ -axis.x * axis.y, 1.0f - axis.y * axis.y, -axis.z * axis.y };
        float rl = std::sqrt(radial.x * radial.x + radial.y * radial.y + radial.z * radial.z);
        if (rl < 0.15f) { radial = Vec3{ 0.0f, 1.0f, 0.0f }; rl = 1.0f; }
        radial = vScale(radial, 1.0f / rl);
        // [burn geometry] effective (shrunk) half length and radius: the pose
        // carries the deformation applied to the Jolt hull and the visible mesh.
        const float hs = p.halfLength * p.axialScale;
        const float effRadius = p.buttRadius * p.radialScale;
        const float offs[3] = { -0.55f, 0.0f, 0.55f };
        for (int s = 0; s < 3; ++s) {
            const float along = offs[s] * hs;
            Vec3 q = vAdd(p.position, vAdd(vScale(axis, along), vScale(radial, effRadius * 0.82f)));
            cand.push_back({ q.x, q.y, q.z, (s == 1 ? 0.80f : 0.45f) * (0.20f + 1.50f * hot), hot });
        }
    }
    if (cand.empty()) return;
    double totalW = 0.0;
    for (const Candidate& c : cand) totalW += c.w;
    if (!(totalW > 0.0)) return;

    flameAcc_ += dt * 15.0 * (double)fireSum;
    while (flameAcc_ >= 1.0) {
        flameAcc_ -= 1.0;
        if ((int)flames_.size() >= kFinalMaxFlames) { flameAcc_ = 0.0; break; }
        double pick = rng_.u() * totalW;
        const Candidate* c = &cand.back();
        for (const Candidate& cc : cand) { if ((pick -= cc.w) <= 0.0) { c = &cc; break; } }
        const float r1 = (float)rng_.u(), r2 = (float)rng_.u(), r3 = (float)rng_.u(), r4 = (float)rng_.u();
        Flame f;
        f.x = c->x + (r1 - 0.5f) * 0.045f;
        f.y = c->y + (r2 - 0.5f) * 0.020f;
        f.z = c->z + (r3 - 0.5f) * 0.030f;
        f.seed = (float)(rng_.next() & 255u) + 1.0f;
        f.hot = c->hot;
        if (r4 < 0.060f) {
            f.vx = (r1 - 0.5f) * 0.16f; f.vz = (r3 - 0.5f) * 0.07f; f.vy = 0.18f + 0.22f * r2;
            f.life = 0.7f + 0.9f * r1;
            f.halfWidth = 0.0045f + 0.0030f * r2;
            f.height = 0.008f + 0.010f * r1;
        } else {
            f.vx = (r1 - 0.5f) * 0.09f; f.vz = (r3 - 0.5f) * 0.06f; f.vy = 0.055f + 0.17f * r2 + 0.07f * c->hot;
            f.life = 0.36f + 0.46f * r3;
            f.halfWidth = 0.022f + 0.026f * r2 + 0.016f * c->hot;
            f.height = 0.048f + 0.052f * r1 + 0.036f * c->hot;
        }
        flames_.push_back(f);
    }
}

// -----------------------------------------------------------------------------
// Contact masks for the PBR burn shader.  The thermal source is a REAL 3D
// Jolt contact point; it is mapped into the render mesh's raw-local frame.
// [splitwood] Each body has its own variant and scale:
//   mesh raw = (local.y/kx, -local.x/kr, local.z/kr)
// with kx = totalLength / variant.length_m, kr = buttRadius / variant.r0_m.
// The shader evaluates the heat kernel in physical metres on the split wedge.
// The old round-cylinder mapping is retained only as a fallback:
//   physics local = R(q^-1) (p - pos)       [axes: y along log, x/z radial]
//   raw mesh x = local.y / sx + MESH_CENTRE_X
//   raw mesh y = -local.x / sr , z = local.z / sr
// clamped onto the visible bark surface (radius <= 0.078 raw mesh units).
// -----------------------------------------------------------------------------
void GameSession::BuildContacts(std::uint32_t id, DirectX::XMFLOAT4* out) const {
    for (int k = 0; k < kFinalContactsPerBody; ++k) out[k] = DirectX::XMFLOAT4{ 0, 0, 0, 0 };
    if (id < 1 || id > 15) return;
    const SimBody& tb = thermal_[(size_t)(id - 1)];
    if (tb.nsrc <= 0) return;
    const LogPose p = world_->logPose(id);
    const Quat qi = qConj(p.orientation);
    const int mvIndex = p.meshVariant;
    const bool split = mvIndex >= 0 && mvIndex < 4;
    // [burn geometry] The visible/contacted mesh is scaled by the applied burn
    // deformation (same factors as the Jolt hull).  Map real contacts with the
    // effective dimensions so the scorch kernel lands on the shrunken surface.
    const float effHalfLen = p.halfLength * p.axialScale;
    const float effButtRadius = p.buttRadius * p.radialScale;
    const float sx = (2.0f * effHalfLen) / (2.0f * kMeshHalfLen);
    const float sr = effButtRadius / kMeshScaleR;
    float splitKx = sx, splitKr = sr;
    if (split) {
        const auto& mv = firelight::world::splitwood_assets::kVariants[mvIndex];
        splitKx = (2.0f * effHalfLen) / mv.length_m;
        splitKr = effButtRadius / mv.r0_m;
    }
    int kk = 0;
    for (int k = 0; k < tb.nsrc && kk < kFinalContactsPerBody; ++k) {
        const ContactSource& s = tb.src[k];
        if (!(s.w > 0.0f)) continue;
        const Vec3 d{ s.x - p.position.x, s.y - p.position.y, s.z - p.position.z };
        const Vec3 l = QRotate(qi, d);
        float mx, my, mz;
        if (split) {
            // Exact inverse of the renderer's split scale/rotation.  Do not clamp
            // to the round cylinder: the real contact can be on bark, a cleaved
            // face or an endgrain cap of the asymmetric mesh.
            mx = l.y / splitKx;
            my = -l.x / splitKr;
            mz = l.z / splitKr;
        } else {
            mx = l.y / sx + kMeshCentreX;
            my = -l.x / sr; mz = l.z / sr;
            mx = std::clamp(mx, -0.21f, 0.235f);
            float rr = std::sqrt(my * my + mz * mz);
            if (rr < 0.020f) { my = 0.0f; mz = 0.060f; rr = 0.060f; }
            if (rr > 0.078f) { my *= 0.078f / rr; mz *= 0.078f / rr; }
        }
        out[kk++] = { mx, my, mz, std::clamp(s.w, 0.25f, 1.0f) };
    }
}

// -----------------------------------------------------------------------------
// Frame packing for the D3D11 renderer
// -----------------------------------------------------------------------------
void GameSession::BuildRenderState(GameRenderState& rs) const {
    const float exposure = rs.exposure, ember = rs.ember, relief = rs.relief;
    rs = GameRenderState{};
    rs.exposure = exposure; rs.ember = ember; rs.relief = relief;
    if (!world_ || !world_->valid()) return;
    rs.time = (float)world_->timeSeconds();
    rs.seed = seed_;
    // [polish] the burning hearth gets the close hero framing; all
    // interactive picking / aiming / throwing states keep the wide framing.
    // [burn] While a log is held during Burning / BurnedOut the session
    // switches back to the wide framing so the player can aim a refuel throw at
    // the hearth (the rack is fully visible there too).
    rs.viewMode = ((phase_ == Phase::Burning || phase_ == Phase::BurnedOut) && !IsHolding()) ? 1 : 0;
    // [burn] CPU-only combustion summary for renderers / tools.
    rs.burnClockSeconds = (float)burnTime_;
    rs.fuelEndClockSeconds = (float)FuelEndTime();
    rs.emberHeat = EmberHeat();
    rs.burningCount = BurningCount();
    rs.consumedCount = ConsumedCount();
    rs.emberCount = EmberCount();

    const std::vector<std::uint32_t>& ids = world_->logIds();
    const int nb = std::min((int)ids.size(), kFinalMaxBodies);
    rs.bodyCount = nb;
    const bool burningPhase = (phase_ == Phase::Burning || phase_ == Phase::BurnedOut);
    for (int i = 0; i < nb; ++i) {
        const std::uint32_t id = ids[(size_t)i];
        const LogPose p = world_->logPose(id);
        const int ti = (int)id - 1;
        const SimBody& tb = thermal_[(size_t)std::clamp(ti, 0, 14)];
        const bool inFire = burningPhase && ti >= 0 && ti < 15;
        const bool active = inFire && burning_[ti] && !tb.consumed;   // live burning member
        const bool ash = inFire && tb.consumed;                       // terminal embers/ash
        float heat = 0.0f, burn = 0.0f, glow = 0.0f, fire = 0.0f, emberHeat = 0.0f, age = 0.0f;
        if (active) {
            // Active burning member: contact heat drives glow; the flame signal
            // is decoupled from the slow normalized burn (fast start, fade at end).
            heat = (float)tb.heat;
            burn = (float)tb.burn;
            glow = 0.55f + 0.80f * heat;
            fire = Smooth(0.0f, 0.9f, (float)tb.burnClock) * FlameFade(tb.burn);
            age = (float)tb.age;
        } else if (ash) {
            // Consumed log: burn = 1.0 for the ash/char conversion in the render
            // state, but heat/fire are ZERO so it can never act as a live source
            // for flames, top-surface lights or mean heat again.  Residual ember
            // glow is exposed separately (glow, emberHeat, bodyFuel.w).
            burn = 1.0f;
            emberHeat = (float)tb.emberHeat;
            glow = 0.55f + 0.10f * emberHeat;
            age = (float)tb.age;
        }
        rs.bodyPose[i] = { p.position.x, p.position.y, p.position.z, p.held ? 1.0f : 0.0f };
        // [burn geometry] bodyDims.x/y carry the EFFECTIVE (burn-deformed)
        // radius and length that the Jolt hull was rebuilt with.  VSMain uses
        // exactly these values through splitMeshScale(), so the drawn mesh and
        // the collider are the same body-local transform.  The t == 0 rack logs
        // have axialScale == radialScale == 1.0 -> byte-identical cold path.
        rs.bodyDims[i] = { p.buttRadius * p.radialScale, 2.0f * p.halfLength * p.axialScale, burn, 0.035f * heat };
        rs.bodyThermal[i] = { heat, glow, active ? fire : 0.0f, (float)((id + 3u) % 7u) };
        // [burn] Per-body combustion telemetry for visual integration.
        unsigned flags = 0u;
        if (active) flags |= 1u;
        if (ash) flags |= 2u;
        if (tb.bornAt >= 0.0) flags |= 4u;
        const bool inFuelZone = InHearth(p.position) && p.inWorld && !p.held;
        if (inFuelZone) flags |= 8u;
        if (p.held) flags |= 16u;
        rs.bodyFuel[i] = { burn, age, active ? fire : 0.0f, ash ? emberHeat : 0.0f };
        rs.bodyFuelInfo[i] = { (float)tb.burnClock, (float)std::max(tb.bornAt, 0.0), (float)tb.ashAge, (float)flags };
        rs.bodyQuat[i] = { p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w };
        // [burn] In Burning/BurnedOut only live burning members count as
        // fire members (consumed logs are excluded from renderer fire/light
        // heuristics that key on xform.y).
        const bool member = burningPhase ? active : (InHearth(p) && p.inWorld && !p.held);
        // [splitwood] xform.w carries the body's mesh variant (0..3);
        // x,y retain the legacy tip ratio / hearth flag fields.
        rs.bodyXform[i] = { p.tipRadius / std::max(p.buttRadius, 1.0e-4f), member ? 1.0f : 0.0f, 0.0f, (float)p.meshVariant };
        BuildContacts(id, &rs.bodyContact[(size_t)i * kFinalContactsPerBody]);
        // [char] Per-contact hotness for the char-spread shader.  The
        // contact slots are the same top-3 thermal patches BuildContacts maps
        // above; slot k corresponds to tb.src[k] (hot was derived from the real
        // Jolt partner in UpdateContactHeat).
        for (int k = 0; k < kFinalContactsPerBody; ++k) {
            DirectX::XMFLOAT4 ch{ 0.0f, 2.0f, 0.0f, 0.0f };
            if (k < tb.nsrc && tb.src[k].w > 0.0f) {
                const ContactSource& s = tb.src[k];
                const std::uint32_t other = s.other;
                float kind = 2.0f;
                if (other >= 1u && other <= 15u && other != id) {
                    if (burning_[other - 1]) kind = 0.0f;                       // burning wood-wood seam
                    else if (thermal_[(size_t)(other - 1)].consumed) kind = 1.0f; // ember/ash partner
                } else if (other == 1001u || other == 1005u) {
                    kind = 1.0f;                                                // floor / hearth ember bed
                }
                ch = { s.hot, kind, s.w, (float)other };
            }
            rs.bodyContactHeat[(size_t)i * kFinalContactsPerBody + k] = ch;
        }
    }

    // [stage14 wood niche] The rack is now architectural: three thick, rough
    // timber shelves built into the arched wall niche.  The Jolt static slabs
    // rack_shelf / rack_tier1_shelf / rack_tier2_shelf remain the single truth
    // for log support; the renderer only dresses each slab as a small stack of
    // thick, individually weathered planks (RackBoxDraw::kind 7 = rough shelf
    // timber, long grain along X, end grain on the two ends).  The former
    // cabinet joinery (posts, feet, caps, side/back boards, lip, pegs, cleats)
    // is deliberately gone: nothing is drawn, supported or collidered outside
    // the niche.  Carved stone corbels under these shelves live in the
    // environment pass (envPropsSDF / K_STONE) at the same heights.
    rs.rackBoxCount = 0;
    auto addShelfPlank = [&](float x0, float x1, float yTop, float thick, float z0, float z1, int kind) -> bool {
        if (rs.rackBoxCount >= kFinalMaxRackBoxes) return false;
        RackBoxDraw& r = rs.rackBoxes[rs.rackBoxCount++];
        r.x0 = x0; r.x1 = x1; r.y0 = yTop - thick; r.y1 = yTop; r.z0 = z0; r.z1 = z1; r.kind = kind;
        return true;
    };
    int shelfIndex = 0;
    for (const firelight::world::StaticBox& b : world_->staticBoxes()) {
        if (b.label != "rack_shelf" && b.label != "rack_tier1_shelf" && b.label != "rack_tier2_shelf") continue;
        const float bx0 = b.min.x, bx1 = b.max.x, by1 = b.max.y, bz0 = b.min.z, bz1 = b.max.z;
        const float fullT = by1 - b.min.y;                    // collider slab thickness
        const float D = bz1 - bz0;                            // slab depth (~0.50 m)
        // Three thick edge-glued boards running the full width, laid front to
        // back.  Every board's TOP stays exactly on the collider support plane
        // (cold logs rest on it); only the undersides, thickness, front
        // overhang and tone vary, so the shelf reads as hand-sawn timber laid
        // on the stone corbels instead of a machined MDF box.
        const int si = std::clamp(shelfIndex, 0, 2);
        // tiny deterministic per-tier variation: front overhang and board cuts
        const float frontOver[3] = { 0.0070f, 0.0035f, 0.0055f };
        const float tScale[3][3] = { { 0.80f, 0.92f, 1.06f }, { 0.86f, 0.95f, 1.08f }, { 0.82f, 0.93f, 1.05f } };
        const float zCuts[3][2] = { { 0.315f, 0.660f }, { 0.295f, 0.650f }, { 0.330f, 0.675f } };
        const float gap = 0.0016f;
        const float zA = bz0;
        const float zB = bz0 + D * zCuts[si][0];
        const float zC = bz0 + D * zCuts[si][1];
        const float zD = bz1 + frontOver[si];
        addShelfPlank(bx0, bx1, by1, fullT * tScale[si][0], zA, zB - gap, 7);
        addShelfPlank(bx0, bx1, by1, fullT * tScale[si][1], zB + gap, zC - gap, 7);
        addShelfPlank(bx0, bx1, by1, fullT * tScale[si][2], zC + gap, zD, 7);
        ++shelfIndex;
    }

    const int nf = std::min((int)flames_.size(), kFinalMaxFlames);
    rs.flameCount = nf;
    for (int j = 0; j < nf; ++j) {
        const Flame& f = flames_[(size_t)j];
        const float t01 = Clamp01(f.age / f.life);
        const float fadeIn = Smooth(0.0f, 0.10f, t01);
        const float fadeOut = std::pow(1.0f - t01, 1.15f);
        const float intensity = (0.72f + 0.55f * f.hot) * fadeIn * fadeOut;
        rs.flamePos[j] = { f.x, f.y, f.z, f.halfWidth * (0.82f + 1.10f * t01) };
        rs.flameData[j] = { f.height * (0.90f + 0.65f * t01), f.seed, intensity, t01 };
    }
    if (fireRefValid_) {
        rs.fireRefValid = true;
        rs.fireRef = { fireRef_.x, fireRef_.y, fireRef_.z };
    }
    // [contact fire] contact-rooted flame tongues (only while burning; a
    // BurnedOut hearth has no flames).  These replace the visible legacy volume.
    if (phase_ == Phase::Burning) {
        const int nr = std::min((int)fireRoots_.size(), kFinalMaxFireRoots);
        rs.rootCount = nr;
        for (int j = 0; j < nr; ++j) {
            const FireRoot& r = fireRoots_[(size_t)j];
            rs.rootPos[j] = { r.x, r.y, r.z, r.W };
            rs.rootData[j] = { r.H, r.phase, r.intensity, r.kind };
            rs.rootShape[j] = { r.leanX, r.leanZ, r.speed, r.swayAmp };
        }
    }
}

} // namespace finalgame

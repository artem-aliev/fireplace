#pragma once

// Firelight 3D renderer — game session: the interaction / thermal model
// around the native JoltPhysics 3D rigid-body world (world::World, copied
// unmodified from experiments/world-physics/src).
//
// Replaces the legacy planar burning::World / stage3::SceneModel completely:
//   * 15 logs = 12 spares in the right-hand rack + 3 hearth logs (world::World)
//   * pickup / aim / release are real 3D body operations (quaternion poses,
//     ±10 deg deterministic pickup jitter, held body removed from the solver)
//   * mouse unprojection onto the horizontal hold plane gives world (x,z)
//   * ArrowLeft/Right = yaw about world +Y, ArrowUp/Down = pitch about the
//     camera-horizontal (screen-right) axis; every rotation is a quaternion
//   * ignition: >=3 logs taken from the rack and AT REST inside the hearth
//     -> Space / Enter / click -> Burning
//   * fire: the legacy final-v13 volume + live flame particles are anchored to
//     the centroid / contacts of the Jolt hearth logs.
//
// No Windows/GDI+/D3D dependencies here: the same session drives the live
// window, the deterministic --capture mode and the native selftest.

#include "final_frame.h"
#include "stage4_physics.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace finalgame {

// ---- gameplay constants shared with the host / HUD / tests --------------------
inline constexpr float kHoldPlaneY = 0.30f;       // horizontal plane the mouse aims on (world metres)
inline constexpr float kAimMinX = -0.40f;         // aim clamp: inside the hearth's left cheek ..
inline constexpr float kAimMaxX = 1.42f;          // .. to the right edge of the rack
inline constexpr float kAimMinZ = -0.36f;         // forward limit (toward the back wall)
inline constexpr float kAimMaxZ = 0.96f;          // backward limit (toward the viewer)
inline constexpr float kAimDefaultX = 0.12f;
inline constexpr float kAimDefaultZ = 0.10f;
inline constexpr int kPlacedNeeded = 3;           // rack logs at rest in the hearth to unlock ignition
inline constexpr float kAimStepDeg = 8.0f;        // one arrow press (degrees)
inline constexpr float kPitchLimitDeg = 65.0f;    // pitch clamp (degrees, about the camera-right axis)
// [throw] Natural flat toss.  3D polish forced a world +Y yaw spin
// (kThrowYawSpin = 6.25 rad/s) plus a 2.6 rad/s end-over-end tumble and a
// 0.8 rad/s roll so that thrown logs would not settle end-on; the side effect
// was a log visibly spinning like a propeller in the screen plane while it was
// meant to be falling.  The throw now keeps the held (aimed) orientation and is
// released with a gentle push along the tip and a small lift; gravity does the
// rest.  There is NO forced tumble / yaw / roll any more.
inline constexpr float kThrowSpeed = 0.40f;       // m/s gentle push along the log's tip direction
inline constexpr float kThrowArcUp = 0.10f;       // m/s small upward release
// Tiny deterministic hand-unsteadiness around the chosen orientation: each
// release draws a bounded zero-mean dither from a hash of (pickup serial, log
// id, channel), so the three throws differ slightly but replay bit-identically.
// Over the ~0.17 s fall these are at most ~2 deg of rotation - no visible spin.
inline constexpr float kThrowYawJitter = 0.16f;    // rad/s bound about world +Y
inline constexpr float kThrowTumbleJitter = 0.10f; // rad/s bound about the camera-right axis
inline constexpr float kThrowRollJitter = 0.08f;   // rad/s bound about the log's own axis
inline constexpr float kThrowSideJitter = 0.012f;  // m/s bound lateral (camera-right) release speed
inline constexpr float kThrowLiftJitter = 0.010f;  // m/s bound extra release lift
inline constexpr float kMaxFrameDt = 0.05f;
// [mass-sized burn] Mass-sized burn duration.  The earlier-X model gave every
// log the same 600 s full-burn horizon, so six logs that were enrolled together
// crossed every collider rebuild / material stage / fusion threshold on the
// same fixed step: one pile-wide collapse wave.  The horizon of ONE log is now
// derived from its own PRISTINE wood size, measured at enrollment:
//
//     burnDuration(m) = clamp(kBurnRefDuration * (m / kBurnRefMassKg)^p,
//                             kBurnDurationMin, kBurnDurationMax)
//
// m is the real Jolt hull mass of the unburned log (kg): convex-hull volume of
// that log's split-wood variant, scaled to its own length/radius spec, times the
// seasoned-hardwood density 560 kg/m^3.  It is therefore the same wood quantity
// the gravity/inertia solver uses, and it differs slightly even between logs of
// the same variant (they have different length/radius specs).
//
// Exponent p = 0.60 sits between the two textbook surface/energy limits for a
// quiescent solid: constant surface flux gives t ~ L ~ m^(1/3), while constant
// mass-loss rate gives t ~ m.  Real split firewood with the same shape family
// and weather is an interpolation; 0.60 is a stated engineering heuristic, NOT
// a measured kinetic law.  With the reference piece (0.80 kg, a typical
// quarter-split log) this reproduces the previous ten-minute horizon exactly:
// a log of kBurnRefMassKg always burns for kBurnRefDuration = 600 s.  The
// shipped 15 logs span 364.2 s (kindling) .. 823.6 s (half-split birch); the
// clamps [240 s, 960 s] only guard hypothetical lighter/heavier logs and do not
// bind for any shipped id.
//
// The duration is fixed for the log's whole life (set at enrollment).  At the
// default FIRELIGHT_BURN_SCALE=1 the combustion clock is the real simulation
// clock; a log added later starts its own horizon at its own enrollment
// (bornAt).  The normalized progress of log i is u_i = burnClock_i /
// burnDuration_i, burn_i = 1 - (1-u_i)^1.30, and log i is consumed when
// burnClock_i >= burnDuration_i.  All contact-heat gating is unchanged.
inline constexpr double kBurnRefDuration = 600.0;   // s, the old 10-minute horizon, for a reference-mass log
inline constexpr double kBurnRefMassKg = 0.80;      // kg, pristine Jolt hull mass of the reference piece
inline constexpr double kBurnMassExponent = 0.60;   // heuristic mass -> duration exponent
inline constexpr double kBurnDurationMin = 240.0;   // s (4:00) clamp, lower guard
inline constexpr double kBurnDurationMax = 960.0;   // s (16:00) clamp, upper guard
// [collapse waves] Global wall-clock quantisation of the staged collider /
// mesh collapse.  Per-log horizons stay mass-sized (the lightest shipped log
// still finishes at ~365 s, the heaviest at ~792 s in the scripted burn), but
// a stage is only APPLIED at the next shared wave boundary, 32 s of the global
// combustion clock (near the v0.1 average cadence: 20 stages across 600 s).
// The interval was swept over 24..36 s on the seed-7 scripted burn (reports/
// stage13-stability): 36 s overshoots the per-step impulse budget (7.27 mm);
// 24-25 s adds wake bursts / late micro-wakes; 30 s leaves only 11.4 s before
// the final end-of-fire flush; 32 s keeps every wave-spacing and end gap above
// 30 s and produces no awake step more than 2 s after a rebuild.  At a wave
// every burning log snaps to its own current target
// stage in ONE fixed step, so Jolt's SetShape(Activate) wakes the resting
// contact island once per wave instead of once per log-stage deadline
// (v0.2/v0.3: ~105 desynchronised pulses vs 20 shared waves in v0.1).  A log
// enrolled later (refuel / rekindle) simply joins the next global wave; its
// own finish deadline still ends heat/flames immediately, while the terminal
// stage-20 ember lump is applied at the next wave (and flushed immediately once
// no member is left).  Char colour / heat stay on the normalised per-log burn
// clock.  Between waves the applied stage (collider AND rendered dimensions)
// is held exactly, so the pile can sleep.  burnTime_ is the global combustion clock (it keeps
// running through refuel, pauses while BurnedOut, and is never reset by a
// later ignition).
inline constexpr double kBurnWaveIntervalSec = 32.0;
// Wave index of a global combustion-clock time: floor(t / interval), 0 for the
// initial interval [0, interval).  One shared index per fixed step for all logs.
inline long long BurnWaveIndexAt(double burnTimeSec) {
    return burnTimeSec > 0.0 ? static_cast<long long>(burnTimeSec / kBurnWaveIntervalSec) : 0LL;
}
// Pure mass -> full-burn duration mapping in combustion-clock seconds.  Exactly
// kBurnRefDuration at kBurnRefMassKg; monotone increasing; clamped to
// [kBurnDurationMin, kBurnDurationMax].  A non-finite / non-positive mass is
// treated as the reference mass so a caller can never create a zero-length or
// infinite burn.
double BurnDurationForMass(double massKg);
inline constexpr float kBurnEnd = 1.0f;           // burn >= kBurnEnd  <=>  consumed/ash
// [burn] After a log is consumed its Jolt body stays at rest as the ash
// skeleton of the ember bed.  emberHeat starts at the log's last live heat and
// decays as exp(-t / kEmberTau) on the combustion clock.  BurnedOut can be
// rekindled by throwing a fresh log onto the hearth while EmberHeat() is at
// least kRekindleEmber (i.e. for a few minutes after the last log is consumed).
inline constexpr double kEmberTau = 180.0;
inline constexpr float kRekindleEmber = 0.10f;

enum class Phase { Gathering, ReadyToIgnite, Burning, BurnedOut };
const wchar_t* PhaseNameW(Phase p);

// Contact-driven host thermal model (heuristic, NOT a heat solver).  A hearth
// log heats from the weights of its REAL Jolt contacts during Burning and
// cools when it has none.  [burn] Burn progress is no longer a fast
// exponential: burnClock accumulates dt * gate(heat), with the same smooth
// contact-heat gate as before, and the normalized progress follows the
// concave curve burn(u) = 1 - (1-u)^1.30 with u = burnClock / burnDuration_i.
// [mass-sized burn] burnDuration_i is per log (see BurnDurationForMass above);
// the reference 600 s trajectory for a supported 0.80 kg log remains
// t=60 s -> burn 0.128, t=300 s -> 0.593, t=540 s -> 0.908, t=600 s -> 1.000
// (consumed).  Lighter logs reach the same normalized thresholds earlier,
// heavier ones later.  Losing contact cools the log and pauses its clock; it
// does not extinguish it and does not resurrect a consumed log.
struct ThermalParams {
    double heatRate = 1.15;
    double heatUpTau = 0.40;
    double heatDownTau = 1.8;
    double woodContact = 1.0;
    double floorContact = 0.60;
    double wallContact = 0.12;
    // [final] Jolt separates resting bodies by up to the 1.5 mm penetration
    // slop and reports those as slightly negative (speculative) contacts.  The
    // legacy -0.8 mm gate could therefore drop EVERY resting contact of a
    // log that happened to sleep at -1..-2 mm (observed live for the front log).
    // -3 mm keeps all genuine resting/support contacts and still drops air gaps.
    double contactPenMin = -0.003;
};

// One real 3D contact point of a hearth log (world metres) + its thermal weight.
struct ContactSource {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float w = 0.0f;
    // [char] partner body id (1..15 = log, 1001 floor, 1005 hearth slab,
    // other = wall/rack) and the thermal hotness of this contact (0..1), derived
    // from the same fire / ember-bed heat the contact-rooted flame tongues use.
    // hotness is 0 for cold walls/racks and fades with a dying partner.
    std::uint32_t other = 0;
    float hot = 0.0f;
};

// Thermal state of one Jolt log (index = log id - 1, ids 1..15).
struct SimBody {
    double heat = 0.0;        // contact-heat temperature while an active member (0..1)
    double burn = 0.0;        // normalized burn progress 0..1; exactly 1.0 once consumed
    double total = 0.0;       // summed real-contact weight this step
    ContactSource src[3];
    int nsrc = 0;
    // [burn] per-log combustion bookkeeping.  All times are in
    // combustion-clock seconds (physics dt * FIRELIGHT_BURN_SCALE).
    bool consumed = false;    // terminal: converted to embers/ash, never burns again
    double burnClock = 0.0;   // effective hot seconds accumulated through gate(heat)
    // NOTE: burnClock is the per-log thermal clock; the collider collapse wave
    // is scheduled on the GLOBAL burnTime_ (kBurnWaveIntervalSec), not here.
    double age = 0.0;         // combustion seconds since this log joined the fire
    double bornAt = -1.0;     // burnTime_ at enrollment; -1 = never ignited
    // [mass-sized burn] per-log horizon fixed at enrollment from the PRISTINE wood
    // size: burnMassKg is the Jolt hull mass used, burnDuration the resulting
    // full-burn duration in combustion-clock seconds (kBurnRefDuration for the
    // 0.80 kg reference piece).  Both are 0 until the log is enrolled; reset on
    // every enrollment (a consumed log never re-enrolls).
    double burnMassKg = 0.0;  // kg, pristine hull mass (diagnostics / tests)
    double burnDuration = 0.0; // s, this log's full-burn horizon on burnClock
    double emberHeat = 0.0;   // residual ember heat after consumption (decays)
    double ashAge = 0.0;      // combustion seconds since consumption
};

// One rising flame tongue / ember; root in world metres from a Jolt contact /
// hot log surface.
struct Flame {
    float x = 0, y = 0, z = 0;
    float vx = 0, vy = 0, vz = 0;
    float age = 0, life = 1;
    float halfWidth = 0.02f;
    float height = 0.10f;
    float seed = 1.0f;
    float hot = 0.0f;
};

// [contact fire] One flame tongue root on a REAL Jolt contact patch of
// the burning pile (world metres).  Created only from the session's contact
// cache: wood-wood with both logs burning, or wood-hot floor.
struct FireRoot {
    float x = 0, y = 0, z = 0;   // root foot (world m): the contact point (satellites within the 2 cm patch)
    float W = 0.04f;             // tongue half-width at its foot (m)
    float H = 0.2f;              // tongue height (m)
    float phase = 0.0f;          // style phase
    float speed = 1.0f;          // turbulence speed
    float leanX = 0.0f, leanZ = 0.0f;  // buoyant lean over the full height (m)
    float swayAmp = 0.04f;       // lateral sway amplitude (m)
    float intensity = 0.0f;      // 0..1 emission weight
    float hot = 0.0f;            // underlying contact heat (diagnostics)
    float seed = 1.0f;           // deterministic seed (diagnostics)
    float kind = 0.0f;           // 0 = wood-wood, 1 = wood-hot floor
    std::uint32_t a = 0, b = 0;  // log ids (b = other log id or 1001/1005 floor)
    bool main = true;            // false = satellite tongue inside the same contact patch
};

// Small deterministic LCG (never seeded from wall clock or OS randomness).
struct Lcg {
    uint32_t s;
    explicit Lcg(uint32_t seed = 1u) : s(seed ? seed : 1u) {}
    uint32_t next() { s = s * 1664525u + 1013904223u; return s; }
    double u() { return (double)(next() >> 8) / 16777216.0; }
    double range(double a, double b) { return a + (b - a) * u(); }
};

// What happened on the last gameplay action (for logs / tests).
struct ActionInfo {
    std::string action;        // pick | release | ignite | refill | rekindle | none
    std::uint32_t logId = 0;
    float x = 0, y = 0, z = 0;
    firelight::world::Vec3 velocity{};
    firelight::world::Vec3 angularVelocity{};
    float jitterYawDeg = 0.0f;
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
};

// [gameplay] Outcome of one R "reload the rack" action (see RefillRack()).
struct RefillReport {
    int rackSpares = 0;    // fresh pickable spares resting at the rack after the refill (0..12)
    int reseated = 0;      // untouched/never-burned rack-origin logs returned to their canonical rack pose
    int recycled = 0;      // consumed rack-origin logs revived as pristine rack spares (coldest ash first)
    int keptBurning = 0;   // active burning members left exactly where / as they were (clock untouched)
    int keptHearth = 0;    // fresh non-burning rack-origin logs in the hearth left where they were
    int keptHeld = 0;      // the log in the player's hand (if any) left untouched
    int ashLeft = 0;       // spent rack-origin logs still lying as ash/embers after the refill
};

class GameSession {
public:
    GameSession();
    ~GameSession();
    GameSession(const GameSession&) = delete;
    GameSession& operator=(const GameSession&) = delete;

    // Fresh Jolt world: 12 rack spares + 3 hearth logs at their initial poses,
    // cold hearth, thermal records, flames and RNG back to the start.
    void Reset();

    // Live clock: clamps dt, accumulates and runs whole fixed 1/60 s Jolt steps.
    void Advance(float dtWallSeconds);
    // Exactly one fixed Jolt step + thermal / flame / phase update.  Deterministic.
    void StepFixed();
    // Steps until every log is asleep (maxSteps guard).  Returns allLogsSleeping().
    bool SettleAll(int maxSteps = 600);

    void SetSeed(float s);
    float Seed() const { return seed_; }

    // ---- gameplay ------------------------------------------------------------
    // Pick the front/top rack spare (world::World::suggestPickLog).  The Jolt
    // body leaves the solver and receives its deterministic ±10 deg yaw jitter.
    bool TryPickDefault();
    // [gameplay] Point-select: take ONE specific rack spare (must satisfy
    // IsRackSpare(id)); identical Jolt pickup / jitter / aim initialisation as
    // TryPickDefault, so pointing at a piece chooses exactly that piece.
    bool TryPickSpare(std::uint32_t id);
    // A pickable spare = a rack-origin log (id 1..12) that is in the world, not
    // held, not a burning member, not consumed ash, and still resting in the
    // rack region (same spatial rule as World::suggestPickLog).
    bool IsRackSpare(std::uint32_t id) const;
    std::vector<std::uint32_t> RackSpareIds() const;
    // Nearest rack spare whose LIVE Jolt convex hull is hit by the ray
    // (origin + direction; the direction length is the maximum distance).
    std::uint32_t SpareAtRay(const firelight::world::Vec3& rayOrigin, const firelight::world::Vec3& rayDirection,
                             float* outDistance = nullptr) const;
    // Point-and-click: raycast the visible spare hulls and pick the nearest
    // hit.  Returns true and the picked log id in outId (0 on a miss).
    bool TryPickAtRay(const firelight::world::Vec3& rayOrigin, const firelight::world::Vec3& rayDirection,
                      std::uint32_t& outId, float* outDistance = nullptr);
    bool IsHolding() const { return heldId_ != 0; }
    std::uint32_t HoldId() const { return heldId_; }
    // Mouse unprojection result (world x,z on the hold plane); clamped to aim area.
    void SetAimFromPlane(float worldX, float worldZ);
    // Scripting / capture convenience: rebuild the aim quaternion from the
    // picked orientation as R_camRight(pitchDeg) * R_y(yawDeg) * pickedQuat.
    bool SetAimOrientationDeg(float yawDeg, float pitchDeg);
    // World +Y yaw, degrees per call (8.0 = one ArrowLeft/Right press).  Angles
    // are accumulated in DEGREES so N x 8 deg is bit-identical to 8N degrees
    // (the PostMessage live E2E reproduces the --capture scripted throws exactly).
    bool TurnYaw(float degrees);
    // Pitch about the camera-horizontal axis, degrees per call, clamped ±65 deg.
    bool TiltPitch(float degrees);
    void SetCameraRight(float x, float y, float z);
    // Re-insert the held log with a real throw velocity (throwIt) or a gentle zero-velocity drop.
    bool Release(bool throwIt);
    // Gathering/Ready: ignites when ReadyToIgnite.
    bool TryIgnite();
    // [gameplay] R key: reload the RIGHT-HAND RACK, not the world.
    //  * every fresh (never-ignited) rack-origin log outside the hearth that is
    //    not held is returned to its canonical rack pose (never-burned wood stays
    //    pristine, the pile is simply re-stacked);
    //  * consumed rack-origin logs are revived as fresh rack spares, coldest ash
    //    first, until the rack holds 12 fresh spares or no spent rack logs remain;
    //  * burning members (and their clocks), warm embers in the hearth, fresh
    //    logs the player already placed in the hearth, the held log, the burn
    //    clock, the ember bed and the world step counter are all left intact.
    // Returns what happened; the report also stays available via LastRefill().
    RefillReport RefillRack();
    const RefillReport& LastRefill() const { return lastRefill_; }
    // UI-only hover feedback (id of a spare under the pointer, or 0).
    std::uint32_t HoverId() const { return IsRackSpare(hoverId_) ? hoverId_ : 0u; }
    void SetHoverId(std::uint32_t id) { hoverId_ = IsRackSpare(id) ? id : 0u; }

    // Hard reset to a brand-new world (new game / tests; NOT the R key since
    // gameplay).  Recreates the Jolt world, cold hearth and burn clock 0.
    void ResetToStart() { Reset(); }

    Phase GetPhase() const { return phase_; }
    // Continuous combustion clock: runs while Burning (never reset by refuel),
    // pauses while BurnedOut, resumes on rekindle.  In real seconds at the
    // default FIRELIGHT_BURN_SCALE=1.
    double BurnTime() const { return burnTime_; }
    // Projected combustion-clock time at which the last known fuel is fully
    // consumed: max(bornAt + burnDuration_i) over every log ever enrolled
    // ([mass-sized burn] burnDuration_i is per log, fixed at enrollment).  For
    // the initial six logs this is the longest-lived one's bornAt + duration
    // (e.g. 791.83 s for the scripted seed-7 batch), and after refuelling it is
    // max(original projection, refuel bornAt + the refuel log's own duration).
    double FuelEndTime() const;
    // FIRELIGHT_BURN_SCALE (test / capture acceleration only, default 1.0).
    double BurnScale() const { return burnScale_; }
    bool Ready() const { return phase_ == Phase::ReadyToIgnite; }
    // Rack-origin logs (ids 1..12) whose centre is inside the hearth and in the world.
    int PlacedCount() const;
    // ... of which asleep (settled).
    int PlacedSettledCount() const;
    // [gameplay] Same two questions restricted to FRESH fuel: rack-origin
    // logs in the hearth that are not terminal ash and not already burning
    // members.  These are the logs a (re)ignition would enroll.  After a fire
    // the consumed lumps keep counting in PlacedCount() (historical meaning)
    // but they are never fuel again.
    int FreshPlacedCount() const;
    int FreshPlacedSettledCount() const;
    // Hearth-origin logs (ids 13..15) still in the world.
    int HearthOriginCount() const;
    // [burn geometry] HUD truth after logs start moving: rack logs still
    // resting at the rack (not picked / not thrown), and logs that count as
    // being in the firebox (placed pre-ignition; burning members + terminal
    // ash once lit).  The old "12 - PlacedCount()" assumed immobile colliders.
    int RackRemainingCount() const;
    int FireboxLogCount() const;
    int AsleepCount() const;            // all 15 logs asleep
    int ActiveCount() const;            // in-world logs currently awake
    int HeldCount() const { return heldId_ ? 1 : 0; }
    int BurningCount() const;
    int ConsumedCount() const;          // logs fully converted to embers (terminal)
    int EmberCount() const;             // consumed logs still visibly/thermally warm
    bool IsConsumed(std::uint32_t id) const;
    bool IsBurningMember(std::uint32_t id) const;
    // Residual ember-bed heat: max emberHeat over consumed logs (0..1).
    float EmberHeat() const;
    bool EmbersWarm() const { return EmberHeat() >= kRekindleEmber; }
    float MeanHeat() const;
    float MeanBurn() const;

    // Current held-log direction (or, when not holding, the aim direction).
    void AimAngles(float& yawDeg, float& pitchDeg) const;
    void AimPoint(float& x, float& z) const { x = aimX_; z = aimZ_; }
    const firelight::world::World& World() const { return *world_; }
    firelight::world::World& World() { return *world_; }
    const ThermalParams& Params() const { return tp_; }
    const std::vector<SimBody>& Thermal() const { return thermal_; }
    const std::vector<Flame>& Flames() const { return flames_; }
    // [burn geometry] The per-log thermal contact cache (2 cm merged patches,
    // strongest first): world position, weight and the partner body id
    // (1..15 = another log, 1001 = room floor, 1005 = hearth slab, walls...).
    // Read-only view for tests / diagnostics of what really supports a log.
    struct LogContactSource { float x = 0, y = 0, z = 0, w = 0; std::uint32_t other = 0; };
    std::vector<LogContactSource> LogContactSources(std::uint32_t id) const;
    // [contact fire] contact-rooted flame tongues packed into the render state.
    const std::vector<FireRoot>& FireRoots() const { return fireRoots_; }
    // [fire-wave stability] Current total root emission (sum height*intensity);
    // this is the quantity the emission budget bounds across a collapse wave.
    double FireRootEmissionSum() const {
        double s = 0.0;
        for (const FireRoot& r : fireRoots_) s += (double)r.H * (double)r.intensity;
        return s;
    }
    int FireRootPatchCount() const { return fireRootPatchCount_; }   // unique real contact patches (after dedupe)
    int FireRootCandCount() const { return fireRootCandCount_; }     // raw one-sided contact entries considered
    const ActionInfo& LastAction() const { return last_; }
    // Centroid of the hearth logs captured at ignition (legacy fire anchor).
    bool FireAnchor(float& x, float& y, float& z) const;
    // Placement / ignition classification of a pose (world metres).
    static bool InHearth(const firelight::world::LogPose& p);
    static bool InHearth(const firelight::world::Vec3& p);
    static firelight::world::WorldConfig MakeConfig();

    // Packs the renderer-independent frame (15 quaternion bodies, contacts,
    // rack colliders, flames, fire anchor).
    void BuildRenderState(GameRenderState& rs) const;

    // ---- quaternion helpers (public for the native selftest) -------------------
    static firelight::world::Quat QMul(const firelight::world::Quat& a, const firelight::world::Quat& b);
    static firelight::world::Quat QAxisAngle(float ax, float ay, float az, float radians);
    static firelight::world::Vec3 QRotate(const firelight::world::Quat& q, const firelight::world::Vec3& v);

private:
    void Reseed();
    // Jolt only reports contacts for ACTIVE bodies.  The listener snapshot is
    // merged per log every step; while a log sleeps its last active contact
    // set is kept (the resting support contacts), and cleared as soon as the
    // log is active without contacts (falling / held).
    struct CachedContact { float x = 0, y = 0, z = 0, w = 0; std::uint32_t other = 0; };
    void RefreshContactCache();
    void UpdateThermal(double dtSim);
    void UpdateContactHeat();        // [char] per-contact hotness for the char shader
    void UpdateEmbers(double dtSim);
    void EnrollLog(std::uint32_t id);
    void EnrollHearthLogs();
    void ConsumeLog(std::uint32_t id);
    void SyncBurnShapes();           // [burn geometry] per-log burn -> Jolt hull deformation
    bool TryRekindle();
    void UpdateFireRoots();          // [contact fire] real Jolt contacts -> flame tongues
    void UpdateFlames(float dtSim);
    void UpdatePhase();
    void BuildContacts(std::uint32_t id, DirectX::XMFLOAT4* out) const;
    void ApplyHeld();
    void RebuildAimQuat();
    std::uint32_t DefaultSpareId() const;

    std::unique_ptr<firelight::world::World> world_;
    ThermalParams tp_;
    std::vector<SimBody> thermal_;
    std::vector<Flame> flames_;
    std::vector<FireRoot> fireRoots_;   // [contact fire] contact-rooted tongues (<= kFinalMaxFireRoots packed)
    int fireRootPatchCount_ = 0;
    int fireRootCandCount_ = 0;
    std::vector<CachedContact> contactCache_[16];
    std::vector<CachedContact> rootCache_[16];   // [contact fire] fuller manifold for flame tongues (thermal timing untouched)
    int noContactSteps_[16] = {};   // active-without-contact grace counter (0.25 s)
    std::uint64_t shapeRevSeen_[16] = {};   // [burn geometry] last Jolt hull revision consumed per log
    long long lastCollapseWave_ = 0;        // [collapse waves] last global wave index applied by SyncBurnShapes
    // [fire-wave stability] Total fire-root emission budget = sum(root.H *
    // root.intensity).  A collider wave regenerates the Jolt contact cache and
    // can create many more contact patches in one step (measured: 17 -> 29
    // roots at the 352 s wave, root emission 2.38 -> 5.81) even though the
    // burning logs' heat/fire strength did not change.  To stop that contact
    // topology refresh from multiplying the rendered flame brightness, the
    // total root emission may rise by at most 6 % of the budget per COMBUSTION
    // second once the fire is 6 s old (the first 6 s allow a fast natural
    // ignition ramp); new contacts are
    // still used for shape/position (anchored to the real hull), but their
    // intensities are scaled to this budget.  Real drops (consumed logs, fade,
    // fewer contacts) are applied immediately.  Both constants are defined
    // at the end of GameSession::UpdateFireRoots.
    double fireRootEmissionBudget_ = 0.0;
    bool fireRootBudgetValid_ = false;
    double fireRootBudgetBirthTime_ = 0.0;   // burnTime_ of the first frame of this budget (reset on ignite/rekindle)
    Lcg rng_{1u};
    float seed_ = 7.0f;
    double flameAcc_ = 0.0;
    double accum_ = 0.0;
    double burnTime_ = 0.0;
    double burnScale_ = 1.0;       // [burn] FIRELIGHT_BURN_SCALE (default 1.0)
    Phase phase_ = Phase::Gathering;
    std::uint32_t heldId_ = 0;
    firelight::world::Quat aimQuat_{};
    firelight::world::Quat pickupQuat_{};
    float aimYawDeg_ = 0.0f;      // accumulated yaw about world +Y since pickup (degrees)
    float aimPitchDeg_ = 0.0f;    // accumulated pitch about the camera-right axis, clamped ±65 deg
    float aimX_ = kAimDefaultX, aimZ_ = kAimDefaultZ;
    float camRight_[3] = { 0.997564f, 0.0f, -0.069756f };   // camera azimuth 4 deg (renderer)
    bool burning_[16] = {};
    bool fireRefValid_ = false;
    firelight::world::Vec3 fireRef_{};
    ActionInfo last_;
    RefillReport lastRefill_;
    std::uint32_t hoverId_ = 0;
};

} // namespace finalgame

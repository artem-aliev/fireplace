#pragma once

// Firelight Stage IV-final — game session: the interaction / thermal model
// around the native JoltPhysics 3D rigid-body world (stage4::World, copied
// unmodified from experiments/stage4-physics/src).
//
// Replaces the Stage III planar burning::World / stage3::SceneModel completely:
//   * 15 logs = 12 spares in the right-hand rack + 3 hearth logs (stage4::World)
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
// [stage6-throw] Natural flat toss.  Stage IV-polish forced a world +Y yaw spin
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
// [stage7-core] Ten-minute burn.  kBurnTimeMax is the normalized full-burn
// horizon of ONE log, measured in *combustion-clock* seconds: the effective hot
// time accumulated through the contact-heat gate (only while the log is a
// member of a Burning hearth).  At the default FIRELIGHT_BURN_SCALE=1 the
// combustion clock is the real simulation clock, so one batch is consumed at
// ~600 s.  A log added later starts its own 600 s horizon at its enrollment
// (bornAt) and therefore extends Burning past the batch-1 deadline.
inline constexpr double kBurnTimeMax = 600.0;
inline constexpr float kBurnEnd = 1.0f;           // burn >= kBurnEnd  <=>  consumed/ash
// [stage7-core] After a log is consumed its Jolt body stays at rest as the ash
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
// cools when it has none.  [stage7-core] Burn progress is no longer a fast
// exponential: burnClock accumulates dt * gate(heat), with the same smooth
// contact-heat gate as before, and the normalized progress follows the
// concave curve burn(u) = 1 - (1-u)^1.30 with u = burnClock / kBurnTimeMax.
// Reference trajectory for a supported log (heat ~0.96): t=60 s -> burn 0.128,
// t=300 s -> 0.593, t=540 s -> 0.908, t=600 s -> 1.000 (consumed).  Losing
// contact cools the log and pauses its clock; it does not extinguish it and
// does not resurrect a consumed log.
struct ThermalParams {
    double heatRate = 1.15;
    double heatUpTau = 0.40;
    double heatDownTau = 1.8;
    double woodContact = 1.0;
    double floorContact = 0.60;
    double wallContact = 0.12;
    // [stage4-final] Jolt separates resting bodies by up to the 1.5 mm penetration
    // slop and reports those as slightly negative (speculative) contacts.  The
    // Stage III -0.8 mm gate could therefore drop EVERY resting contact of a
    // log that happened to sleep at -1..-2 mm (observed live for the front log).
    // -3 mm keeps all genuine resting/support contacts and still drops air gaps.
    double contactPenMin = -0.003;
};

// One real 3D contact point of a hearth log (world metres) + its thermal weight.
struct ContactSource {
    float x = 0.0f, y = 0.0f, z = 0.0f;
    float w = 0.0f;
    // [stage9-char] partner body id (1..15 = log, 1001 floor, 1005 hearth slab,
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
    // [stage7-core] per-log combustion bookkeeping.  All times are in
    // combustion-clock seconds (physics dt * FIRELIGHT_BURN_SCALE).
    bool consumed = false;    // terminal: converted to embers/ash, never burns again
    double burnClock = 0.0;   // effective hot seconds accumulated through gate(heat)
    double age = 0.0;         // combustion seconds since this log joined the fire
    double bornAt = -1.0;     // burnTime_ at enrollment; -1 = never ignited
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

// [stage4-contactfire] One flame tongue root on a REAL Jolt contact patch of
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
    std::string action;        // pick | release | ignite | reset | none
    std::uint32_t logId = 0;
    float x = 0, y = 0, z = 0;
    firelight::stage4::Vec3 velocity{};
    firelight::stage4::Vec3 angularVelocity{};
    float jitterYawDeg = 0.0f;
    float yawDeg = 0.0f;
    float pitchDeg = 0.0f;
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
    // Pick the front/top rack spare (stage4::World::suggestPickLog).  The Jolt
    // body leaves the solver and receives its deterministic ±10 deg yaw jitter.
    bool TryPickDefault();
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
    // R key: hard reset.
    void ResetToStart() { Reset(); }

    Phase GetPhase() const { return phase_; }
    // Continuous combustion clock: runs while Burning (never reset by refuel),
    // pauses while BurnedOut, resumes on rekindle.  In real seconds at the
    // default FIRELIGHT_BURN_SCALE=1.
    double BurnTime() const { return burnTime_; }
    // Projected combustion-clock time at which the last known fuel is fully
    // consumed: max(bornAt + kBurnTimeMax) over every log ever enrolled.
    // 600 for the initial batch, 540 + 600 = 1140 after adding a log at 540.
    double FuelEndTime() const;
    // FIRELIGHT_BURN_SCALE (test / capture acceleration only, default 1.0).
    double BurnScale() const { return burnScale_; }
    bool Ready() const { return phase_ == Phase::ReadyToIgnite; }
    // Rack-origin logs (ids 1..12) whose centre is inside the hearth and in the world.
    int PlacedCount() const;
    // ... of which asleep (settled).
    int PlacedSettledCount() const;
    // Hearth-origin logs (ids 13..15) still in the world.
    int HearthOriginCount() const;
    // [stage8-burnfix] HUD truth after logs start moving: rack logs still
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
    const firelight::stage4::World& World() const { return *world_; }
    firelight::stage4::World& World() { return *world_; }
    const ThermalParams& Params() const { return tp_; }
    const std::vector<SimBody>& Thermal() const { return thermal_; }
    const std::vector<Flame>& Flames() const { return flames_; }
    // [stage8-burnfix] The per-log thermal contact cache (2 cm merged patches,
    // strongest first): world position, weight and the partner body id
    // (1..15 = another log, 1001 = room floor, 1005 = hearth slab, walls...).
    // Read-only view for tests / diagnostics of what really supports a log.
    struct LogContactSource { float x = 0, y = 0, z = 0, w = 0; std::uint32_t other = 0; };
    std::vector<LogContactSource> LogContactSources(std::uint32_t id) const;
    // [stage4-contactfire] contact-rooted flame tongues packed into the render state.
    const std::vector<FireRoot>& FireRoots() const { return fireRoots_; }
    int FireRootPatchCount() const { return fireRootPatchCount_; }   // unique real contact patches (after dedupe)
    int FireRootCandCount() const { return fireRootCandCount_; }     // raw one-sided contact entries considered
    const ActionInfo& LastAction() const { return last_; }
    // Centroid of the hearth logs captured at ignition (legacy fire anchor).
    bool FireAnchor(float& x, float& y, float& z) const;
    // Placement / ignition classification of a pose (world metres).
    static bool InHearth(const firelight::stage4::LogPose& p);
    static bool InHearth(const firelight::stage4::Vec3& p);
    static firelight::stage4::WorldConfig MakeConfig();

    // Packs the renderer-independent frame (15 quaternion bodies, contacts,
    // rack colliders, flames, fire anchor).
    void BuildRenderState(GameRenderState& rs) const;

    // ---- quaternion helpers (public for the native selftest) -------------------
    static firelight::stage4::Quat QMul(const firelight::stage4::Quat& a, const firelight::stage4::Quat& b);
    static firelight::stage4::Quat QAxisAngle(float ax, float ay, float az, float radians);
    static firelight::stage4::Vec3 QRotate(const firelight::stage4::Quat& q, const firelight::stage4::Vec3& v);

private:
    void Reseed();
    // Jolt only reports contacts for ACTIVE bodies.  The listener snapshot is
    // merged per log every step; while a log sleeps its last active contact
    // set is kept (the resting support contacts), and cleared as soon as the
    // log is active without contacts (falling / held).
    struct CachedContact { float x = 0, y = 0, z = 0, w = 0; std::uint32_t other = 0; };
    void RefreshContactCache();
    void UpdateThermal(double dtSim);
    void UpdateContactHeat();        // [stage9-char] per-contact hotness for the char shader
    void UpdateEmbers(double dtSim);
    void EnrollLog(std::uint32_t id);
    void EnrollHearthLogs();
    void ConsumeLog(std::uint32_t id);
    void SyncBurnShapes();           // [stage8-burnfix] per-log burn -> Jolt hull deformation
    bool TryRekindle();
    void UpdateFireRoots();          // [stage4-contactfire] real Jolt contacts -> flame tongues
    void UpdateFlames(float dtSim);
    void UpdatePhase();
    void BuildContacts(std::uint32_t id, DirectX::XMFLOAT4* out) const;
    void ApplyHeld();
    void RebuildAimQuat();

    std::unique_ptr<firelight::stage4::World> world_;
    ThermalParams tp_;
    std::vector<SimBody> thermal_;
    std::vector<Flame> flames_;
    std::vector<FireRoot> fireRoots_;   // [stage4-contactfire] contact-rooted tongues (<= kFinalMaxFireRoots packed)
    int fireRootPatchCount_ = 0;
    int fireRootCandCount_ = 0;
    std::vector<CachedContact> contactCache_[16];
    std::vector<CachedContact> rootCache_[16];   // [stage4-contactfire] fuller manifold for flame tongues (thermal timing untouched)
    int noContactSteps_[16] = {};   // active-without-contact grace counter (0.25 s)
    std::uint64_t shapeRevSeen_[16] = {};   // [stage8-burnfix] last Jolt hull revision consumed per log
    Lcg rng_{1u};
    float seed_ = 7.0f;
    double flameAcc_ = 0.0;
    double accum_ = 0.0;
    double burnTime_ = 0.0;
    double burnScale_ = 1.0;       // [stage7-core] FIRELIGHT_BURN_SCALE (default 1.0)
    Phase phase_ = Phase::Gathering;
    std::uint32_t heldId_ = 0;
    firelight::stage4::Quat aimQuat_{};
    firelight::stage4::Quat pickupQuat_{};
    float aimYawDeg_ = 0.0f;      // accumulated yaw about world +Y since pickup (degrees)
    float aimPitchDeg_ = 0.0f;    // accumulated pitch about the camera-right axis, clamped ±65 deg
    float aimX_ = kAimDefaultX, aimZ_ = kAimDefaultZ;
    float camRight_[3] = { 0.997564f, 0.0f, -0.069756f };   // camera azimuth 4 deg (renderer)
    bool burning_[16] = {};
    bool fireRefValid_ = false;
    firelight::stage4::Vec3 fireRef_{};
    ActionInfo last_;
};

} // namespace finalgame

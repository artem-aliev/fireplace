// Firelight Stage IV -- true 3D rigid-body firewood simulation.
//
// Backend: JoltPhysics 5.3.0 (MIT), convex-hull rigid bodies inscribed in
// tapered cylinders (20 facets per end ring), linear-cast continuous collision
// detection, deterministic fixed-step solver.
//
// World space: metres, +Y up, the camera is on the +Z side looking toward -Z.
// Each log's local +Y axis runs from its butt (-Y, buttRadius) to its tip (+Y,
// tipRadius).  LogPose::position is the local shape origin (mid-point between
// the two end planes), while linearVelocity is the velocity of the centre of
// mass.  The two differ by a few millimetres for a tapered log because Jolt
// correctly shifts the centre of mass toward the wider butt.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace firelight::stage4 {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

// Unit quaternion (x, y, z, w), body-to-world, right-handed, counter-clockwise
// rotations when looking down the positive rotation axis toward the origin.
struct Quat {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float w = 1.0f;
};

// All identifiers >= kStaticBodyIdBase belong to static scene geometry.
inline constexpr std::uint32_t kStaticBodyIdBase = 1000;

struct LogSpec {
    float buttRadius = 0.061f;   // radius at local -Y
    float tipRadius = 0.055f;    // radius at local +Y
    float halfLength = 0.205f;   // half distance between the two end planes
    float density = 560.0f;      // kg / m^3 (seasoned split hardwood)
    float friction = 0.68f;      // Coulomb coefficient, combined as sqrt(f1*f2)
    float restitution = 0.02f;   // low bounce, combined as max(e1, e2)
};

struct StaticBox {
    std::uint32_t id = 0;
    Vec3 min;
    Vec3 max;
    std::string label;
};

struct LogPose {
    std::uint32_t id = 0;
    std::string label;
    Vec3 position;              // local shape origin (mid-length)
    Quat orientation;           // body -> world
    Vec3 linearVelocity;        // m/s at the centre of mass
    Vec3 angularVelocity;       // rad/s in world space
    float halfLength = 0.0f;    // ORIGINAL (unburned) half length of the log spec
    float buttRadius = 0.0f;    // ORIGINAL (unburned) butt radius
    float tipRadius = 0.0f;     // ORIGINAL (unburned) tip radius
    float mass = 0.0f;
    float volume = 0.0f;
    // [stage8-burnfix] Burn deformation currently APPLIED to both the visible
    // mesh and the Jolt convex hull.  They use the same body-local transform
    // about pose.position: local Y (long axis) * axialScale, local X/Z * radialScale.
    // The effective (rendered / collided) dimensions are
    //   halfLength * axialScale, buttRadius * radialScale, tipRadius * radialScale.
    // [stage8-jitterfix] The applied scale is a staircase: it only ever equals
    // one of the kBurnStageCount discrete stage shapes (and the renderer reads
    // exactly these applied values, so geometry never diverges from the hull).
    // Defaults are 1.0, so every pre-existing caller sees the unburned log.
    float axialScale = 1.0f;
    float radialScale = 1.0f;
    float burnDeform = 0.0f;    // consumed progress 0..1 the applied shape corresponds to
    // Stage V: 0 quarter oak, 1 quarter ash, 2 half birch, 3 kindling birch.
    // Chosen once per body id by the weighted deterministic splitwood hash.
    int meshVariant = -1;
    bool held = false;          // removed from the solver while the player holds it
    bool inWorld = false;       // body is currently inserted in Jolt's PhysicsSystem
    bool sleeping = false;      // in-world and asleep
};

// [stage8-burnfix] One deterministic burn-deformation state, shared by the
// Jolt hull rebuild and the renderer (which reads LogPose::axialScale /
// radialScale).  `consumed` is the per-log normalized burn progress 0..1.
// Continuous reference curve (k = t^0.85): axial = 1 - 0.58 k, radial = 1 - 0.70 k
//   t=0.25 -> axial 0.84, radial 0.80     t=0.50 -> 0.71 / 0.65
//   t=0.75 -> 0.56 / 0.48                 t=1.00 -> 0.42 / 0.30 (low coal lump)
//
// [stage8-jitterfix] The game never applies that continuous curve every frame.
// Rebuilding a Jolt hull invalidates its contact cache, changes the mass and
// wakes the body (and, through contacts, the bodies resting on it); doing that
// every ~3 s (or every few fixed steps at 24x burn speed) keeps the whole pile
// in a permanent wake/settle cycle: the "micro tremble".  Instead burn
// deformation is STAGED: the curve is quantised into kBurnStageCount equal
// steps (radial step 0.70/N, axial step 0.58/N), the applied collider+visual
// shape is HELD constant between stage thresholds (tens of seconds of real
// time at the production 600 s burn), and the next stage is applied with one
// rebuild only when the body is asleep (or when a continuously moving body has
// fallen kBurnMaxPendingStages stages behind, which bounds staleness).  After
// that single rebuild gravity settles the body on the new hull; if nothing
// lost support it goes straight back to sleep.  No pose is written by code.
struct BurnDeform {
    float axialScale = 1.0f;
    float radialScale = 1.0f;
};

// [stage8-jitterfix] Number of discrete burn-collapse stages (0 = pristine ...
// kBurnStageCount = fully consumed coal lump).  Stage k has
//   axialScale  = 1 - 0.58 * k / N
//   radialScale = 1 - 0.70 * k / N
// i.e. every stage moves both applied scales by the same small amount
// (2.9 % axial, 3.5 % radial for N = 20).
inline constexpr int kBurnStageCount = 20;
// A body that never sleeps (rolling, sliding, falling) is not reshaped more
// often than this many stages behind the requested burn; asleep bodies are
// always brought to the requested stage at the next step boundary.
inline constexpr int kBurnMaxPendingStages = 2;

// One contact point for the most recently completed fixed step.
//
// normal points from bodyA to bodyB (Jolt's body order).  A normal impulse of
// magnitude `impulse` pushes bodyB along +normal and bodyA along -normal.
// `impulse` is Jolt's EstimateCollisionResponse() prediction at contact
// detection time, not the solver's exact per-point Lagrange multiplier.  Jolt
// documents the estimate as accurate for two-body collisions and approximate
// when more than two bodies collide simultaneously.
struct Contact {
    std::uint32_t bodyA = 0;
    std::uint32_t bodyB = 0;
    Vec3 point;                 // mid-point between the two surface contacts
    Vec3 normal;                // unit vector, from bodyA toward bodyB
    float penetration = 0.0f;   // metres; negative means speculative contact
    float impulse = 0.0f;       // estimated normal impulse, N*s
    float frictionImpulse = 0.0f; // magnitude of estimated tangent impulses, N*s
    bool persisted = false;     // false = newly added this step
};

struct StepStats {
    std::uint64_t stepIndex = 0;
    std::uint32_t inWorldLogs = 0;
    std::uint32_t activeLogs = 0;
    std::uint32_t sleepingLogs = 0;
    std::uint32_t heldLogs = 0;
    std::uint32_t contactPoints = 0;
};

// Geometry defaults match the Stage IV layout described in the report:
// raised hearth in the middle, right-side display rack beyond its right cheek,
// parallel spare logs with their axes toward the camera (+Z).
struct WorldConfig {
    float gravity = 9.81f;
    float fixedDt = 1.0f / 60.0f;

    // Material defaults applied to static scene geometry.  Logs carry their own
    // values from LogSpec; Jolt combines friction as sqrt(f1*f2), restitution
    // as max(e1,e2).
    float friction = 0.68f;
    float restitution = 0.02f;
    float linearDamping = 0.02f;
    float angularDamping = 0.06f;
    float convexRadius = 0.001f;
    // Tapered log collision hull: a convex polytope inscribed in the exact
    // frustum with hullSides vertices per end ring.  Faceted hulls produce
    // stable multi-point stacking manifolds; 20 sides is visually round at
    // this scale (max radial error < 0.8 mm).
    int hullSides = 20;

    // Solver tuning for ~6 cm radius logs.
    float penetrationSlop = 0.0015f;
    float speculativeDistance = 0.008f;
    int velocityIterations = 16;
    int positionIterations = 4;
    float minVelocityForRestitution = 0.35f;
    float timeBeforeSleep = 0.55f;
    float sleepPointSpeed = 0.02f;
    bool allowSleeping = true;
    bool enableCCD = true;

    // Total worker count including the calling thread.  0 = min(4, hw).
    int workerThreads = 4;

    // Pickup applies R_y(yawJitter in [-jitterDegrees, +jitterDegrees]) to the
    // chosen aim orientation.  The yaw is drawn deterministically from
    // splitmix64(jitterSeed, pickupSerial, logId).
    float jitterDegrees = 10.0f;
    std::uint64_t jitterSeed = 417ull;

    // Release guards: rejected (with lastError()) instead of injecting extreme
    // velocities that no longer represent a hand toss.
    float maxThrowLinearSpeed = 16.0f;
    float maxThrowAngularSpeed = 20.0f;
    float maxBodyLinearSpeed = 80.0f;
    float maxBodyAngularSpeed = 60.0f;

    // Scene geometry (metres).
    float floorY = 0.0f;
    float roomHalfWidth = 2.20f;
    float roomHalfDepth = 2.00f;
    float roomWallHeight = 2.40f;

    float hearthHalfWidth = 0.46f;
    float hearthBackZ = -0.42f;
    float hearthFrontZ = 0.32f;
    float hearthFloorY = 0.06f;
    float wallThickness = 0.08f;
    float wallTopY = 0.92f;

    float rackCenterX = 1.10f;
    float rackHalfWidth = 0.312f;
    float rackShelfY = 0.24f;
    float rackShelfThickness = 0.035f;
    float rackBackZ = -0.22f;
    float rackFrontZ = 0.25f;
    float rackBoardThickness = 0.025f;
    float rackSideHeight = 0.36f;
    float rackBackHeight = 0.36f;
    float rackLipHeight = 0.035f;
    // [stage5-splitwood] Three-tier display rack.  The original close-packed
    // cylinders needed only one shelf; split wedges are asymmetric and cannot
    // form stable round-log grooves, so each row gets a real supporting slat.
    float rackRowPitch = 0.1065f;
    float rackTierThickness = 0.012f;
};

// Owns one deterministic Jolt PhysicsSystem with 15 tapered logs
// (12 dynamic spare logs on the right rack + 3 logs in the hearth) and 14
// static colliders.  All methods are main-thread only and non-throwing in use;
// invalid input sets lastError() and returns false.
class World {
public:
    explicit World(const WorldConfig& config = {});
    ~World();

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    bool valid() const noexcept;
    const std::string& lastError() const noexcept;
    const WorldConfig& config() const noexcept;
    const char* engineName() const noexcept;

    std::size_t logCount() const noexcept;
    const std::vector<std::uint32_t>& logIds() const noexcept;
    bool hasLog(std::uint32_t logId) const noexcept;
    const std::vector<StaticBox>& staticBoxes() const noexcept;

    // Front/top spare log (highest rack row, largest current Z among that row).
    std::uint32_t suggestPickLog() const noexcept;

    bool queryLogPose(std::uint32_t logId, LogPose& out) const noexcept;
    LogPose logPose(std::uint32_t logId) const;
    std::vector<LogPose> allPoses() const;
    std::vector<Contact> contacts() const;
    StepStats lastStepStats() const noexcept;
    std::uint64_t stepIndex() const noexcept;
    double timeSeconds() const noexcept;
    std::uint64_t pickupSerial() const noexcept;

    // True when there is no held log and every log is in the world and asleep.
    bool allLogsSleeping() const noexcept;
    bool isHeld(std::uint32_t logId) const noexcept;
    // Yaw in radians applied to the held log's aim orientation; 0 if not held.
    float heldJitterYaw(std::uint32_t logId) const noexcept;

    // ---- [stage8-burnfix / stage8-jitterfix] collision/visual burn deformation --
    // Continuous reference curve for consumed progress t (0..1).  This is the
    // curve the stages quantise; it is NOT directly applied to a body.
    static BurnDeform burnDeformFor(float consumed) noexcept;
    // [stage8-jitterfix] Staged deformation actually used by Jolt and the
    // renderer: stage = floor(N * t^0.85) clamped to 0..N; stage k's shape is
    // burnDeformForStage(k), its combustion progress burnStageProgress(k).
    static int burnStageFor(float consumed) noexcept;
    static BurnDeform burnDeformForStage(int stage) noexcept;
    static float burnStageProgress(int stage) noexcept;

    // Request the burn deformation for one log.  `consumed` is clamped to 0..1
    // (non-finite input / unknown id is rejected with lastError()).  The Jolt
    // convex hull is rebuilt from the SAME split-mesh extreme vertices and the
    // SAME axial/radial scale that the vertex shader applies to the visible
    // mesh, about the same body-local origin: the collider stays a close
    // envelope of what is drawn.  The body keeps its world pose; only the shape,
    // volume-derived mass and inertia change, so gravity settles it naturally.
    //
    // [stage8-jitterfix] Staged / hysteretic policy (monotone collapse):
    //  * the target is the stage burnStageFor(consumed); stages never go back;
    //  * an applied stage is HELD until the target reaches the next stage;
    //  * the next stage is rebuilt only when the body is asleep, or when an
    //    in-world body's target is already kBurnMaxPendingStages ahead (or the
    //    final t == 1 consumption, applied immediately);
    //  * one rebuild changes the hull, volume-derived mass/inertia and wakes
    //    only this body; Jolt's own contact processing wakes the bodies that
    //    really rest on it while it settles.  No sphere-of-influence wake.
    bool setLogBurn(std::uint32_t logId, float consumed);

    // Applied deformation state / monotone rebuild counter (bumped whenever
    // the Jolt shape was really replaced).
    float logBurnApplied(std::uint32_t logId) const noexcept;
    int logBurnStage(std::uint32_t logId) const noexcept;            // stage currently applied
    float logBurnRequested(std::uint32_t logId) const noexcept;      // latest request (0..1)
    std::uint64_t logShapeRevision(std::uint32_t logId) const noexcept;
    // World-space AABB of the live Jolt collision shape (after any burn shrink).
    bool logColliderBounds(std::uint32_t logId, Vec3& outMin, Vec3& outMax) const noexcept;
    // Hull geometry metrics of the live collision shape.
    bool logColliderMetrics(std::uint32_t logId, float& outVolume, float& outMass) const noexcept;

    // Advance exactly one fixedDt.  Contacts() afterwards describes contacts
    // observed by the solver during this step (sorted deterministically).
    bool step();

    // Remove a log from the solver and enter held/toss aiming state.  The
    // body is parked at its current pose; while held it is not in the
    // broadphase and can neither collide with nor push anything.  The first
    // call for a pickup draws the deterministic yaw jitter.
    bool pickup(std::uint32_t logId);

    // Update the held log's pose without stepping it through physics.  The
    // solver pose is R_y(heldJitterYaw) * aimOrientation.  aimOrientation is
    // normalized; a zero/non-finite quaternion is rejected.
    bool updateHeld(std::uint32_t logId, Vec3 position, Quat aimOrientation);

    // Re-insert the held log at its held pose with the supplied velocities.
    // The log keeps LinearCast CCD and gyroscopic torque for its whole life.
    bool releaseHeld(std::uint32_t logId, Vec3 linearVelocity, Vec3 angularVelocity);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    WorldConfig config_;
    std::string error_;
    std::vector<std::uint32_t> noIds_;
    std::vector<StaticBox> noBoxes_;
};

} // namespace firelight::stage4

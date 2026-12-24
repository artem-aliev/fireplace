// Firelight 3D -- true 3D rigid-body firewood simulation.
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

namespace firelight::world {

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
    // [burn geometry] Burn deformation currently APPLIED to both the visible
    // mesh and the Jolt convex hull.  They use the same body-local transform
    // about pose.position: local Y (long axis) * axialScale, local X/Z * radialScale.
    // The effective (rendered / collided) dimensions are
    //   halfLength * axialScale, buttRadius * radialScale, tipRadius * radialScale.
    // [jitter audit] The applied scale is a staircase: it only ever equals
    // one of the kBurnStageCount discrete stage shapes (and the renderer reads
    // exactly these applied values, so geometry never diverges from the hull).
    // Defaults are 1.0, so every pre-existing caller sees the unburned log.
    float axialScale = 1.0f;
    float radialScale = 1.0f;
    float burnDeform = 0.0f;    // consumed progress 0..1 the applied shape corresponds to
    // earlier: 0 quarter oak, 1 quarter ash, 2 half birch, 3 kindling birch.
    // Chosen once per body id by the weighted deterministic splitwood hash.
    int meshVariant = -1;
    bool held = false;          // removed from the solver while the player holds it
    bool inWorld = false;       // body is currently inserted in Jolt's PhysicsSystem
    bool sleeping = false;      // in-world and asleep
};

// [burn geometry] One deterministic burn-deformation state, shared by the
// Jolt hull rebuild and the renderer (which reads LogPose::axialScale /
// radialScale).  `consumed` is the per-log normalized burn progress 0..1.
// Continuous reference curve (k = t^0.85): axial = 1 - 0.58 k,
// radial = 1 - 0.70 k + 0.26 k^2
//   t=0.25 (k=.308) -> axial 0.821, radial 0.809   t=0.50 (k=.554) -> 0.679 / 0.692
//   t=0.75 (k=.783) -> 0.546 / 0.611               t=1.00 -> 0.420 / 0.560 (fat cinder)
// [coals] The axial shrink is unchanged from v0.2 and the early radial shrink
// (0.70 k) is unchanged too, so the validated early/mid burn contacts are kept.
// Only the late term is new: +0.26 k^2 returns some of the radial loss late in
// the burn (terminal radialScale 0.56 instead of 0.30).  The consumed wedge is
// no longer a thin flat sliver: terminal hull volume is 0.42 * 0.56^2 = 0.1316
// of pristine (was 0.0378, 3.48x).  Jolt rebuilds the hull from the SAME scaled
// mesh vertices, mass/inertia follow the remaining hull exactly as before, and
// there is no separate renderer-only curve.
//
// [jitter audit] The game never applies that continuous curve every frame.
// Rebuilding a Jolt hull invalidates its contact cache, changes the mass and
// wakes the body (and, through contacts, the bodies resting on it); doing that
// every ~3 s (or every few fixed steps at 24x burn speed) keeps the whole pile
// in a permanent wake/settle cycle: the "micro tremble".  Instead burn
// deformation is STAGED: the curve is quantised into kBurnStageCount equal
// steps (radial step kBurnRadialShrink/N, axial step kBurnAxialShrink/N), the applied collider+visual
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

// [jitter audit] Number of discrete burn-collapse stages (0 = pristine ...
// kBurnStageCount = fully consumed coal lump).  With f = k / N, stage k has
//   axialScale  = 1 - kBurnAxialShrink * f
//   radialScale = 1 - kBurnRadialShrink * f + kBurnRadialRecover * f^2
// i.e. the applied shape is the continuous curve sampled at f; it is strictly
// decreasing stage to stage (axial -0.58/N, radial -(0.70 - 2*0.26 f)/N).
inline constexpr int kBurnStageCount = 20;
// [stage12-coals] Single source of truth for the burn shrink curve.  Both the
// continuous reference (burnDeformFor) and the discrete applied stages
// (burnDeformForStage) read these; VSMain consumes the resulting effective
// bodyDims, so the drawn mesh and the Jolt hull cannot diverge.
inline constexpr float kBurnAxialShrink = 0.58f;
inline constexpr float kBurnRadialShrink = 0.70f;   // early curve unchanged (v0.2)
inline constexpr float kBurnRadialRecover = 0.26f; // +0.26 f^2 -> terminal radialScale 0.56 (stage 12)
// A body that never sleeps (rolling, sliding, falling) is not reshaped more
// often than this many stages behind the requested burn; asleep bodies are
// always brought to the requested stage at the next step boundary.
inline constexpr int kBurnMaxPendingStages = 2;

// [collapse] Burn-dependent CONTACT MATERIAL of one log.
//
// burn-geometry gave every log one constant material for its whole life
// (restitution 0.02, friction 0.68, linear/angular damping 0.02/0.06,
// max linear/angular speed 80/60).  A fresh log dropped onto a late-burn pile
// therefore hit 5 %-mass coal clods with the same 2 % elastic response as a
// fresh log on stone: the heavy log wedged the light clods out and they were
// flung (measured: up to 1.1 m/s upward, 66 mm rise).  As a log chars into
// embers its contact response must get MORE inelastic and MORE damped:
//
//   u = stage / kBurnStageCount                (applied stage, 0 = wood, 1 = coal)
//   restitution    = restitution0 * (1-u)^2    (0.02 -> 0 : char has no bounce)
//   friction       = f0 + (0.95 - f0) * u^2    (0.68 -> 0.95 : rough, grippy char)
//   linearDamping  = d0 + (1.50 - d0) * u^3    (0.02 -> 1.50)
//   angularDamping = a0 + (4.00 - a0) * u^3    (0.06 -> 4.00)
//   max linear speed  : 80 m/s -> 1.2 m/s    (smoothstep over u = 0.6..1)
//   max angular speed : 60 rad/s -> 6 rad/s  (same ramp)
//
// Restitution is additionally combined as MIN(e1, e2) instead of Jolt's
// default MAX: a fresh log (0.02) landing on coal (0.0) gets a 0.0 pair, so the
// newer body can no longer re-introduce elasticity into the contact.  Fresh
// wood on stone stays exactly 0.02, and the wood-on-wood combine keeps its
// previous result for all fresh bodies.
//
// The material is a pure function of the APPLIED stage and is written into the
// live Jolt body inside the SAME body lock / step as the staged SetShape
// rebuild.  Nothing is written between stages and no body is activated by a
// material change on its own (BodyInterface::SetRestitution/SetFriction only
// take the body write lock; MotionProperties damping/caps are plain fields).
//
// At the final stage (t == 1, consumed coal lump) the lump is additionally
// FUSED into the ember/ash bed once it is asleep and its cached contacts show
// real support from static scene geometry or from an already fused lump: the
// Jolt body is switched to EMotionType::Static (zero velocity, still the same
// convex hull collider), so a later refuel log rests on a real, unmoving coal
// surface instead of punting a 50 g rigid lump around.  A consumed lump that
// is asleep on top of a still-burning log is NOT fused until it is anchored
// (directly or through another fused lump) to the hearth, so it cannot float
// while its support keeps burning down.
struct BurnMaterial {
    float restitution = 0.02f;        // Jolt Body::Get/SetRestitution
    float friction = 0.68f;           // Jolt Body::Get/SetFriction
    float linearDamping = 0.02f;      // Jolt MotionProperties
    float angularDamping = 0.06f;     // Jolt MotionProperties
    float maxLinearVelocity = 80.0f;  // Jolt MotionProperties (m/s)
    float maxAngularVelocity = 60.0f; // Jolt MotionProperties (rad/s)
};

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

// Geometry defaults match the 3D layout described in the report:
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

    // [stage14 wood niche] The twelve spares live on three thick shelves inside
    // an arched wall niche to the right of the fireplace (env_render.hlsl).
    // There is no cabinet: the static colliders are only the three horizontal
    // shelf slabs (ids 1010 / 1015 / 1016), no side/back/lip boards or legs.
    //   niche opening : x 0.630..1.590, y 0.000..0.580 (same sill/crown as the
    //                   firebox), arched soffit, back wall z = -0.520
    //   shelves       : x 0.710..1.510, z -0.520..-0.020, tops 0.190 / 0.3255 /
    //                   0.4605, thickness 0.042 / 0.035 / 0.035
    //   spares        : three rows of 5 / 4 / 3 split wedges, long axis +Z,
    //                   resting ~0.5 mm above their shelf, fully inside the niche.
    float rackCenterX = 1.11f;
    float rackHalfWidth = 0.40f;
    float rackShelfY = 0.19f;
    float rackShelfThickness = 0.042f;
    float rackBackZ = -0.52f;            // rear edge of the shelf slabs / niche back wall
    float rackFrontZ = -0.02f;           // front edge of the shelf slabs
    // Legacy cabinet fields: still validated for configuration compatibility but
    // no longer emitted as colliders (kept positive so old configs stay valid).
    float rackBoardThickness = 0.025f;
    float rackSideHeight = 0.36f;
    float rackBackHeight = 0.36f;
    float rackLipHeight = 0.035f;
    // [splitwood] Three rows on three separate shelves.  Split wedges are
    // asymmetric and cannot form stable round-log grooves, so each row has its
    // own support.  The taller pitch leaves ~3.5 cm of open shadow between rows
    // and ~6 cm of air between the top logs and the niche crown.
    float rackRowPitch = 0.135f;
    float rackTierThickness = 0.035f;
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

    // ---- [burn geometry / jitter audit] collision/visual burn deformation --
    // Continuous reference curve for consumed progress t (0..1).  This is the
    // curve the stages quantise; it is NOT directly applied to a body.
    static BurnDeform burnDeformFor(float consumed) noexcept;
    // [jitter audit] Staged deformation actually used by Jolt and the
    // renderer: stage = floor(N * t^0.85) clamped to 0..N; stage k's shape is
    // burnDeformForStage(k), its combustion progress burnStageProgress(k).
    static int burnStageFor(float consumed) noexcept;
    static BurnDeform burnDeformForStage(int stage) noexcept;
    static float burnStageProgress(int stage) noexcept;

    // [collapse] Contact material policy for an APPLIED burn stage
    // (WorldConfig defaults: restitution 0.02, friction 0.68, damping 0.02/0.06,
    // speed caps 80 m/s / 60 rad/s).  Stage 0 returns exactly those fresh-wood
    // values; stage kBurnStageCount returns the fully inelastic, heavily damped
    // ember values documented at BurnMaterial.  Pure function, no state.
    static BurnMaterial burnMaterialForStage(int stage) noexcept;
    // Live Jolt body values of one log (what the solver will really use):
    // restitution/friction from Body, damping/caps from MotionProperties.
    bool logMaterial(std::uint32_t logId, BurnMaterial& out) const noexcept;
    // True once a consumed (stage kBurnStageCount) lump has been fused into
    // the ash bed: its Jolt body is Static and no longer moves.
    bool logIsFused(std::uint32_t logId) const noexcept;
    std::uint32_t fusedLogCount() const noexcept;

    // Request the burn deformation for one log.  `consumed` is clamped to 0..1
    // (non-finite input / unknown id is rejected with lastError()).  The Jolt
    // convex hull is rebuilt from the SAME split-mesh extreme vertices and the
    // SAME axial/radial scale that the vertex shader applies to the visible
    // mesh, about the same body-local origin: the collider stays a close
    // envelope of what is drawn.  The body keeps its world pose; only the shape,
    // volume-derived mass and inertia change, so gravity settles it naturally.
    //
    // [jitter audit] Staged / hysteretic policy (monotone collapse):
    //  * the target is the stage burnStageFor(consumed); stages never go back;
    //  * an applied stage is HELD until the target reaches the next stage;
    //  * the next stage is rebuilt only when the body is asleep, or when an
    //    in-world body's target is already kBurnMaxPendingStages ahead (or the
    //    final t == 1 consumption, applied immediately);
    //  * applyWhileAwake is the explicit exception used by the session's shared
    //    collapse waves: at a wave boundary EVERY burning log snaps to its own
    //    current target stage in the same fixed step, even a body that is still
    //    settling from the previous wave.  Without it, a single awake body
    //    would defer its rebuild to a later step and split the wave into new,
    //    desynchronised wake pulses.  Normal callers keep the default (false)
    //    and therefore the hysteretic staged policy above;
    //  * one rebuild changes the hull, volume-derived mass/inertia and wakes
    //    only this body; Jolt's own contact processing wakes the bodies that
    //    really rest on it while it settles.  No sphere-of-influence wake.
    bool setLogBurn(std::uint32_t logId, float consumed, bool applyWhileAwake = false);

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

    // ---- [gameplay] R-refill + point-select support ------------------------
    // Return one rack-origin log (id 1..12) to its ORIGINAL default rack slot as
    // a pristine, full-size, dynamic, in-world body: convex hull, mass, inertia
    // and contact material are rebuilt for burn stage 0, the pose is the
    // canonical def pose/orientation, linear+angular velocity are zero, the burn
    // request is 0 and the body is activated.  Id, rack tag, rack row and mesh
    // variant never change, so the log is a normal pickable spare again.
    // refusals: unknown id, id >= 13 (not a rack slot), or a held log.
    //
    // The GameSession decides WHEN this is allowed (only spent/consumed logs or
    // fresh strays, never a burning member).  So that the world stays coherent:
    //  * every fused ember lump is released to Dynamic and activated (each one
    //    re-fuses once it is asleep + anchored again), and every other in-world
    //    dynamic log is activated, so anything that was resting on the recycled
    //    body drops under real gravity in Jolt and re-settles instead of
    //    hovering on a stale support;
    //  * the recycled log's shape revision is bumped (monotone counter);
    //  * no other log's pose, hull, mass or burn progress is written.
    // Not re-entrant with a held log: callers release/refill around it.
    bool respawnRackLog(std::uint32_t logId);

    // Exact ray cast against one log's LIVE Jolt convex hull (the same hull the
    // renderer draws: pristine or burn-scaled, at its current Jolt pose).
    // `rayOrigin` is in world metres; `rayDirection` is a world-space vector
    // whose length is the maximum distance to test (need not be normalised).
    // On a hit returns true and the distance from the origin in `outDistance`.
    // Never mutates the world; unknown ids / non-finite input return false.
    bool raycastLog(std::uint32_t logId, Vec3 rayOrigin, Vec3 rayDirection, float &outDistance) const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    WorldConfig config_;
    std::string error_;
    std::vector<std::uint32_t> noIds_;
    std::vector<StaticBox> noBoxes_;
};

} // namespace firelight::world

#include "stage4_physics.h"
#include "splitwood_collision.h"

#include <Jolt/Jolt.h>
#include <Jolt/RegisterTypes.h>
#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/Body.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyInterface.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Body/MotionProperties.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/EstimateCollisionResponse.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/Shape.h>
#include <Jolt/Physics/Collision/Shape/TaperedCylinderShape.h>
#include <Jolt/Physics/PhysicsSettings.h>
#include <Jolt/Physics/PhysicsSystem.h>

JPH_SUPPRESS_WARNINGS

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <limits>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <utility>

namespace firelight::world {
namespace {

using namespace JPH;

constexpr float kPi = 3.14159265358979323846f;
constexpr float kHalfPi = kPi * 0.5f;
constexpr int kMaxBodies = 128;
constexpr int kMaxBodyPairs = 1024;
constexpr int kMaxContactConstraints = 1024;
// [jitter audit] Staged/hysteretic burn deformation policy lives in
// stage4_physics.h (kBurnStageCount, kBurnMaxPendingStages) and World::setLogBurn.
// kShapeNeverBuilt only marks "no shape replaced yet" in the per-log record.
constexpr std::uint64_t kShapeNeverBuilt = std::numeric_limits<std::uint64_t>::max();

// [collapse] Ember/char material at the final stage (applied stage 20).
// Values chosen for charred wood -> porous coal: friction ~0.95 (rough char on
// char / stone), internal damping that kills a clod's residual roll in a few
// tenths of a second, and a speed ceiling that keeps a squeezed crumb from
// being catapulted.  The energy that cannot go into rigid-body velocity is
// what crumbles the clod in reality (we do not simulate fracture).
constexpr float kEmberFriction = 0.95f;
constexpr float kEmberLinearDamping = 1.50f;
constexpr float kEmberAngularDamping = 4.00f;
constexpr float kEmberMaxLinearSpeed = 1.2f;
constexpr float kEmberMaxAngularSpeed = 6.0f;
// [collapse] First applied stage whose at-rest, hearth-anchored clods
// are fused into the ash bed.  Stage 18 is reached at ~485 s of the 600 s burn
// (visually: thin glowing ember/coal clods).  The clod is unfused again for the
// duration of each later staged hull rebuild so it can follow the shrinking
// hull down under gravity, then re-fuses as soon as it is asleep and anchored.
constexpr int kEmberFuseMinStage = 18;
// [collapse] First applied stage at which the burning material starts to
// depart from the fresh-wood values (stage 10 = halfway through the 600 s burn,
// ~217 s).  Stages 0..10 return the stage-8 material bit-exactly, so the whole
// pile physics before the onset is unchanged from jitter audit.
constexpr int kEmberMaterialOnsetStage = 10;

// [soft ash] The ash-covered support surfaces (room floor 1001 and the raised
// hearth slab 1005) absorb a landing instead of bouncing it back.  Their
// restitution is zero and the existing MIN restitution combine therefore makes
// every log/ash contact perfectly inelastic; the wood/wall/rack values keep
// their original cfg material.  Friction is left at cfg.friction so settled
// piles and the scripted throws keep their established geometry.
// The solver alone still returns a small separating velocity from penetration
// recovery and leaves tangential/angular chatter.  After each physics step the
// active body that was in a real contact with an ash support (1001/1005) or
// with an ember/ash log (applied stage >= kEmberFuseMinStage) has:
//   * its UPWARD normal velocity scaled by kAshUpwardVelocityRetain (rebound
//     absorption).  Downward velocity is NOT touched, so gravity keeps seating
//     a log on the ash: this can never suspend it above the floor;
//   * tangential velocity and angular velocity scaled down by the two factors
//     below (contact friction/damping of soft ash).
// No position is moved and no body is frozen or put to sleep by this code:
// Jolt's own sleep rule still decides when a body is at rest, and a body with
// no ash contact is not touched at all.  An ash contact exists only while the
// listener reports that pair; sleeping bodies are already at rest
// and are skipped.
constexpr std::uint32_t kAshRoomFloorId = 1001;
constexpr std::uint32_t kAshHearthSlabId = 1005;
constexpr float kSoftAshRestitution = 0.0f;
constexpr float kAshUpwardVelocityRetain = 0.10f;
constexpr float kAshTangentialVelocityRetain = 0.80f;
// [v0.4 merge] 0.75 (stability branch, old cabinet rack) -> 0.70 with the niche
// shelves/rack layout.  The moved-rack world lands the three scripted throws
// differently under soft ash; at 0.75 the third impact rolled hearth log 14 to
// z=0.161 (outside the ignition zone, 5 burning members).  Slightly stronger
// angular contact damping keeps all six logs in the hearth and passes the
// unmodified shared-wave jitter/fire gates and the soft-ash drop gate.  See
// reports/stage14-final/REPORT.md for the measured before/after.
constexpr float kAshAngularVelocityRetain = 0.70f;

// Jolt default restitution combine is max(e1, e2); with a stage-dependent
// restitution that would let a fresh log (0.02) or the static stone (0.02)
// re-introduce elasticity into every contact with a coal lump (0.0).  MIN
// makes the more charred body decisive.  Fresh-fresh pairs keep 0.02.
float CombineRestitutionMin(const Body &inBody1, const SubShapeID &, const Body &inBody2, const SubShapeID &)
{
    return std::max(0.0f, std::min(inBody1.GetRestitution(), inBody2.GetRestitution()));
}

// Smoothstep helper for the late-stage speed ceiling (0 below edge0, 1 at edge1).
float smoothStep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Pure material policy for one APPLIED burn stage, based on the world's fresh
// material defaults.  u=0 (fresh wood) reproduces them bit-exactly; the curves
// blend to the ember values at u=1.
BurnMaterial burnMaterialPolicy(const WorldConfig &cfg, int stage)
{
    const int s = stage < 0 ? 0 : (stage > kBurnStageCount ? kBurnStageCount : stage);
    const float u = static_cast<float>(s) / static_cast<float>(kBurnStageCount);
    BurnMaterial m;
    // The first half of the burn (wood logs, stages 0..kEmberMaterialOnsetStage)
    // keeps the stage-8 material values BIT-EXACTLY: early staged collapses are
    // then identical to jitter audit (its jitter telemetry is reproduced
    // up to the onset).  The char -> ember material transition runs over the
    // second half, t = 0 at the onset stage, t = 1 at the final coal lump.
    const float t = static_cast<float>(s - kEmberMaterialOnsetStage) /
                    static_cast<float>(kBurnStageCount - kEmberMaterialOnsetStage);
    const float tc = std::clamp(t, 0.0f, 1.0f);
    const float dry = 1.0f - tc;
    m.restitution = std::max(0.0f, cfg.restitution) * dry * dry;
    m.friction = cfg.friction + (std::max(cfg.friction, kEmberFriction) - cfg.friction) * tc * tc;
    m.linearDamping = cfg.linearDamping + (std::max(cfg.linearDamping, kEmberLinearDamping) - cfg.linearDamping) * tc * tc * tc;
    m.angularDamping = cfg.angularDamping + (std::max(cfg.angularDamping, kEmberAngularDamping) - cfg.angularDamping) * tc * tc * tc;
    // Late-stage speed ceiling: no effect until t = 0.75 (stage 17..18), then
    // ramps smoothly to the ember ceiling; it bounds a squeezed crumb's escape
    // speed without limiting a log's normal gravity settling.
    const float sstep = smoothStep(0.75f, 1.0f, tc);
    const float linCap = std::min(cfg.maxBodyLinearSpeed, kEmberMaxLinearSpeed);
    m.maxLinearVelocity = cfg.maxBodyLinearSpeed + (linCap - cfg.maxBodyLinearSpeed) * sstep;
    const float angCap = std::min(cfg.maxBodyAngularSpeed, kEmberMaxAngularSpeed);
    m.maxAngularVelocity = cfg.maxBodyAngularSpeed + (angCap - cfg.maxBodyAngularSpeed) * sstep;
    return m;
}

// ---------------------------------------------------------------------------
// Jolt process-wide registration (reference counted so multiple World objects
// can coexist; e.g. the determinism test runs two worlds side by side).
// ---------------------------------------------------------------------------

std::mutex g_joltRuntimeMutex;
int g_joltRuntimeRefs = 0;

void TraceNoop(const char *, ...) {}

#ifdef JPH_ENABLE_ASSERTS
bool AssertFailedNoBreak(const char *inExpression, const char *inMessage, const char *inFile, uint inLine)
{
    std::fprintf(stderr, "Jolt assert: %s:%u (%s) %s\n", inFile, inLine, inExpression,
                 inMessage != nullptr ? inMessage : "");
    return false; // do not break into the debugger
}
#endif

struct JoltRuntimeGuard {
    JoltRuntimeGuard()
    {
        std::lock_guard<std::mutex> lock(g_joltRuntimeMutex);
        if (g_joltRuntimeRefs == 0) {
            RegisterDefaultAllocator();
            Trace = TraceNoop;
            JPH_IF_ENABLE_ASSERTS(AssertFailed = AssertFailedNoBreak;)
            Factory::sInstance = new Factory();
            RegisterTypes();
        }
        ++g_joltRuntimeRefs;
    }

    ~JoltRuntimeGuard()
    {
        std::lock_guard<std::mutex> lock(g_joltRuntimeMutex);
        --g_joltRuntimeRefs;
        if (g_joltRuntimeRefs == 0) {
            UnregisterTypes();
            delete Factory::sInstance;
            Factory::sInstance = nullptr;
        }
    }

    JoltRuntimeGuard(const JoltRuntimeGuard &) = delete;
    JoltRuntimeGuard &operator=(const JoltRuntimeGuard &) = delete;
};

// ---------------------------------------------------------------------------
// Small math helpers
// ---------------------------------------------------------------------------

bool finite(float v) { return std::isfinite(v) != 0; }

bool finiteVec(const Vec3 &v) { return finite(v.x) && finite(v.y) && finite(v.z); }

using Vec3J = JPH::Vec3;
using RVec3J = JPH::RVec3;
using QuatJ = JPH::Quat;
using RMat44J = JPH::RMat44;

Vec3 fromJolt(const Vec3J &v) { return {v.GetX(), v.GetY(), v.GetZ()}; }

Vec3J toJolt(const Vec3 &v) { return Vec3J(v.x, v.y, v.z); }
RVec3J toRJolt(const Vec3 &v) { return RVec3J(v.x, v.y, v.z); }

Vec3 fromJoltR(const RVec3J &v)
{
    return {static_cast<float>(v.GetX()), static_cast<float>(v.GetY()), static_cast<float>(v.GetZ())};
}

Quat fromJolt(const QuatJ &q)
{
    const QuatJ n = q.Normalized();
    return {n.GetX(), n.GetY(), n.GetZ(), n.GetW()};
}

bool normalizeExternalQuat(const Quat &q, QuatJ &out)
{
    if (!finite(q.x) || !finite(q.y) || !finite(q.z) || !finite(q.w))
        return false;
    const double n2 = double(q.x) * q.x + double(q.y) * q.y + double(q.z) * q.z + double(q.w) * q.w;
    if (!(n2 > 1.0e-12) || !std::isfinite(n2))
        return false;
    const double inv = 1.0 / std::sqrt(n2);
    out = QuatJ(float(q.x * inv), float(q.y * inv), float(q.z * inv), float(q.w * inv));
    return true;
}

Quat multiplyExternal(const Quat &a, const Quat &b)
{
    const QuatJ r = QuatJ(a.x, a.y, a.z, a.w) * QuatJ(b.x, b.y, b.z, b.w);
    return fromJolt(r);
}

Quat rotX(float rad) { return fromJolt(QuatJ::sRotation(Vec3J::sAxisX(), rad)); }
Quat rotY(float rad) { return fromJolt(QuatJ::sRotation(Vec3J::sAxisY(), rad)); }
Quat rotZ(float rad) { return fromJolt(QuatJ::sRotation(Vec3J::sAxisZ(), rad)); }

std::uint64_t splitmix64(std::uint64_t x)
{
    x += 0x9e3779b97f4a7c15ull;
    x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9ull;
    x = (x ^ (x >> 27)) * 0x94d049bb133111ebull;
    return x ^ (x >> 31);
}

float clampFloat(float v, float lo, float hi) { return std::max(lo, std::min(hi, v)); }

// earlier splitwood selection.  Fixed, body-id-only deterministic weighted hash
// (weights from splitwood_manifest.json: 0.30 / 0.28 / 0.22 / 0.20).  The fixed
// salt is deliberately independent of gameplay seed: a log's visual/collision
// variant is a stable property of its id for the lifetime of a world.
int pickSplitVariant(std::uint32_t id)
{
    using namespace splitwood_assets;
    // Chosen once from the "SPLITWO" family so the 15 logs cover all four
    // shapes with counts oak 3 / ash 3 / half 5 / kindling 4; the rack rows and
    // hearth stay varied.  (The exact salt only permutes the weighted buckets.)
    constexpr std::uint64_t kSalt = 0x53504c4954574f1eull;
    const std::uint64_t h = splitmix64(kSalt ^ (static_cast<std::uint64_t>(id) * 0x9e3779b97f4a7c15ull));
    const double u = static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
    double acc = 0.0;
    for (int v = 0; v < 4; ++v) {
        acc += static_cast<double>(kVariants[v].pick_weight);
        if (u < acc) return v;
    }
    return 3;
}

// ---------------------------------------------------------------------------
// Collision layers
// ---------------------------------------------------------------------------

namespace Layers {
constexpr ObjectLayer NON_MOVING = 0;
constexpr ObjectLayer MOVING = 1;
constexpr ObjectLayer NUM_LAYERS = 2;
} // namespace Layers

namespace BroadPhaseLayers {
constexpr BroadPhaseLayer NON_MOVING(0);
constexpr BroadPhaseLayer MOVING(1);
constexpr uint NUM_LAYERS = 2;
} // namespace BroadPhaseLayers

class BPLayerInterfaceImpl final : public BroadPhaseLayerInterface
{
public:
    virtual uint GetNumBroadPhaseLayers() const override { return BroadPhaseLayers::NUM_LAYERS; }
    virtual BroadPhaseLayer GetBroadPhaseLayer(ObjectLayer layer) const override
    {
        return layer == Layers::NON_MOVING ? BroadPhaseLayers::NON_MOVING : BroadPhaseLayers::MOVING;
    }
#if defined(JPH_EXTERNAL_PROFILE) || defined(JPH_PROFILE_ENABLED)
    virtual const char *GetBroadPhaseLayerName(BroadPhaseLayer layer) const override
    {
        return layer == BroadPhaseLayers::NON_MOVING ? "NON_MOVING" : "MOVING";
    }
#endif
};

class ObjectVsBroadPhaseLayerFilterImpl final : public ObjectVsBroadPhaseLayerFilter
{
public:
    virtual bool ShouldCollide(ObjectLayer inLayer1, BroadPhaseLayer inLayer2) const override
    {
        if (inLayer1 == Layers::NON_MOVING)
            return inLayer2 == BroadPhaseLayers::MOVING;
        return true;
    }
};

class ObjectLayerPairFilterImpl final : public ObjectLayerPairFilter
{
public:
    virtual bool ShouldCollide(ObjectLayer inObject1, ObjectLayer inObject2) const override
    {
        if (inObject1 == Layers::NON_MOVING)
            return inObject2 == Layers::MOVING;
        return true;
    }
};

// ---------------------------------------------------------------------------
// Contact listener.  Jolt calls these from worker threads, so pending events
// are guarded by a mutex and sorted on the main thread after Update().
// ---------------------------------------------------------------------------

class ContactCollector final : public ContactListener
{
public:
    ContactCollector(float inMinVelocityForRestitution, int inEstimationIterations)
        : mMinVelocityForRestitution(inMinVelocityForRestitution), mEstimationIterations(inEstimationIterations)
    {
    }

    virtual ValidateResult OnContactValidate(const Body &, const Body &, RVec3Arg, const CollideShapeResult &) override
    {
        return ValidateResult::AcceptAllContactsForThisBodyPair;
    }

    virtual void OnContactAdded(const Body &inBody1, const Body &inBody2, const ContactManifold &inManifold,
                                ContactSettings &ioSettings) override
    {
        addContacts(inBody1, inBody2, inManifold, ioSettings, false);
    }

    virtual void OnContactPersisted(const Body &inBody1, const Body &inBody2, const ContactManifold &inManifold,
                                    ContactSettings &ioSettings) override
    {
        addContacts(inBody1, inBody2, inManifold, ioSettings, true);
    }

    void clear()
    {
        std::lock_guard<std::mutex> lock(mMutex);
        mPending.clear();
    }

    std::vector<Contact> takeSorted()
    {
        std::vector<Contact> out;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            out.swap(mPending);
        }
        std::sort(out.begin(), out.end(), [](const Contact &l, const Contact &r) {
            return std::tie(l.bodyA, l.bodyB, l.persisted, l.point.x, l.point.y, l.point.z, l.normal.x,
                            l.normal.y, l.normal.z, l.penetration, l.impulse, l.frictionImpulse) <
                   std::tie(r.bodyA, r.bodyB, r.persisted, r.point.x, r.point.y, r.point.z, r.normal.x,
                            r.normal.y, r.normal.z, r.penetration, r.impulse, r.frictionImpulse);
        });
        return out;
    }

private:
    void addContacts(const Body &inBody1, const Body &inBody2, const ContactManifold &inManifold,
                     const ContactSettings &inSettings, bool inPersisted)
    {
        CollisionEstimationResult estimation;
        EstimateCollisionResponse(inBody1, inBody2, inManifold, estimation, inSettings.mCombinedFriction,
                                  inSettings.mCombinedRestitution, mMinVelocityForRestitution,
                                  static_cast<uint>(mEstimationIterations));

        const size_t count = inManifold.mRelativeContactPointsOn1.size();
        const uint32_t id1 = static_cast<uint32_t>(inBody1.GetUserData());
        const uint32_t id2 = static_cast<uint32_t>(inBody2.GetUserData());

        std::lock_guard<std::mutex> lock(mMutex);
        for (size_t i = 0; i < count; ++i) {
            const RVec3 p1 = inManifold.GetWorldSpaceContactPointOn1(static_cast<uint>(i));
            const RVec3 p2 = inManifold.GetWorldSpaceContactPointOn2(static_cast<uint>(i));
            const RVec3 mid = (p1 + p2) * 0.5;

            Contact c;
            c.bodyA = id1;
            c.bodyB = id2;
            c.point = fromJoltR(mid);
            c.normal = fromJolt(inManifold.mWorldSpaceNormal);
            c.penetration = inManifold.mPenetrationDepth;
            c.persisted = inPersisted;
            if (i < estimation.mImpulses.size()) {
                const CollisionEstimationResult::Impulse &imp = estimation.mImpulses[static_cast<uint>(i)];
                c.impulse = std::max(0.0f, imp.mContactImpulse);
                c.frictionImpulse = std::sqrt(imp.mFrictionImpulse1 * imp.mFrictionImpulse1 +
                                              imp.mFrictionImpulse2 * imp.mFrictionImpulse2);
            }
            mPending.push_back(c);
        }
    }

    float mMinVelocityForRestitution;
    int mEstimationIterations;
    std::mutex mMutex;
    std::vector<Contact> mPending;
};

// ---------------------------------------------------------------------------
// Configuration validation
// ---------------------------------------------------------------------------

bool validateLogSpec(const LogSpec &s, float convexRadius, std::string &error)
{
    if (!finite(s.buttRadius) || !finite(s.tipRadius) || !finite(s.halfLength) || !finite(s.density) ||
        !finite(s.friction) || !finite(s.restitution)) {
        error = "LogSpec contains a non-finite value";
        return false;
    }
    if (!(s.buttRadius > 0.0f) || !(s.tipRadius > 0.0f) || !(s.halfLength > 0.0f)) {
        error = "LogSpec radii and halfLength must be positive";
        return false;
    }
    if (s.buttRadius <= convexRadius || s.tipRadius <= convexRadius) {
        error = "LogSpec radii must exceed convexRadius";
        return false;
    }
    if (!(s.halfLength > 0.02f)) {
        error = "LogSpec halfLength is too small";
        return false;
    }
    if (!(s.density > 0.0f)) {
        error = "LogSpec density must be positive";
        return false;
    }
    if (s.friction < 0.0f || s.restitution < 0.0f || s.restitution > 1.0f) {
        error = "LogSpec friction/restitution out of range";
        return false;
    }
    return true;
}

bool validateConfig(const WorldConfig &c, std::string &error)
{
    auto positive = [&](float v, const char *name) {
        if (!finite(v) || !(v > 0.0f)) {
            error = std::string(name) + " must be finite and positive";
            return false;
        }
        return true;
    };
    if (!finite(c.gravity) || c.gravity < 0.0f || c.gravity > 50.0f) {
        error = "gravity must be in [0, 50] m/s^2";
        return false;
    }
    if (!finite(c.fixedDt) || c.fixedDt < 1.0f / 480.0f || c.fixedDt > 1.0f / 30.0f) {
        error = "fixedDt must be in [1/480, 1/30] seconds";
        return false;
    }
    if (!finite(c.friction) || c.friction < 0.0f || c.friction > 2.0f) {
        error = "friction must be in [0, 2]";
        return false;
    }
    if (!finite(c.restitution) || c.restitution < 0.0f || c.restitution > 1.0f) {
        error = "restitution must be in [0, 1]";
        return false;
    }
    if (!positive(c.convexRadius, "convexRadius") || c.convexRadius > 0.02f) {
        if (error.empty())
            error = "convexRadius must be <= 0.02";
        return false;
    }
    if (!positive(c.linearDamping, "linearDamping") || c.linearDamping > 2.0f) {
        if (error.empty())
            error = "linearDamping must be <= 2";
        return false;
    }
    if (!positive(c.angularDamping, "angularDamping") || c.angularDamping > 5.0f) {
        if (error.empty())
            error = "angularDamping must be <= 5";
        return false;
    }
    if (!positive(c.penetrationSlop, "penetrationSlop") || c.penetrationSlop > 0.02f) {
        if (error.empty())
            error = "penetrationSlop must be <= 0.02";
        return false;
    }
    if (!positive(c.speculativeDistance, "speculativeDistance") || c.speculativeDistance > 0.1f) {
        if (error.empty())
            error = "speculativeDistance must be <= 0.1";
        return false;
    }
    if (c.velocityIterations < 4 || c.velocityIterations > 64 || c.positionIterations < 1 ||
        c.positionIterations > 32) {
        error = "solver iteration counts out of range";
        return false;
    }
    if (c.hullSides < 8 || c.hullSides > 64) {
        error = "hullSides must be in [8, 64]";
        return false;
    }
    if (!finite(c.minVelocityForRestitution) || c.minVelocityForRestitution < 0.0f) {
        error = "minVelocityForRestitution must be finite and non-negative";
        return false;
    }
    if (!positive(c.timeBeforeSleep, "timeBeforeSleep") || !positive(c.sleepPointSpeed, "sleepPointSpeed")) {
        return false;
    }
    if (c.workerThreads < 0 || c.workerThreads > 32) {
        error = "workerThreads must be in [0, 32]";
        return false;
    }
    if (!finite(c.jitterDegrees) || c.jitterDegrees < 0.0f || c.jitterDegrees > 30.0f) {
        error = "jitterDegrees must be in [0, 30]";
        return false;
    }
    if (!positive(c.maxThrowLinearSpeed, "maxThrowLinearSpeed") ||
        !positive(c.maxThrowAngularSpeed, "maxThrowAngularSpeed") ||
        !positive(c.maxBodyLinearSpeed, "maxBodyLinearSpeed") ||
        !positive(c.maxBodyAngularSpeed, "maxBodyAngularSpeed")) {
        return false;
    }
    if (c.maxThrowLinearSpeed > c.maxBodyLinearSpeed || c.maxThrowAngularSpeed > c.maxBodyAngularSpeed) {
        error = "throw speed guard must not exceed the body's max velocity";
        return false;
    }

    if (!finite(c.floorY) || !positive(c.roomHalfWidth, "roomHalfWidth") ||
        !positive(c.roomHalfDepth, "roomHalfDepth") || !positive(c.roomWallHeight, "roomWallHeight"))
        return false;
    if (!positive(c.hearthHalfWidth, "hearthHalfWidth") || !finite(c.hearthBackZ) || !finite(c.hearthFrontZ) ||
        !finite(c.hearthFloorY) || !positive(c.wallThickness, "wallThickness") ||
        !positive(c.wallTopY, "wallTopY"))
        return false;
    if (!(c.hearthFrontZ > c.hearthBackZ + 0.2f)) {
        error = "hearthFrontZ must be greater than hearthBackZ + 0.2";
        return false;
    }
    if (!(c.hearthFloorY > c.floorY && c.hearthFloorY < c.wallTopY - 0.2f)) {
        error = "hearthFloorY must be above floorY and below wallTopY";
        return false;
    }
    if (!positive(c.rackCenterX, "rackCenterX") || !positive(c.rackHalfWidth, "rackHalfWidth") ||
        !positive(c.rackShelfThickness, "rackShelfThickness") || !positive(c.rackBoardThickness, "rackBoardThickness") ||
        !positive(c.rackSideHeight, "rackSideHeight") || !positive(c.rackBackHeight, "rackBackHeight") ||
        !positive(c.rackLipHeight, "rackLipHeight"))
        return false;
    if (!finite(c.rackShelfY) || !finite(c.rackBackZ) || !finite(c.rackFrontZ)) {
        error = "rack heights/depths must be finite";
        return false;
    }
    if (!(c.rackCenterX - c.rackHalfWidth > c.hearthHalfWidth + c.wallThickness + 0.05f)) {
        error = "right rack must sit to the right of the hearth's right wall";
        return false;
    }
    if (!(c.rackCenterX + c.rackHalfWidth + c.rackBoardThickness < c.roomHalfWidth - 0.05f) ||
        !(c.rackCenterX - c.rackHalfWidth - c.rackBoardThickness > -c.roomHalfWidth + 0.05f)) {
        error = "rack must fit inside the room bounds";
        return false;
    }
    if (!(c.rackShelfY > c.floorY + 0.1f && c.rackFrontZ > c.rackBackZ + 0.25f)) {
        error = "rack shelf must be elevated and have enough depth";
        return false;
    }
    if (!(c.rackShelfY + std::max(c.rackSideHeight, c.rackBackHeight) < c.roomWallHeight - 0.1f)) {
        error = "rack boards must fit below roomWallHeight";
        return false;
    }
    if (!(c.wallTopY < c.roomWallHeight) || !(c.hearthHalfWidth + c.wallThickness < c.roomHalfWidth) ||
        !(c.hearthBackZ - c.wallThickness > -c.roomHalfDepth) || !(c.hearthFrontZ < c.roomHalfDepth)) {
        error = "hearth geometry must fit inside the room bounds";
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// World::Impl
// ---------------------------------------------------------------------------

struct LogRecord {
    std::uint32_t id = 0;
    std::string label;
    LogSpec spec;
    BodyID body;
    float mass = 0.0f;
    float volume = 0.0f;
    int meshVariant = -1;
    bool rack = false;
    int rackRow = -1;
    bool held = false;
    bool inWorld = true;
    Vec3 heldPos;
    Quat heldQuat;
    Vec3 aimPos;
    Quat aimQuat;
    float jitterYaw = 0.0f;
    // [burn geometry / jitter audit] burn deformation of this body
    float burnRequested = 0.0f;   // latest requested consumed progress 0..1
    int burnStage = 0;            // stage currently applied to hull AND renderer (0..kBurnStageCount)
    float burnApplied = 0.0f;     // progress the current hull/visual scale matches (burnStageProgress(burnStage))
    float axialScale = 1.0f;      // applied body-local Y scale (visual + collider)
    float radialScale = 1.0f;     // applied body-local X/Z scale (visual + collider)
    std::uint64_t lastShapeStep = kShapeNeverBuilt;
    std::uint64_t shapeRevision = 0;
    // [collapse] fused ember state + last observed real Jolt contacts
    bool fused = false;                  // stage-20 lump switched to EMotionType::Static (terminal)
    std::uint64_t fusedStep = kShapeNeverBuilt;
    std::uint32_t lastContactLogMask = 0; // bit (otherId-1): last observed contact with another log
    bool lastContactStatic = false;       // last observed contact with static scene geometry
    bool lastContactObserved = false;     // at least one contact event in its last active step
};

// Build the log's convex hull from the real split-mesh extreme vertices with
// the EXACT same scale rule the vertex shader uses for the visible mesh:
//   raw mesh (x,y,z) -> scaled (x*kx, y*kr, z*kr) -> body (-y*kr, x*kx, z*kr)
// where kx = (2*halfLength*axialScale)/length_m, kr = (buttRadius*radialScale)/r0_m.
// axialScale multiplies body-local Y (the long axis), radialScale body-local X/Z.
ShapeSettings::ShapeResult buildLogHullShape(int meshVariant, const LogSpec &spec, float axialScale,
                                             float radialScale, float convexRadius)
{
    const splitwood_assets::VariantMeta &mv = splitwood_assets::kVariants[meshVariant];
    const float kx = (2.0f * spec.halfLength * axialScale) / mv.length_m;
    const float kr = (spec.buttRadius * radialScale) / mv.r0_m;
    std::vector<Vec3J> hullPoints;
    hullPoints.reserve(mv.hull_count);
    for (std::size_t i = 0; i < mv.hull_count; ++i) {
        const splitwood_assets::Vertex &h = mv.hull[i];
        const float mx = h.x * kx;
        const float my = h.y * kr;
        const float mz = h.z * kr;
        hullPoints.emplace_back(-my, mx, mz);
    }
    ConvexHullShapeSettings shapeSettings(hullPoints.data(), static_cast<int>(hullPoints.size()), convexRadius);
    shapeSettings.mHullTolerance = 1.0e-4f;
    shapeSettings.mMaxErrorConvexRadius = 0.0005f;
    shapeSettings.SetEmbedded();
    return shapeSettings.Create();
}

struct DefaultLogDef {
    const char *label;
    bool rack;
    int rackRow;
    LogSpec spec;
    Vec3 position;
    Quat orientation;
    float rackZ = 0.0f; // only used for rack logs, clamped into the shelf depth
};

} // namespace

struct World::Impl {
    JoltRuntimeGuard guard;
    WorldConfig cfg;
    TempAllocatorImpl tempAllocator;
    JobSystemThreadPool jobSystem;
    BPLayerInterfaceImpl broadPhaseLayerInterface;
    ObjectVsBroadPhaseLayerFilterImpl objectVsBroadPhaseLayerFilter;
    ObjectLayerPairFilterImpl objectLayerPairFilter;
    PhysicsSystem physics;
    ContactCollector contactCollector;
    BodyInterface *bodyInterface = nullptr;

    std::vector<StaticBox> staticBoxes;
    std::vector<BodyID> staticBodies;
    std::vector<std::uint32_t> order;
    std::unordered_map<std::uint32_t, LogRecord> logs;

    std::vector<Contact> contacts;
    StepStats lastStats;
    std::uint64_t stepIndexValue = 0;
    std::uint64_t pickupSerialValue = 0;
    std::uint64_t shapeRebuildCount = 0;   // [burn geometry] total hull rebuilds
    std::uint64_t fusedCount = 0;          // [collapse] consumed lumps fused into the ash bed
    std::uint32_t activeBeforeUpdate = 0;  // [collapse] bit mask: logs active when the last Update started
    std::string error;
    bool initOk = false;
    bool initialized = false;

    static int backgroundThreads(const WorldConfig &c)
    {
        int total = c.workerThreads;
        if (total == 0)
            total = std::min(4, std::max(1, static_cast<int>(std::thread::hardware_concurrency())));
        total = std::max(1, total);
        return total - 1; // JobSystemThreadPool counts extra worker threads
    }

    explicit Impl(const WorldConfig &c)
        : cfg(c),
          tempAllocator(16u * 1024u * 1024u),
          jobSystem(cMaxPhysicsJobs, cMaxPhysicsBarriers, backgroundThreads(c)),
          contactCollector(c.minVelocityForRestitution, c.velocityIterations)
    {
        initialize();
    }

    ~Impl()
    {
        if (!initialized)
            return;
        for (auto &entry : logs) {
            LogRecord &rec = entry.second;
            if (rec.inWorld) {
                bodyInterface->RemoveBody(rec.body);
                rec.inWorld = false;
            }
            bodyInterface->DestroyBody(rec.body);
        }
        for (const BodyID &id : staticBodies) {
            bodyInterface->RemoveBody(id);
            bodyInterface->DestroyBody(id);
        }
    }

    void setError(const std::string &message)
    {
        error = message;
    }

    bool addStaticBox(std::uint32_t id, const char *label, const Vec3 &mn, const Vec3 &mx)
    {
        if (!(mx.x > mn.x && mx.y > mn.y && mx.z > mn.z)) {
            setError(std::string("invalid static box: ") + label);
            return false;
        }
        StaticBox box{id, mn, mx, label};
        staticBoxes.push_back(box);

        const Vec3J half((mx.x - mn.x) * 0.5f, (mx.y - mn.y) * 0.5f, (mx.z - mn.z) * 0.5f);
        const Vec3 center((mx.x + mn.x) * 0.5f, (mx.y + mn.y) * 0.5f, (mx.z + mn.z) * 0.5f);
        BoxShapeSettings shapeSettings(half, 0.001f);
        shapeSettings.SetEmbedded();
        ShapeSettings::ShapeResult shapeResult = shapeSettings.Create();
        if (shapeResult.HasError()) {
            setError(std::string("box shape failed: ") + label + ": " + shapeResult.GetError().c_str());
            return false;
        }
        BodyCreationSettings bodySettings(shapeResult.Get(), toRJolt(center), QuatJ::sIdentity(),
                                          EMotionType::Static, Layers::NON_MOVING);
        bodySettings.mUserData = id;
        bodySettings.mFriction = cfg.friction;
        bodySettings.mRestitution = (id == kAshRoomFloorId || id == kAshHearthSlabId)
                                        ? kSoftAshRestitution : cfg.restitution;
        Body *body = bodyInterface->CreateBody(bodySettings);
        if (body == nullptr) {
            setError(std::string("failed to allocate static body: ") + label);
            return false;
        }
        const BodyID bid = body->GetID();
        bodyInterface->AddBody(bid, EActivation::DontActivate);
        staticBodies.push_back(bid);
        return true;
    }

    void buildStaticGeometry()
    {
        const float f = cfg.floorY;
        addStaticBox(1001, "room_floor", { -cfg.roomHalfWidth, f - 0.20f, -cfg.roomHalfDepth },
                     { cfg.roomHalfWidth, f, cfg.roomHalfDepth });

        const float ht = cfg.wallThickness;
        const float hw = cfg.hearthHalfWidth;
        // Raised hearth floor slab (top = hearthFloorY).
        addStaticBox(1005, "hearth_slab", { -hw - ht, f - 0.02f, cfg.hearthBackZ - ht },
                     { hw + ht, cfg.hearthFloorY, cfg.hearthFrontZ });
        // Firebox side cheeks and back wall, open at the front (+Z).
        addStaticBox(1002, "hearth_left_wall", { -hw - ht, f, cfg.hearthBackZ },
                     { -hw, cfg.wallTopY, cfg.hearthFrontZ });
        addStaticBox(1003, "hearth_right_wall", { hw, f, cfg.hearthBackZ },
                     { hw + ht, cfg.wallTopY, cfg.hearthFrontZ });
        addStaticBox(1004, "hearth_back_wall", { -hw - ht, f, cfg.hearthBackZ - ht },
                     { hw + ht, cfg.wallTopY, cfg.hearthBackZ });

        // [stage14 wood niche] Three horizontal timber shelves recessed into the
        // arched niche in the wall to the right of the fireplace.  The old
        // standalone cabinet (base deck, left/right side boards, back board,
        // front lip) is gone: nothing of the rack stands on the room floor and
        // no static collider rises above a shelf top.  Each collider is exactly
        // the slab the renderer draws as thick rough boards (final_session.cpp
        // buildRackShelves) - x 0.750..1.550, z -0.520..-0.020.
        const float cx = cfg.rackCenterX;
        const float rw = cfg.rackHalfWidth;
        const float sy = cfg.rackShelfY;
        const float zMin = cfg.rackBackZ;
        const float zMax = cfg.rackFrontZ;
        addStaticBox(1010, "rack_shelf", { cx - rw, sy - cfg.rackShelfThickness, zMin },
                     { cx + rw, sy, zMax });
        // [splitwood] Two slatted tiers make the three rack rows real, separate
        // supports.  Their top surfaces meet the initial bottom of each upper
        // row (row pitch + the same tiny clearance used for row placement); the
        // thick tier slabs end well above the tallest log of the row below.
        const float t1Top = sy + cfg.rackRowPitch + 0.0005f;
        const float t2Top = sy + 2.0f * cfg.rackRowPitch + 0.0005f;
        addStaticBox(1015, "rack_tier1_shelf", { cx - rw, t1Top - cfg.rackTierThickness, zMin },
                     { cx + rw, t1Top, zMax });
        addStaticBox(1016, "rack_tier2_shelf", { cx - rw, t2Top - cfg.rackTierThickness, zMin },
                     { cx + rw, t2Top, zMax });

        // Far room boundaries keep an errant throw inside the simulation.
        addStaticBox(1020, "room_left_wall", { -cfg.roomHalfWidth - 0.10f, f, -cfg.roomHalfDepth },
                     { -cfg.roomHalfWidth, cfg.roomWallHeight, cfg.roomHalfDepth });
        addStaticBox(1021, "room_right_wall", { cfg.roomHalfWidth, f, -cfg.roomHalfDepth },
                     { cfg.roomHalfWidth + 0.10f, cfg.roomWallHeight, cfg.roomHalfDepth });
        addStaticBox(1022, "room_back_wall", { -cfg.roomHalfWidth, f, -cfg.roomHalfDepth - 0.10f },
                     { cfg.roomHalfWidth, cfg.roomWallHeight, -cfg.roomHalfDepth });
        addStaticBox(1023, "room_front_wall", { -cfg.roomHalfWidth, f, cfg.roomHalfDepth },
                     { cfg.roomHalfWidth, cfg.roomWallHeight, cfg.roomHalfDepth + 0.10f });
    }

    std::vector<DefaultLogDef> defaultLogDefs() const
    {
        std::vector<DefaultLogDef> defs;
        defs.reserve(15);

        // 12 spare logs in three close-packed rows.  Long axes point at +Z
        // (toward the viewer), so the round cut ends face the camera.
        struct RackDef {
            const char *label;
            int row;
            float xIndex;
            float z;
            float butt;
            float tip;
            float halfLength;
        };
        const RackDef rack[12] = {
            { "rack_bottom_0", 0, -2.0f, -0.008f, 0.0615f, 0.0560f, 0.205f },
            { "rack_bottom_1", 0, -1.0f,  0.006f, 0.0620f, 0.0555f, 0.202f },
            { "rack_bottom_2", 0,  0.0f, -0.003f, 0.0605f, 0.0550f, 0.207f },
            { "rack_bottom_3", 0,  1.0f,  0.005f, 0.0610f, 0.0558f, 0.204f },
            { "rack_bottom_4", 0,  2.0f, -0.010f, 0.0600f, 0.0548f, 0.203f },
            { "rack_middle_0", 1, -1.5f,  0.011f, 0.0610f, 0.0552f, 0.204f },
            { "rack_middle_1", 1, -0.5f, -0.009f, 0.0606f, 0.0550f, 0.206f },
            { "rack_middle_2", 1,  0.5f,  0.004f, 0.0620f, 0.0560f, 0.202f },
            { "rack_middle_3", 1,  1.5f, -0.006f, 0.0604f, 0.0545f, 0.205f },
            { "rack_top_0",    2, -1.0f, -0.008f, 0.0612f, 0.0552f, 0.203f },
            { "rack_top_1",    2,  0.0f,  0.016f, 0.0615f, 0.0558f, 0.204f }, // front/top pickup
            { "rack_top_2",    2,  1.0f, -0.004f, 0.0600f, 0.0545f, 0.201f },
        };
        // Tight close packing.  The logs are pushed back against the back
        // board, where their wider butt radii (~61 mm) touch neighbouring
        // logs; the side boards hold the five-log bottom row with ~6 mm play.
        const float pitch = 0.1220f;
        // [polish] Natural woodpile: the twelve spares no longer share one
        // perfect plane of butt ends.  A fixed per-log hash gives each log a small
        // yaw about world +Y, a roll about its own long axis, a lateral slip and a
        // forward stagger along +Z (its butt stays against the back board region).
        // Still 100% deterministic (index-only hash, no clock/OS randomness) and
        // still real Jolt bodies: gravity settles them on the shelf at startup.
        // top row keeps picking order: id 11 (rack_top_1) is always the furthest
        // forward of the three top logs, so suggestPickLog() still returns 11 first.
        for (int ri = 0; ri < 12; ++ri) {
            const RackDef &r = rack[ri];
            LogSpec spec;
            spec.buttRadius = r.butt;
            spec.tipRadius = r.tip;
            spec.halfLength = r.halfLength;
            spec.density = 560.0f;
            spec.friction = 0.68f;
            spec.restitution = 0.02f;
            const float zLo = cfg.rackBackZ + r.halfLength + 0.002f;
            const float zHi = cfg.rackFrontZ - r.halfLength - 0.002f;
            std::uint64_t h = splitmix64(0x4f1bbcdc676f7265ull ^ (std::uint64_t)(ri + 1) * 0x9e3779b97f4a7c15ull);
            auto n01 = [&h]() { h = splitmix64(h); return (float)((h >> 40) & 0xFFFFFFu) / 16777215.0f; };
            const float deg = kPi / 180.0f;
            // pass 2: a little more swing / stagger (round61 asked for "not perfect rows"):
            // the bottom row is held by the side boards so it gets less yaw; the middle
            // and top rows can lean into their grooves more freely.
            const float yawAmp = (r.row == 0) ? 3.2f : 4.4f;
            const float rYaw = (n01() * 2.0f - 1.0f) * yawAmp * deg;          // +-3.2/4.4 deg about world +Y
            // [splitwood] Start each wedge on a broad cleaved face (or the
            // D-shaped half log on its sawn split face, dome up).  Angles come from
            // the manifest arc geometry; this avoids the long unstable roll-out of
            // a rounded piece placed apex-up.
            (void)n01();
            const int mv = pickSplitVariant((std::uint32_t)(ri + 1));
            static const float kStableRollDeg[4] = { 45.0f, 43.0f, 180.0f, 115.0f };
            const float rRoll = kStableRollDeg[mv] * deg;
            const float dx = (n01() * 2.0f - 1.0f) * 0.0050f;                  // +-5 mm lateral slip
            float dz = 0.006f + 0.038f * n01();                                // 6..44 mm forward stagger
            if (r.row == 2) {
                // top row: id 11 (ri == 10) forward, the two neighbours staggered back
                dz = (ri == 10) ? 0.046f : 0.004f + 0.016f * n01();
            }
            const float zBase = (zLo <= zHi) ? clampFloat(cfg.rackBackZ + r.halfLength + 0.0005f, zLo, zHi) : r.z;
            const float z = clampFloat(zBase + dz, zLo, zHi);
            const float x = cfg.rackCenterX + r.xIndex * pitch + dx;
            // Lowest hull point for this orientation/scale, plus tiny clearance;
            // upper rows keep the original row-height progression.
            const splitwood_assets::VariantMeta &vm = splitwood_assets::kVariants[mv];
            const float krY = spec.buttRadius / vm.r0_m;
            float hullMinY = 1.0e9f;
            for (std::size_t hi = 0; hi < vm.hull_count; ++hi) {
                const auto &hv = vm.hull[hi];
                const float yy = krY * (std::cos(rRoll) * hv.y - std::sin(rRoll) * hv.z);
                if (yy < hullMinY) hullMinY = yy;
            }
            const float y = cfg.rackShelfY - hullMinY + 0.0005f + float(r.row) * cfg.rackRowPitch;
            // [splitwood] The split mesh already points its long +X axis at
            // the viewer, with the apex ridge +Y up.  Desired mesh->world is
            //   Ry(yaw) * Rz(roll about the world-Z long axis) * Ry(-90deg).
            // Jolt/VSMain use the body frame = Rz(+90deg) * mesh frame, hence
            // orientation(body->world) = desired mesh->world * Rz(-90deg).
            const Quat meshWorld = multiplyExternal(rotY(rYaw), multiplyExternal(rotZ(rRoll), rotY(-kHalfPi)));
            const Quat q = multiplyExternal(meshWorld, rotZ(-kHalfPi));
            defs.push_back({ r.label, true, r.row, spec, { x, y, z }, q, z });
        }

        // Three logs already in the hearth: two parallel bottom logs and one
        // resting across them.  They use the room X axis as their long axis.
        LogSpec h0;
        h0.buttRadius = 0.061f; h0.tipRadius = 0.054f; h0.halfLength = 0.205f;
        h0.density = 560.0f; h0.friction = 0.68f; h0.restitution = 0.02f;
        LogSpec h1 = h0;
        h1.buttRadius = 0.060f; h1.tipRadius = 0.054f; h1.halfLength = 0.202f;
        LogSpec h2 = h0;
        h2.buttRadius = 0.059f; h2.tipRadius = 0.053f; h2.halfLength = 0.201f;
        const float yBottom = cfg.hearthFloorY + 0.064f;
        const float yTop = cfg.hearthFloorY + 0.065f + 0.100f;
        // [splitwood] long axis world X, apex up.  A roll about world X
        // (the piece's long axis) keeps the split silhouette upright.
        const Quat hearthBottom0 = multiplyExternal(rotX(0.0f), rotZ(-kHalfPi));
        const Quat hearthBottom1 = multiplyExternal(rotX(0.0f), rotZ(-kHalfPi));
        const Quat hearthTop = multiplyExternal(rotY(0.07f), multiplyExternal(rotX(0.0f), rotZ(-kHalfPi)));
        defs.push_back({ "hearth_0", false, -1, h0, { -0.050f, yBottom, -0.057f }, hearthBottom0, 0.0f });
        defs.push_back({ "hearth_1", false, -1, h1, {  0.045f, yBottom,  0.059f }, hearthBottom1, 0.0f });
        defs.push_back({ "hearth_2", false, -1, h2, { -0.002f, yTop,     0.001f },
                         hearthTop, 0.0f });
        return defs;
    }

    bool createLogs()
    {
        const std::vector<DefaultLogDef> defs = defaultLogDefs();
        logs.reserve(defs.size() * 2);
        order.reserve(defs.size());
        std::uint32_t nextId = 1;
        for (const DefaultLogDef &def : defs) {
            if (!validateLogSpec(def.spec, cfg.convexRadius, error))
                return false;

            // [splitwood] Build each dynamic body's own convex hull from the
            // real split mesh's welded extreme vertices (generated from the OBJ).
            // Axial scale kx and radial scale kr are the manifest fit rule; the
            // mesh->body map is identical to VSMain: (x,y,z) -> (-y,x,z).  No
            // capsule, cylinder or round tapered envelope is used for the logs.
            const int meshVariant = pickSplitVariant(nextId);
            // [burn geometry] Same builder the incremental burn rebuild uses,
            // with axial/radial scale 1.0 for the pristine log.
            ShapeSettings::ShapeResult shapeResult =
                buildLogHullShape(meshVariant, def.spec, 1.0f, 1.0f, cfg.convexRadius);
            if (shapeResult.HasError()) {
                setError(std::string("convex hull shape failed for ") + def.label + ": " +
                         shapeResult.GetError().c_str());
                return false;
            }
            RefConst<Shape> shape = shapeResult.Get();

            BodyCreationSettings bodySettings(shape, toRJolt(def.position),
                                              QuatJ(def.orientation.x, def.orientation.y,
                                                    def.orientation.z, def.orientation.w),
                                              EMotionType::Dynamic, Layers::MOVING);
            bodySettings.mUserData = nextId;
            bodySettings.mMotionQuality = cfg.enableCCD ? EMotionQuality::LinearCast : EMotionQuality::Discrete;
            bodySettings.mFriction = def.spec.friction;
            bodySettings.mRestitution = def.spec.restitution;
            bodySettings.mLinearDamping = cfg.linearDamping;
            bodySettings.mAngularDamping = cfg.angularDamping;
            bodySettings.mMaxLinearVelocity = cfg.maxBodyLinearSpeed;
            bodySettings.mMaxAngularVelocity = cfg.maxBodyAngularSpeed;
            bodySettings.mAllowSleeping = cfg.allowSleeping;
            bodySettings.mApplyGyroscopicForce = true;
            bodySettings.mUseManifoldReduction = true;

            // Jolt's scalar shape density is 1000 kg/m^3.  Override the mass
            // from the real hull volume and the wood density, keeping Jolt's
            // volume-derived inertia scaled consistently to that mass.
            const float targetMass = shape->GetVolume() * def.spec.density;
            bodySettings.mOverrideMassProperties = EOverrideMassProperties::CalculateInertia;
            bodySettings.mMassPropertiesOverride.mMass = targetMass;

            Body *body = bodyInterface->CreateBody(bodySettings);
            if (body == nullptr) {
                setError(std::string("failed to allocate log body: ") + def.label);
                return false;
            }

            LogRecord rec;
            rec.id = nextId;
            rec.label = def.label;
            rec.spec = def.spec;
            rec.body = body->GetID();
            const float invMass = body->GetMotionProperties()->GetInverseMass();
            rec.mass = invMass > 0.0f ? 1.0f / invMass : 0.0f;
            rec.volume = shape->GetVolume();
            rec.meshVariant = meshVariant;
            rec.rack = def.rack;
            rec.rackRow = def.rackRow;
            rec.aimPos = def.position;
            rec.aimQuat = def.orientation;
            rec.heldQuat = def.orientation;

            if (!(rec.mass > 0.0f) || !finite(rec.mass)) {
                bodyInterface->DestroyBody(rec.body);
                setError(std::string("invalid log mass for ") + def.label);
                return false;
            }

            bodyInterface->AddBody(rec.body, EActivation::Activate);
            order.push_back(nextId);
            logs.emplace(nextId, rec);
            ++nextId;
        }
        return true;
    }

    void initialize()
    {
        bodyInterface = &physics.GetBodyInterface();
        // PhysicsSystem holds references to the three filter objects, which
        // live for the whole lifetime of Impl.
        physics.Init(kMaxBodies, 0, kMaxBodyPairs, kMaxContactConstraints, broadPhaseLayerInterface,
                     objectVsBroadPhaseLayerFilter, objectLayerPairFilter);
        initialized = true;
        physics.SetGravity(Vec3J(0.0f, -cfg.gravity, 0.0f));

        PhysicsSettings settings = physics.GetPhysicsSettings();
        settings.mPenetrationSlop = cfg.penetrationSlop;
        settings.mSpeculativeContactDistance = cfg.speculativeDistance;
        settings.mBaumgarte = 0.2f;
        settings.mMaxPenetrationDistance = 0.05f;
        settings.mNumVelocitySteps = static_cast<uint>(cfg.velocityIterations);
        settings.mNumPositionSteps = static_cast<uint>(cfg.positionIterations);
        settings.mMinVelocityForRestitution = cfg.minVelocityForRestitution;
        settings.mTimeBeforeSleep = cfg.timeBeforeSleep;
        settings.mPointVelocitySleepThreshold = cfg.sleepPointSpeed;
        settings.mAllowSleeping = cfg.allowSleeping;
        settings.mDeterministicSimulation = true;
        settings.mUseLargeIslandSplitter = true;
        settings.mUseBodyPairContactCache = true;
        settings.mUseManifoldReduction = true;
        settings.mConstraintWarmStart = true;
        physics.SetPhysicsSettings(settings);
        physics.SetContactListener(&contactCollector);
        // [collapse] Restitution combines as MIN(e1, e2) instead of Jolt's
        // default MAX: the more charred body decides how elastic a contact is,
        // so fresh wood / the stone hearth can no longer re-introduce 0.02 into
        // a log-on-coal contact.  Fresh-fresh contacts keep 0.02 unchanged.
        physics.SetCombineRestitution(&CombineRestitutionMin);

        buildStaticGeometry();
        if (!error.empty())
            return;
        if (!createLogs())
            return;
        physics.OptimizeBroadPhase();
        initOk = true;
        lastStats.inWorldLogs = static_cast<uint32_t>(order.size());
        lastStats.stepIndex = 0;
    }

    LogRecord *findLog(std::uint32_t id)
    {
        auto it = logs.find(id);
        return it == logs.end() ? nullptr : &it->second;
    }

    const LogRecord *findLog(std::uint32_t id) const
    {
        auto it = logs.find(id);
        return it == logs.end() ? nullptr : &it->second;
    }

    // [burn geometry] Replace one log's Jolt hull with the burn-scaled hull.
    // [jitter audit] `stage` is a discrete collapse stage 0..kBurnStageCount.
    // Pose (shape origin + orientation) and velocities are untouched: the body's
    // own pose is exactly what the renderer draws, and gravity is left to settle
    // the body as the hull contracts under it.  Mass and inertia are recalculated
    // from the remaining hull volume times the wood density.
    //
    // Only this body is activated (by SetShape).  The previous "wake every log
    // within reach" sphere was removed: it woke the entire pile on every
    // rebuild.  Jolt itself creates a contact constraint between this now-active
    // body and any sleeping body it still touches/approaches, and activates
    // that body in ProcessBodyPair -> AddContactConstraint ("Wake up sleeping
    // bodies"), so a log resting on the shrinking hull really follows it down.
    bool rebuildLogShape(LogRecord &rec, int stage)
    {
        const BurnDeform want = burnDeformForStage(stage);
        ShapeSettings::ShapeResult shapeResult =
            buildLogHullShape(rec.meshVariant, rec.spec, want.axialScale, want.radialScale, cfg.convexRadius);
        if (shapeResult.HasError()) {
            setError(std::string("burn hull rebuild failed for ") + rec.label + ": " + shapeResult.GetError().c_str());
            return false;
        }
        RefConst<Shape> shape = shapeResult.Get();
        const float volume = shape->GetVolume();
        const float mass = volume * rec.spec.density;
        if (!(volume > 0.0f) || !(mass > 0.0f) || !finite(volume) || !finite(mass)) {
            setError(std::string("burn hull produced invalid mass for ") + rec.label);
            return false;
        }
        // [collapse] A fused clod is temporarily released to Dynamic for
        // its next staged collapse: gravity must be able to re-seat it on the
        // smaller hull (it re-fuses below once asleep + anchored again).  A
        // fused clod is never moved by code; only its motion type changes.
        if (rec.fused) {
            bodyInterface->SetMotionType(rec.body, EMotionType::Dynamic, EActivation::Activate);
            rec.fused = false;
            if (fusedCount > 0)
                --fusedCount;
            rec.lastContactLogMask = 0;
            rec.lastContactStatic = false;
            rec.lastContactObserved = false;
        }
        // SetShape keeps the shape-origin pose, invalidates the contact cache of
        // the body (old manifolds are discarded; new hull contacts are computed
        // in the following Update) and notifies the broadphase AABB.
        bodyInterface->SetShape(rec.body, shape, true, EActivation::Activate);
        {
            // SetShape recalculated mass properties from the shape's default
            // density.  Restore the wood density so mass and inertia stay
            // proportional to the remaining volume (same rule as createLogs).
            BodyLockWrite lock(physics.GetBodyLockInterface(), rec.body);
            if (!lock.Succeeded()) {
                setError(std::string("burn hull body lock failed for ") + rec.label);
                return false;
            }
            Body &body = lock.GetBody();
            MotionProperties *mp = body.GetMotionProperties();
            MassProperties props = shape->GetMassProperties();
            props.ScaleToMass(mass);
            mp->SetMassProperties(mp->GetAllowedDOFs(), props);
            // [collapse] Burn-dependent contact material, written inside
            // the SAME body lock as the staged hull rebuild (this body was just
            // activated by SetShape, and SetShape invalidated its contact cache,
            // so the very next Update solves with the new values).  Between
            // stages nothing is written: no extra wake-ups, no per-step writes.
            const BurnMaterial mat = burnMaterialPolicy(cfg, stage);
            body.SetRestitution(mat.restitution);
            body.SetFriction(mat.friction);
            mp->SetLinearDamping(mat.linearDamping);
            mp->SetAngularDamping(mat.angularDamping);
            mp->SetMaxLinearVelocity(mat.maxLinearVelocity);
            mp->SetMaxAngularVelocity(mat.maxAngularVelocity);
        }
        rec.volume = volume;
        rec.mass = mass;
        rec.burnStage = stage;
        rec.axialScale = want.axialScale;
        rec.radialScale = want.radialScale;
        rec.burnApplied = burnStageProgress(stage);
        rec.lastShapeStep = stepIndexValue;
        ++rec.shapeRevision;
        ++shapeRebuildCount;
        return true;
    }

    // [collapse] Record, per log, WHICH bodies it really touched while it
    // was active.  Needed only by the fused-ember anchor test: Jolt stops
    // sending contact callbacks once a pair sleeps, so the last active step's
    // contacts are the evidence that a sleeping lump still has real support.
    void noteContacts()
    {
        for (const Contact &c : contacts) {
            auto note = [&](std::uint32_t self, std::uint32_t other) {
                LogRecord *r = findLog(self);
                if (r == nullptr)
                    return;
                if (other >= 1u && other <= 15u) {
                    if (other != self)
                        r->lastContactLogMask |= (1u << (other - 1u));
                } else if (other >= kStaticBodyIdBase) {
                    r->lastContactStatic = true;
                }
                r->lastContactObserved = true;
            };
            note(c.bodyA, c.bodyB);
            note(c.bodyB, c.bodyA);
        }
    }

    // [soft ash] Per-step absorption for active logs in a real support contact
    // with the ash-covered floor/hearth (1001/1005) or with an ember/ash log.
    // Only velocities are scaled: pose, shape, mass and activation are
    // untouched, and downward velocity is left entirely to gravity/solver so a
    // log cannot hover on a speculative contact.  See the constants above.
    void absorbSoftAshContacts()
    {
        std::uint32_t ashMask = 0;
        const auto ashStatic = [](std::uint32_t id) {
            return id == kAshRoomFloorId || id == kAshHearthSlabId;
        };
        const auto emberLog = [this](std::uint32_t id) {
            if (id < 1u || id > 15u)
                return false;
            const LogRecord *o = findLog(id);
            return o != nullptr && o->burnStage >= kEmberFuseMinStage;
        };
        for (const Contact &c : contacts) {
            if (ashStatic(c.bodyB) && c.bodyA >= 1u && c.bodyA <= 15u)
                ashMask |= (1u << (c.bodyA - 1u));
            if (ashStatic(c.bodyA) && c.bodyB >= 1u && c.bodyB <= 15u)
                ashMask |= (1u << (c.bodyB - 1u));
            if (c.bodyA >= 1u && c.bodyA <= 15u && c.bodyB >= 1u && c.bodyB <= 15u) {
                if (emberLog(c.bodyA))
                    ashMask |= (1u << (c.bodyA - 1u));
                if (emberLog(c.bodyB))
                    ashMask |= (1u << (c.bodyB - 1u));
            }
        }
        if (ashMask == 0u)
            return;
        for (std::uint32_t id : order) {
            if ((ashMask & (1u << (id - 1u))) == 0u)
                continue;
            LogRecord *rec = findLog(id);
            if (rec == nullptr || rec->held || !rec->inWorld || rec->fused)
                continue;
            if (!bodyInterface->IsActive(rec->body))
                continue;                             // asleep = already quiet
            BodyLockWrite lock(physics.GetBodyLockInterface(), rec->body);
            if (!lock.Succeeded())
                continue;
            MotionProperties *mp = lock.GetBody().GetMotionProperties();
            if (mp == nullptr)
                continue;
            Vec3J v = mp->GetLinearVelocity();
            Vec3J w = mp->GetAngularVelocity();
            if (v.GetY() > 0.0f)
                v.SetY(v.GetY() * kAshUpwardVelocityRetain);
            v.SetX(v.GetX() * kAshTangentialVelocityRetain);
            v.SetZ(v.GetZ() * kAshTangentialVelocityRetain);
            w *= kAshAngularVelocityRetain;
            mp->SetLinearVelocity(v);
            mp->SetAngularVelocity(w);
        }
    }

    // [collapse] Fuse consumed (stage 20) lumps into the ash bed once
    // they are at rest AND anchored to the hearth: they touch static scene
    // geometry directly, or another lump that is already fused.  A consumed
    // lump resting only on a still-burning log stays dynamic, so it cannot
    // float in the air while that log keeps shrinking underneath it.
    void fuseAnchoredEmbers()
    {
        for (std::uint32_t id : order) {
            LogRecord *r = findLog(id);
            if (r == nullptr || r->fused || r->held || !r->inWorld)
                continue;
            if (r->burnStage < kEmberFuseMinStage)
                continue;
            if (bodyInterface->IsActive(r->body))
                continue;                             // only a clod at rest is fused
            if (!r->lastContactObserved)
                continue;                             // no support evidence
            bool anchored = r->lastContactStatic;
            if (!anchored) {
                for (std::uint32_t otherId : order) {
                    if (otherId == id)
                        continue;
                    const LogRecord *other = findLog(otherId);
                    if (other == nullptr || !other->fused)
                        continue;
                    if (r->lastContactLogMask & (1u << (otherId - 1u))) {
                        anchored = true;
                        break;
                    }
                }
            }
            if (!anchored)
                continue;
            // Same convex hull, same pose, same layer; only the motion type
            // changes.  SetMotionType(Static, DontActivate) zeroes the velocities
            // and keeps the body asleep: no wake, no teleport, nothing to settle.
            bodyInterface->SetMotionType(r->body, EMotionType::Static, EActivation::DontActivate);
            r->fused = true;
            r->fusedStep = stepIndexValue;
            ++fusedCount;
        }
    }

    float computeJitterYaw(std::uint64_t serial, std::uint32_t id) const
    {
        std::uint64_t h = splitmix64(cfg.jitterSeed ^ (serial * 0xd1b54a32d192ed03ull) ^
                                     (std::uint64_t(id) * 0x94d049bb133111ebull));
        h = splitmix64(h);
        // 53 random bits mapped uniformly into [-1, 1).
        const double unit = static_cast<double>(h >> 11) * (1.0 / 9007199254740992.0);
        const float signedUnit = static_cast<float>(unit * 2.0 - 1.0);
        return signedUnit * cfg.jitterDegrees * (kPi / 180.0f);
    }

    Quat heldOrientation(const LogRecord &rec) const
    {
        return multiplyExternal(rotY(rec.jitterYaw), rec.aimQuat);
    }

    bool fillPose(const LogRecord &rec, LogPose &out) const
    {
        out = LogPose{};
        out.id = rec.id;
        out.label = rec.label;
        out.halfLength = rec.spec.halfLength;
        out.buttRadius = rec.spec.buttRadius;
        out.tipRadius = rec.spec.tipRadius;
        out.mass = rec.mass;
        out.volume = rec.volume;
        out.axialScale = rec.axialScale;
        out.radialScale = rec.radialScale;
        out.burnDeform = rec.burnApplied;
        out.meshVariant = rec.meshVariant;
        out.held = rec.held;
        out.inWorld = rec.inWorld;
        if (rec.held) {
            out.position = rec.heldPos;
            out.orientation = rec.heldQuat;
            out.linearVelocity = {0.0f, 0.0f, 0.0f};
            out.angularVelocity = {0.0f, 0.0f, 0.0f};
            out.sleeping = false;
        } else {
            RVec3J p;
            QuatJ q;
            bodyInterface->GetPositionAndRotation(rec.body, p, q);
            out.position = fromJoltR(p);
            out.orientation = fromJolt(q);
            out.linearVelocity = fromJolt(bodyInterface->GetLinearVelocity(rec.body));
            out.angularVelocity = fromJolt(bodyInterface->GetAngularVelocity(rec.body));
            out.sleeping = rec.inWorld && !bodyInterface->IsActive(rec.body);
        }
        return true;
    }
};

// ---------------------------------------------------------------------------
// World public methods
// ---------------------------------------------------------------------------

World::World(const WorldConfig &config)
    : impl_(nullptr), config_(config)
{
    std::string error;
    if (!validateConfig(config_, error)) {
        error_ = error;
        return;
    }
    std::unique_ptr<Impl> impl;
    try {
        impl = std::make_unique<Impl>(config_);
    } catch (const std::exception &e) {
        error_ = std::string("failed to create physics world: ") + e.what();
        return;
    } catch (...) {
        error_ = "failed to create physics world: unknown exception";
        return;
    }
    if (!impl->initOk) {
        error_ = impl->error;
        return;
    }
    impl_ = std::move(impl);
}

World::~World() = default;

bool World::valid() const noexcept { return impl_ != nullptr; }

const std::string &World::lastError() const noexcept { return impl_ ? impl_->error : error_; }

const WorldConfig &World::config() const noexcept { return impl_ ? impl_->cfg : config_; }

const char *World::engineName() const noexcept { return "JoltPhysics 5.3.0"; }

std::size_t World::logCount() const noexcept { return impl_ ? impl_->order.size() : 0; }

const std::vector<std::uint32_t> &World::logIds() const noexcept
{
    return impl_ ? impl_->order : noIds_;
}

bool World::hasLog(std::uint32_t logId) const noexcept { return impl_ != nullptr && impl_->findLog(logId) != nullptr; }

const std::vector<StaticBox> &World::staticBoxes() const noexcept
{
    return impl_ ? impl_->staticBoxes : noBoxes_;
}

std::uint32_t World::suggestPickLog() const noexcept
{
    if (!impl_)
        return 0;
    std::uint32_t best = 0;
    float bestZ = -std::numeric_limits<float>::infinity();
    int bestRow = -1;
    for (std::uint32_t id : impl_->order) {
        const LogRecord *rec = impl_->findLog(id);
        if (rec == nullptr || !rec->rack || rec->held)
            continue;
        // [throw] Only logs still AT THE RACK are spares.  A thrown log
        // keeps its rack-row tag but, once it lies over in the hearth, it can be
        // the front-most / highest-z rack-tagged body; without this test a gentle
        // throw that comes to rest near the front of the firebox would be picked
        // up again instead of the next spare.  The rack occupies x >= rackCenterX
        // - rackHalfWidth (~0.788); thrown logs come to rest at x <= 0.46.
        // (Any log on the right-hand floor next to the rack can still be taken.)
        {
            LogPose pose;
            impl_->fillPose(*rec, pose);
            if (pose.position.x < impl_->cfg.rackCenterX - impl_->cfg.rackHalfWidth - 0.02f)
                continue;
        }
        LogPose pose;
        impl_->fillPose(*rec, pose);
        if (rec->rackRow > bestRow || (rec->rackRow == bestRow && pose.position.z > bestZ + 1.0e-6f)) {
            bestRow = rec->rackRow;
            bestZ = pose.position.z;
            best = id;
        }
    }
    return best;
}

bool World::queryLogPose(std::uint32_t logId, LogPose &out) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr)
        return false;
    return impl_->fillPose(*rec, out);
}

LogPose World::logPose(std::uint32_t logId) const
{
    LogPose pose;
    queryLogPose(logId, pose);
    return pose;
}

std::vector<LogPose> World::allPoses() const
{
    std::vector<LogPose> out;
    if (!impl_)
        return out;
    out.reserve(impl_->order.size());
    for (std::uint32_t id : impl_->order)
        out.push_back(logPose(id));
    return out;
}

std::vector<Contact> World::contacts() const { return impl_ ? impl_->contacts : std::vector<Contact>{}; }

StepStats World::lastStepStats() const noexcept { return impl_ ? impl_->lastStats : StepStats{}; }

std::uint64_t World::stepIndex() const noexcept { return impl_ ? impl_->stepIndexValue : 0; }

double World::timeSeconds() const noexcept
{
    return impl_ ? static_cast<double>(impl_->stepIndexValue) * static_cast<double>(impl_->cfg.fixedDt) : 0.0;
}

std::uint64_t World::pickupSerial() const noexcept { return impl_ ? impl_->pickupSerialValue : 0; }

bool World::allLogsSleeping() const noexcept
{
    if (!impl_)
        return false;
    for (std::uint32_t id : impl_->order) {
        const LogRecord *rec = impl_->findLog(id);
        if (rec == nullptr || rec->held || !rec->inWorld)
            return false;
        if (impl_->bodyInterface->IsActive(rec->body))
            return false;
    }
    for (const auto &entry : impl_->logs) {
        if (entry.second.held)
            return false;
    }
    return true;
}

bool World::isHeld(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr && rec->held;
}

float World::heldJitterYaw(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return 0.0f;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr && rec->held ? rec->jitterYaw : 0.0f;
}

// ---------------------------------------------------------------------------
// [burn geometry / jitter audit] burn deformation shared by the Jolt hull
// and the renderer: continuous reference curve + discrete applied stages
// ---------------------------------------------------------------------------
BurnDeform World::burnDeformFor(float consumed) noexcept
{
    BurnDeform d;
    if (!(consumed > 0.0f))
        return d;
    const float t = consumed >= 1.0f ? 1.0f : consumed;
    // Front-loaded concave ramp: already ~25 % of the curve at t = 0.2.
    const float k = std::pow(t, 0.85f);
    d.axialScale = 1.0f - kBurnAxialShrink * k;
    d.radialScale = 1.0f - kBurnRadialShrink * k + kBurnRadialRecover * k * k;
    return d;
}

int World::burnStageFor(float consumed) noexcept
{
    if (!(consumed > 0.0f))
        return 0;
    if (consumed >= 1.0f)
        return kBurnStageCount;
    // floor(N * t^0.85): stage k is reached at t = (k/N)^(1/0.85).
    const float k = static_cast<float>(kBurnStageCount) * std::pow(consumed, 0.85f);
    int stage = static_cast<int>(std::floor(k));
    if (stage < 0)
        stage = 0;
    if (stage > kBurnStageCount)
        stage = kBurnStageCount;
    return stage;
}

BurnDeform World::burnDeformForStage(int stage) noexcept
{
    const int s = stage < 0 ? 0 : (stage > kBurnStageCount ? kBurnStageCount : stage);
    const float f = static_cast<float>(s) / static_cast<float>(kBurnStageCount);
    BurnDeform d;
    d.axialScale = 1.0f - kBurnAxialShrink * f;
    d.radialScale = 1.0f - kBurnRadialShrink * f + kBurnRadialRecover * f * f;
    return d;
}

float World::burnStageProgress(int stage) noexcept
{
    if (stage <= 0)
        return 0.0f;
    if (stage >= kBurnStageCount)
        return 1.0f;
    const float f = static_cast<float>(stage) / static_cast<float>(kBurnStageCount);
    return std::pow(f, 1.0f / 0.85f);
}

BurnMaterial World::burnMaterialForStage(int stage) noexcept
{
    return burnMaterialPolicy(WorldConfig{}, stage);
}

bool World::logMaterial(std::uint32_t logId, BurnMaterial &out) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr)
        return false;
    BodyLockRead lock(impl_->physics.GetBodyLockInterface(), rec->body);
    if (!lock.Succeeded())
        return false;
    const Body &body = lock.GetBody();
    out.restitution = body.GetRestitution();
    out.friction = body.GetFriction();
    const MotionProperties *mp = body.GetMotionProperties();
    if (mp == nullptr) {
        out.linearDamping = 0.0f;
        out.angularDamping = 0.0f;
        out.maxLinearVelocity = 0.0f;
        out.maxAngularVelocity = 0.0f;
        return true;
    }
    out.linearDamping = mp->GetLinearDamping();
    out.angularDamping = mp->GetAngularDamping();
    out.maxLinearVelocity = mp->GetMaxLinearVelocity();
    out.maxAngularVelocity = mp->GetMaxAngularVelocity();
    return true;
}

bool World::logIsFused(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr && rec->fused;
}

std::uint32_t World::fusedLogCount() const noexcept
{
    return impl_ ? static_cast<std::uint32_t>(impl_->fusedCount) : 0u;
}

bool World::setLogBurn(std::uint32_t logId, float consumed, bool applyWhileAwake)
{
    if (!impl_)
        return false;
    impl_->error.clear();
    LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        impl_->setError("setLogBurn: unknown log id " + std::to_string(logId));
        return false;
    }
    if (!finite(consumed)) {
        impl_->setError("setLogBurn: consumed progress is not finite");
        return false;
    }
    const float t = clampFloat(consumed, 0.0f, 1.0f);
    rec->burnRequested = t;
    const int wantStage = burnStageFor(t);
    if (wantStage <= rec->burnStage)
        return true;                      // staged collapse is monotone: never grows back
    const int pending = wantStage - rec->burnStage;
    const bool finalCollapse = (t >= 1.0f && rec->burnStage < kBurnStageCount);
    if (!finalCollapse && rec->inWorld && !applyWhileAwake) {
        // Hysteresis gate: the next stage is applied only to a body at rest, so
        // the pile is not re-awakened while it is still settling from the
        // previous stage.  A body that stays awake (sliding/rolling/falling)
        // is reshaped once it has fallen kBurnMaxPendingStages behind, which
        // bounds how stale the collider can ever be.  While a stage is held
        // both the collider and the rendered scale stay at that exact stage.
        const bool atRest = !impl_->bodyInterface->IsActive(rec->body);
        if (!atRest && pending < kBurnMaxPendingStages)
            return true;
    }
    return impl_->rebuildLogShape(*rec, wantStage);
}

float World::logBurnApplied(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return 0.0f;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr ? rec->burnApplied : 0.0f;
}

int World::logBurnStage(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return 0;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr ? rec->burnStage : 0;
}

float World::logBurnRequested(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return 0.0f;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr ? rec->burnRequested : 0.0f;
}

std::uint64_t World::logShapeRevision(std::uint32_t logId) const noexcept
{
    if (!impl_)
        return 0;
    const LogRecord *rec = impl_->findLog(logId);
    return rec != nullptr ? rec->shapeRevision : 0;
}

bool World::logColliderBounds(std::uint32_t logId, Vec3 &outMin, Vec3 &outMax) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr)
        return false;
    RefConst<Shape> shape = impl_->bodyInterface->GetShape(rec->body);
    if (shape == nullptr)
        return false;
    // Tight world-space AABB of the REAL collision hull: transform the hull's
    // own vertices (a ConvexHullShape stores them relative to its COM) and
    // inflate by the hull's convex radius.  Shape::GetWorldSpaceBounds would
    // transform the axis-aligned LOCAL box instead, which over-estimates a
    // rotated tapered log by up to ~4.5 cm and is useless as a contact envelope.
    const ConvexHullShape *hull = static_cast<const ConvexHullShape *>(shape.GetPtr());
    const RMat44J transform = impl_->bodyInterface->GetCenterOfMassTransform(rec->body);
    const float r = hull->GetConvexRadius();
    Vec3 mn{ std::numeric_limits<float>::infinity(), std::numeric_limits<float>::infinity(),
             std::numeric_limits<float>::infinity() };
    Vec3 mx{ -std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(),
             -std::numeric_limits<float>::infinity() };
    const uint count = hull->GetNumPoints();
    if (count == 0)
        return false;
    for (uint i = 0; i < count; ++i) {
        const Vec3J w = transform * hull->GetPoint(i);
        const Vec3 p{ w.GetX(), w.GetY(), w.GetZ() };
        mn.x = std::min(mn.x, p.x); mn.y = std::min(mn.y, p.y); mn.z = std::min(mn.z, p.z);
        mx.x = std::max(mx.x, p.x); mx.y = std::max(mx.y, p.y); mx.z = std::max(mx.z, p.z);
    }
    outMin = { mn.x - r, mn.y - r, mn.z - r };
    outMax = { mx.x + r, mx.y + r, mx.z + r };
    return true;
}

bool World::logColliderMetrics(std::uint32_t logId, float &outVolume, float &outMass) const noexcept
{
    if (!impl_)
        return false;
    const LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr)
        return false;
    outVolume = rec->volume;
    outMass = rec->mass;
    return true;
}

bool World::step()
{
    if (!impl_) {
        return false;
    }
    impl_->error.clear();
    impl_->contactCollector.clear();
    impl_->contacts.clear();
    // [collapse] Forget last step's contact evidence for bodies that are
    // awake now: only the contacts observed in THIS Update count for them.
    // Sleeping bodies keep the evidence of the last step they were awake in
    // (Jolt stops sending callbacks once a pair is asleep).
    {
        std::uint32_t awakeMask = 0;
        for (std::size_t i = 0; i < impl_->order.size(); ++i) {
            LogRecord *rec = impl_->findLog(impl_->order[i]);
            if (rec == nullptr || rec->held || !rec->inWorld)
                continue;
            if (impl_->bodyInterface->IsActive(rec->body)) {
                awakeMask |= (1u << i);
                rec->lastContactLogMask = 0;
                rec->lastContactStatic = false;
                rec->lastContactObserved = false;
            }
        }
        impl_->activeBeforeUpdate = awakeMask;
    }
    const EPhysicsUpdateError updateError =
        impl_->physics.Update(impl_->cfg.fixedDt, 1, &impl_->tempAllocator, &impl_->jobSystem);
    if (updateError != EPhysicsUpdateError::None) {
        impl_->error = "Jolt PhysicsSystem::Update reported error mask " +
                       std::to_string(static_cast<int>(updateError));
        return false;
    }
    impl_->contacts = impl_->contactCollector.takeSorted();
    ++impl_->stepIndexValue;
    impl_->noteContacts();
    impl_->absorbSoftAshContacts();
    impl_->fuseAnchoredEmbers();
    StepStats stats;
    stats.stepIndex = impl_->stepIndexValue;
    for (std::uint32_t id : impl_->order) {
        const LogRecord *rec = impl_->findLog(id);
        if (rec == nullptr)
            continue;
        if (rec->held) {
            ++stats.heldLogs;
            continue;
        }
        if (!rec->inWorld)
            continue;
        ++stats.inWorldLogs;
        if (impl_->bodyInterface->IsActive(rec->body))
            ++stats.activeLogs;
        else
            ++stats.sleepingLogs;
    }
    stats.contactPoints = static_cast<std::uint32_t>(impl_->contacts.size());
    impl_->lastStats = stats;
    return true;
}

bool World::pickup(std::uint32_t logId)
{
    if (!impl_) {
        return false;
    }
    impl_->error.clear();
    LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        impl_->setError("pickup: unknown log id " + std::to_string(logId));
        return false;
    }
    if (rec->held)
        return true; // idempotent: do not redraw the pickup jitter
    if (!rec->inWorld) {
        impl_->setError("pickup: log is not in the world");
        return false;
    }

    RVec3J p;
    QuatJ q;
    impl_->bodyInterface->GetPositionAndRotation(rec->body, p, q);
    const Vec3 pos = fromJoltR(p);
    const Quat aim = fromJolt(q);

    // Removing the body from the broadphase and solver guarantees zero held
    // collisions with the hearth, walls, rack or other logs.
    impl_->bodyInterface->RemoveBody(rec->body);
    impl_->bodyInterface->SetLinearVelocity(rec->body, Vec3J::sZero());
    impl_->bodyInterface->SetAngularVelocity(rec->body, Vec3J::sZero());

    ++impl_->pickupSerialValue;
    rec->jitterYaw = impl_->computeJitterYaw(impl_->pickupSerialValue, rec->id);
    rec->aimPos = pos;
    rec->aimQuat = aim;
    rec->heldPos = pos;
    rec->heldQuat = impl_->heldOrientation(*rec);
    rec->held = true;
    rec->inWorld = false;
    impl_->bodyInterface->SetPositionAndRotation(rec->body, toRJolt(rec->heldPos),
                                                 QuatJ(rec->heldQuat.x, rec->heldQuat.y, rec->heldQuat.z, rec->heldQuat.w),
                                                 EActivation::DontActivate);
    // Contacts() still describes the previous step; held-state queries ignore it.
    return true;
}

bool World::updateHeld(std::uint32_t logId, Vec3 position, Quat aimOrientation)
{
    if (!impl_) {
        return false;
    }
    impl_->error.clear();
    LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        impl_->setError("updateHeld: unknown log id " + std::to_string(logId));
        return false;
    }
    if (!rec->held) {
        impl_->setError("updateHeld: log must be picked up first");
        return false;
    }
    if (!finiteVec(position)) {
        impl_->setError("updateHeld: position is not finite");
        return false;
    }
    QuatJ normalized;
    if (!normalizeExternalQuat(aimOrientation, normalized)) {
        impl_->setError("updateHeld: aim quaternion is zero or not finite");
        return false;
    }
    rec->aimPos = position;
    rec->aimQuat = fromJolt(normalized);
    rec->heldPos = position;
    rec->heldQuat = impl_->heldOrientation(*rec);
    impl_->bodyInterface->SetPositionAndRotation(rec->body, toRJolt(rec->heldPos),
                                                 QuatJ(rec->heldQuat.x, rec->heldQuat.y, rec->heldQuat.z, rec->heldQuat.w),
                                                 EActivation::DontActivate);
    return true;
}

bool World::releaseHeld(std::uint32_t logId, Vec3 linearVelocity, Vec3 angularVelocity)
{
    if (!impl_) {
        return false;
    }
    impl_->error.clear();
    LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        impl_->setError("releaseHeld: unknown log id " + std::to_string(logId));
        return false;
    }
    if (!rec->held) {
        impl_->setError("releaseHeld: log is not held");
        return false;
    }
    if (!finiteVec(linearVelocity) || !finiteVec(angularVelocity)) {
        impl_->setError("releaseHeld: velocity is not finite");
        return false;
    }
    const float linearSpeed = std::sqrt(linearVelocity.x * linearVelocity.x +
                                        linearVelocity.y * linearVelocity.y +
                                        linearVelocity.z * linearVelocity.z);
    const float angularSpeed = std::sqrt(angularVelocity.x * angularVelocity.x +
                                         angularVelocity.y * angularVelocity.y +
                                         angularVelocity.z * angularVelocity.z);
    if (linearSpeed > impl_->cfg.maxThrowLinearSpeed + 1.0e-4f) {
        impl_->setError("releaseHeld: linear speed exceeds maxThrowLinearSpeed");
        return false;
    }
    if (angularSpeed > impl_->cfg.maxThrowAngularSpeed + 1.0e-4f) {
        impl_->setError("releaseHeld: angular speed exceeds maxThrowAngularSpeed");
        return false;
    }

    const QuatJ q(rec->heldQuat.x, rec->heldQuat.y, rec->heldQuat.z, rec->heldQuat.w);
    impl_->bodyInterface->SetPositionAndRotation(rec->body, toRJolt(rec->heldPos), q, EActivation::DontActivate);
    impl_->bodyInterface->SetLinearVelocity(rec->body, toJolt(linearVelocity));
    impl_->bodyInterface->SetAngularVelocity(rec->body, toJolt(angularVelocity));
    impl_->bodyInterface->AddBody(rec->body, EActivation::Activate);
    rec->held = false;
    rec->inWorld = true;
    return true;
}

// ---------------------------------------------------------------------------
// [gameplay] R-refill + point-select support
// ---------------------------------------------------------------------------
// Respawn a spent/rack log as a pristine, dynamic rack spare.  The hull rebuild
// reuses the SAME stage-0 builder + mass/material rule as createLogs / the burn
// pipeline, so the revived spare is indistinguishable from a never-touched log
// (same meshVariant, spec, rack tag, canonical pose), apart from its shape
// revision counter which keeps increasing.
bool World::respawnRackLog(std::uint32_t logId)
{
    if (!impl_) {
        return false;
    }
    impl_->error.clear();
    LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        impl_->setError("respawnRackLog: unknown log id " + std::to_string(logId));
        return false;
    }
    if (!rec->rack || rec->rackRow < 0 || logId < 1u || logId > 12u) {
        impl_->setError("respawnRackLog: log " + std::to_string(logId) + " is not a rack-origin log");
        return false;
    }
    if (rec->held) {
        impl_->setError("respawnRackLog: log " + std::to_string(logId) + " is held");
        return false;
    }
    if (!rec->inWorld) {
        impl_->setError("respawnRackLog: log " + std::to_string(logId) + " is not in the world");
        return false;
    }

    // 1. Release every OTHER fused ash lump to Dynamic so that ash supported
    //    (directly or through a chain) by the recycled body can fall under
    //    gravity instead of hovering on a frozen support.  fuseAnchoredEmbers()
    //    fuses each one again once it is asleep and anchored.
    for (std::uint32_t otherId : impl_->order) {
        if (otherId == logId) {
            continue;
        }
        LogRecord *other = impl_->findLog(otherId);
        if (other == nullptr || other->held || !other->inWorld || !other->fused) {
            continue;
        }
        impl_->bodyInterface->SetMotionType(other->body, EMotionType::Dynamic, EActivation::Activate);
        other->fused = false;
        if (impl_->fusedCount > 0) {
            --impl_->fusedCount;
        }
        other->lastContactLogMask = 0;
        other->lastContactStatic = false;
        other->lastContactObserved = false;
    }
    // 2. Wake every other dynamic in-world log (sleeping bodies whose support
    //    just moved are otherwise not notified by Jolt).  Static bodies (the
    //    scene, and fused lumps not yet released above) cannot be activated.
    for (std::uint32_t otherId : impl_->order) {
        if (otherId == logId) {
            continue;
        }
        LogRecord *other = impl_->findLog(otherId);
        if (other == nullptr || other->held || !other->inWorld) {
            continue;
        }
        if (impl_->bodyInterface->GetMotionType(other->body) == EMotionType::Dynamic) {
            impl_->bodyInterface->ActivateBody(other->body);
        }
    }
    // 3. Back to the pristine stage-0 hull.  rebuildLogShape() also un-fuses
    //    this record if it was a fused lump and writes the stage-0 material.
    if (!impl_->rebuildLogShape(*rec, 0)) {
        return false;
    }
    // 4. Canonical initial pose (the same DefaultLogDef that created the log),
    //    at rest, active.
    const std::vector<DefaultLogDef> defs = impl_->defaultLogDefs();
    const DefaultLogDef &def = defs[(std::size_t)(logId - 1u)];
    BodyID bid = rec->body;
    impl_->bodyInterface->SetLinearVelocity(bid, Vec3J::sZero());
    impl_->bodyInterface->SetAngularVelocity(bid, Vec3J::sZero());
    impl_->bodyInterface->SetPositionAndRotation(bid, toRJolt(def.position),
                                                 QuatJ(def.orientation.x, def.orientation.y, def.orientation.z, def.orientation.w),
                                                 EActivation::Activate);
    rec->burnRequested = 0.0f;
    rec->lastContactLogMask = 0;
    rec->lastContactStatic = false;
    rec->lastContactObserved = false;
    return true;
}

bool World::raycastLog(std::uint32_t logId, Vec3 rayOrigin, Vec3 rayDirection, float &outDistance) const noexcept
{
    if (!impl_) {
        return false;
    }
    const LogRecord *rec = impl_->findLog(logId);
    if (rec == nullptr) {
        return false;
    }
    if (!finiteVec(rayOrigin) || !finiteVec(rayDirection)) {
        return false;
    }
    const float rayLength = std::sqrt(rayDirection.x * rayDirection.x + rayDirection.y * rayDirection.y +
                                      rayDirection.z * rayDirection.z);
    if (!(rayLength > 1.0e-8f)) {
        return false;
    }
    RefConst<Shape> shape = impl_->bodyInterface->GetShape(rec->body);
    if (shape == nullptr) {
        return false;
    }
    // Shape::CastRay expects the ray relative to the shape's centre of mass.
    // GetCenterOfMassTransform(body) is body->world with its origin at the COM,
    // so the inverse maps world rays into exactly that space.
    const RMat44J toCom = impl_->bodyInterface->GetCenterOfMassTransform(rec->body);
    const RMat44J inv = toCom.Inversed();
    const RVec3J lo = inv * RVec3J(rayOrigin.x, rayOrigin.y, rayOrigin.z);
    const Vec3J ld = inv.Multiply3x3(Vec3J(rayDirection.x, rayDirection.y, rayDirection.z));
    const RayCast ray(Vec3J((float)lo.GetX(), (float)lo.GetY(), (float)lo.GetZ()), ld);
    RayCastResult hit;
    const SubShapeIDCreator creator;
    if (!shape->CastRay(ray, creator, hit)) {
        return false;
    }
    if (!(hit.mFraction >= 0.0f) || hit.mFraction > 1.0001f) {
        return false;
    }
    outDistance = std::clamp(hit.mFraction, 0.0f, 1.0f) * rayLength;
    return true;
}

} // namespace firelight::world

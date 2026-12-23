#pragma once

// Firelight 3D renderer — GPU frame layout shared by the game host and the
// D3D11 renderer.
//
// 3D CONTRACT (replaces the planar legacy body layout):
//   every log is a JoltPhysics rigid body.  Its transform is a FULL 3D pose
//   { position (m), orientation quaternion (x,y,z,w, body->world) } read from
//   the live world::World.  There is no planar (x,y,roll) representation and
//   no "presentation only" aim transform: what the solver stores is what is
//   drawn.  The held log is one of the 15 bodies (removed from Jolt's solver,
//   pose driven by world::World::updateHeld) and is rendered with pose.w = 1.
//
// Per body (slot i, 0..14):
//   bodyPose[i]    = world position of the local shape origin (mid-length), w = held flag
//   bodyDims[i]    = buttRadius (m), totalLength 2*halfLength (m), burn progress 0..1, base contact
//   bodyThermal[i] = heat 0..1, glow, fire, species index
//   bodyContact[i*3+k] = contact point in this body's split-mesh raw-local frame + weight
//   bodyQuat[i]    = {x,y,z,w} unit quaternion, physics body frame -> world
//   bodyXform[i]   = tipRadius/buttRadius (legacy), hearth/fire flag, 0, split mesh variant 0..3
//
// Physics body frame: local +Y is the long axis from butt (-Y) to tip (+Y),
// local X/Z are radial.  Render mesh (assets/log_model/log.obj): long axis +X
// in [-0.22, 0.242], radial Y/Z up to ~0.0816.  The shader maps mesh -> body
// with the proper rotation Rz(+90 deg): (mx,my,mz) -> (-my, mx, mz), after
// centring the mesh axis and scaling it to the physical length/radius.

#include <DirectXMath.h>
#include <cmath>
#include <cstdint>

inline constexpr int kFinalMaxBodies = 16;
inline constexpr int kFinalContactsPerBody = 3;
inline constexpr int kFinalMaxFlames = 56;
// [facade] 7 Jolt colliders are drawn as chamfered plank groups plus
// render-only joinery (corner posts, cap rails, cleats, pegs, legs).  The
// colliders/physics are unchanged; this is only the render list capacity.
inline constexpr int kFinalMaxRackBoxes = 96;
// [contact fire] flame root sites (real Jolt contact patches): max number
// of tongues the ContactFirePS raymarch receives per frame.
inline constexpr int kFinalMaxFireRoots = 36;
// [lighting] contact-rooted fire bounce lights (BounceCB, b3): 12 flame-seam
// point clusters + 4 short-line lights on burning log top surfaces.
inline constexpr int kFinalMaxBounceLights = 16;

// The game camera orbits the vertical axis by this azimuth (see
// FinalRenderer::updateCamera).  The screen-right (camera-horizontal) axis is
// (cos az, 0, -sin az); ArrowUp/Down pitch the held log about it.  One shared
// formula keeps the native selftest and the D3D app bit-identical.
inline constexpr float kCameraAzimuthDeg = 2.0f;   // polish: was 4.0 (new narrower framing)
inline void CameraRightAxis(float azDeg, float& x, float& y, float& z) {
    const float azr = (float)(azDeg * (3.141592654f / 180.0f));
    x = std::cos(azr); y = 0.0f; z = -std::sin(azr);
}

struct alignas(16) FinalFrameCB {
    DirectX::XMFLOAT4X4 viewProj;      // 64: row-major, already includes the logical-canvas fit
    DirectX::XMFLOAT4X4 invViewProj;   // 64
    DirectX::XMFLOAT4 camPos;          // xyz eye, w = shader time
    DirectX::XMFLOAT4 params;          // x = time, y = seed, z = exposure, w = emberGain
    DirectX::XMFLOAT4 res;             // x = RT width, y = RT height, z = bodyCount, w = relief
    DirectX::XMFLOAT4 misc;            // x = floorY, y = zBack, z = drawKind, w = bgFire
    DirectX::XMFLOAT4 bodyPose[kFinalMaxBodies];     // world xyz of shape origin, w = held flag
    DirectX::XMFLOAT4 bodyDims[kFinalMaxBodies];     // buttRadius(m), totalLength(m), burn, baseContact
    DirectX::XMFLOAT4 bodyThermal[kFinalMaxBodies];  // heat, glow, fire, species
    DirectX::XMFLOAT4 bodyContact[kFinalMaxBodies * kFinalContactsPerBody]; // raw mesh-local xyz + weight
    DirectX::XMFLOAT4 bodyQuat[kFinalMaxBodies];     // quaternion xyzw, body -> world
    DirectX::XMFLOAT4 bodyXform[kFinalMaxBodies];    // tipRadius/buttRadius, hearth flag, 0, 0
    // [gameplay] GPU delivery of the burn per-log combustion state
    // (same payload as GameRenderState::bodyFuel / bodyFuelInfo below).  The
    // visual morphology needs these on the GPU: ember glow has to follow
    // residual ember heat (and vanish when the bed cools) and the flame/ember
    // light pass must know an active member from terminal ash without guessing
    // from burn progress.  Inserted BEFORE the flame arrays so the layout stays
    // in lock-step with FrameCB in firelight_render.hlsl; the cbuffer grows from
    // 4032 to 4544 bytes (the old 4096 cap was self-imposed).
    DirectX::XMFLOAT4 bodyFuel[kFinalMaxBodies];     // (burn 0..1, age s, fireStrength 0..1, emberHeat 0..1)
    DirectX::XMFLOAT4 bodyFuelInfo[kFinalMaxBodies]; // (burnClock s, bornAt clock, ashAge s, state flags)
    //   flags bits: 1 active burning member, 2 consumed (terminal ash), 4 everIgnited,
    //               8 in hearth fuel zone, 16 held.
    DirectX::XMFLOAT4 flamePos[kFinalMaxFlames];     // xyz base (world metres), w half width
    DirectX::XMFLOAT4 flameData[kFinalMaxFlames];    // x height, y seed, z intensity, w age 0..1
    // [char] Per-contact heat, appended AFTER the legacy stage8 layout so
    // every existing offset (and therefore the accepted fire / environment look)
    // stays bit-identical.  The renderer's HLSL cbuffer declares 64 flame slots
    // while this struct carries 56; 16 padding float4 keep gBodyContactHeat at
    // the same offset on both sides (float4 #300).
    DirectX::XMFLOAT4 flameTailPad[16];              // layout-preserving, always zero
    // One entry per (body slot, contact slot k): x = hot 0..1 from the Jolt
    // contact cache (same fire/ember-bed heat the flame roots use), y = kind
    // (0 burning wood-wood, 1 ember bed / floor, 2 cold or unknown), z = raw
    // thermal contact weight, w = partner body id (diagnostic).
    DirectX::XMFLOAT4 bodyContactHeat[kFinalMaxBodies * kFinalContactsPerBody];
};
static_assert(sizeof(FinalFrameCB) % 16 == 0, "FinalFrameCB must stay 16-byte aligned");
static_assert(sizeof(FinalFrameCB) <= 8192, "FinalFrameCB must stay inside the 8192-byte GPU constant-buffer budget");

// One rack board, drawn as a textured box at exactly the Jolt static collider it
// represents (StaticBox from world::World).  0 = shelf / upright, 1 = front lip.
struct RackBoxDraw {
    float x0 = 0, y0 = 0, z0 = 0, x1 = 0, y1 = 0, z1 = 0;
    int kind = 0;
};

// Everything the renderer needs for one frame (CPU side).
struct GameRenderState {
    int bodyCount = 0;
    DirectX::XMFLOAT4 bodyPose[kFinalMaxBodies]{};
    DirectX::XMFLOAT4 bodyDims[kFinalMaxBodies]{};
    DirectX::XMFLOAT4 bodyThermal[kFinalMaxBodies]{};
    DirectX::XMFLOAT4 bodyContact[kFinalMaxBodies * kFinalContactsPerBody]{};
    // [char] Per-contact heat for the char-spread shader (see FinalFrameCB).
    DirectX::XMFLOAT4 bodyContactHeat[kFinalMaxBodies * kFinalContactsPerBody]{};
    DirectX::XMFLOAT4 bodyQuat[kFinalMaxBodies]{};
    DirectX::XMFLOAT4 bodyXform[kFinalMaxBodies]{};
    // [burn] Per-body combustion telemetry for render/visual integration.
    // [gameplay] Also uploaded to the GPU (FinalFrameCB::bodyFuel /
    // bodyFuelInfo -> gBodyFuel / gBodyFuelInfo in firelight_render.hlsl).
    // One entry per body slot i, same order as bodyPose/bodyDims.  All times are
    // combustion-clock seconds.
    //   bodyFuel[i]     = (burn 0..1, age since enrollment, fireStrength 0..1, emberHeat 0..1)
    //     burn     normalized progress: 0 fresh, ~0.128 at 60 s, ~0.908 at 540 s, 1.000 = ash
    //     age      time since this log joined the fire (0 while never ignited; frozen at consumption)
    //     fire     active flame strength (rises in <1 s, fades over the last ~18 % of burn, 0 for ash)
    //     emberHeat residual heat while consumed/ash (0 for an actively burning log)
    //   bodyFuelInfo[i] = (burnClock hot seconds, bornAt burn clock, ashAge seconds, state flags)
    //     flags: bit0 = active burning member, bit1 = consumed (terminal ash), bit2 = everIgnited,
    //            bit3 = in the hearth fuel zone, bit4 = held.
    // Consumed logs keep their Jolt body/pose at rest (ash skeleton of the ember bed):
    // renderers can use bodyFuel.z==0 && flags&2 to draw them as embers/ash instead
    // of live wood.  They are never part of the heat/flame/light root sources again.
    DirectX::XMFLOAT4 bodyFuel[kFinalMaxBodies]{};
    DirectX::XMFLOAT4 bodyFuelInfo[kFinalMaxBodies]{};
    // Session-level combustion summary (also CPU-side only).
    float burnClockSeconds = 0.0f;      // == session BurnTime(): elapsed combustion clock
    float fuelEndClockSeconds = 0.0f;   // projected end of the last known fuel (600 for one batch)
    float emberHeat = 0.0f;             // residual ember-bed heat 0..1
    int burningCount = 0;               // active burning members
    int consumedCount = 0;              // consumed (ash) logs
    int emberCount = 0;                 // consumed logs still warm
    // 3D right-hand firewood rack: real 3D boards matching the Jolt
    // static colliders 1010..1014 (rack_shelf, two side boards, back board, lip).
    int rackBoxCount = 0;
    RackBoxDraw rackBoxes[kFinalMaxRackBoxes]{};
    int flameCount = 0;
    DirectX::XMFLOAT4 flamePos[kFinalMaxFlames]{};
    DirectX::XMFLOAT4 flameData[kFinalMaxFlames]{};
    // [contact fire] Contact-rooted flame tongues.  Every entry is a real
    // burning Jolt contact (wood-wood with both logs burning, or wood-hot floor)
    // in world metres; the renderer's ContactFirePS raymarches these directly
    // (no free-floating legacy volume, no centroid anchor).
    //   rootPos   = (x, y, z contact point, half-width W in metres)
//   rootData  = (tongue height H in metres, phase, intensity 0..1, kind 0 wood-wood / 1 wood-floor)
//               [perf] FinalRenderer packs 1/max(H,0.01) into .w of the GPU cbuffer copy only.
    //   rootShape = (leanX, leanZ, speed, sway amplitude)  deterministic per-root style
    int rootCount = 0;
    DirectX::XMFLOAT4 rootPos[kFinalMaxFireRoots]{};
    DirectX::XMFLOAT4 rootData[kFinalMaxFireRoots]{};
    DirectX::XMFLOAT4 rootShape[kFinalMaxFireRoots]{};
    // Anchor of the legacy fire volume (legacy metres, world): the centroid
    // of the hearth logs captured at ignition.  The renderer translates the
    // legacy fire by (fireRef - live hearth-log centroid).
    bool fireRefValid = false;
    DirectX::XMFLOAT3 fireRef{ 0.0f, 0.0f, 0.0f };
    float time = 0.0f;       // physics/thermal time, also drives shader noise
    float seed = 7.0f;       // log_burn.hlsl seed
    // [polish] camera framing requested by the session: 0 = wide/default
    // (rack fully visible: gathering / held / flight), 1 = fire hero close-up
    // (burning / burned out: hearth fills the frame, rack cropped at the right).
    int viewMode = 0;
    float exposure = 1.0f;
    float ember = 1.0f;
    float relief = 1.0f;
};

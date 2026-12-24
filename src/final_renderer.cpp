// Firelight legacy renderer — D3D11 renderer implementation.
// The mesh/material loading, shader include handler and the backdrop/log draw
// code are adapted from experiments/stage3-combined/combined.cpp (read-only).
// The additions are: offscreen viewport fitted to the 1600x900 logical UI
// canvas, a live resize path, the additive flame pass, and CPU readback.

#include "final_renderer.h"
#include "i18n.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>
#include <thread>
#include <tuple>

#include <wincodec.h>
#include <dxgi1_5.h>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;
using namespace DirectX;
namespace i18n = firelight::i18n;

// -----------------------------------------------------------------------------
// stage3-flame constants: auxiliary constant buffer (b1) and fuel-volume grid.
// -----------------------------------------------------------------------------
namespace {

// Must match cbuffer FlameCB in firelight_render.hlsl (6 x float4 = 96 bytes).
struct alignas(16) FlameAuxCB {
    XMFLOAT4 boxMin;
    XMFLOAT4 boxMax;
    XMFLOAT4 fireA;   // x = time, y = emission gain, z = raymarch steps, w = seed
    XMFLOAT4 fireB;   // x = reserved, y = tight bloom weight, z = wide bloom weight, w = absorption sigma
    XMFLOAT4 postA;   // x = 1/targetW, y = 1/targetH, z = mode, w = gain
    XMFLOAT4 postB;   // xy = blur direction
    XMFLOAT4 lightPos[8];   // xyz = fire light position (metres) aggregated from the flame particles
    XMFLOAT4 lightCol[8];   // rgb = aggregated warm flux of that light column (flicker included)
    XMFLOAT4 fireC;         // round 3: x = base density floor, y = base temperature, z = particle-cloud distance, w = reserved
    // [legacy-fire] final-v13 fire bridge (must match FlameCB in firelight_render.hlsl):
    XMFLOAT4 legacyMap0;    // xyz = legacy-world offset, w = legacy units per legacy metre
    XMFLOAT4 legacyMap1;    // x = fireSample gain, y = extinction scale, z = fixed composite trim, w = mode (0 current, 1 legacy deepFolds, 2 legacy non-deepFolds)
    // [contact fire] contact-rooted tongues (must match FlameCB in firelight_render.hlsl):
    XMFLOAT4 rootPos[kFinalMaxFireRoots];    // xyz = contact root (world m), w = half-width
    XMFLOAT4 rootData[kFinalMaxFireRoots];   // x = height (m), y = phase, z = intensity 0..1, w = kind
    XMFLOAT4 rootShape[kFinalMaxFireRoots];  // x = leanX, y = leanZ, z = speed, w = sway amplitude
    XMFLOAT4 rootParams;                     // x = rootCount, y,z,w reserved
    // [fire] procedural smoke plume (must match gSmoke in FlameCB):
    XMFLOAT4 smoke;                          // x = plume base Y (above flame support), y = plume top Y, z = smoke extinction scale (0 = off), w = contact-fire alpha flag
    // [hi-res] composite/upscale constants (must match gCompA/gCompB in FlameCB):
    XMFLOAT4 compA;                          // xy = native output size, zw = internal 3D size
    XMFLOAT4 compB;                          // x = upscale mode (0 passthrough, 1 bilinear, 2 bilinear+sharpen), y = sharpen strength
};
static_assert(sizeof(FlameAuxCB) == 96 + 256 + 16 + 32 + 3 * sizeof(XMFLOAT4) * kFinalMaxFireRoots + 4 * sizeof(XMFLOAT4), "FlameAuxCB layout must match HLSL cbuffer FlameCB");

// [lighting] Contact-rooted bounce lights (must match cbuffer BounceCB : register(b3)
// in firelight_render.hlsl).  Filled per frame from the live Jolt contact roots and the
// burning logs' hot top surfaces; consumed by PSMain (logs) and EnvPS (firebox/hearth).
struct alignas(16) BounceAuxCB {
    XMFLOAT4 pos[kFinalMaxBounceLights];   // xyz = emitter (point, or segment centre), w = core radius (m)
    XMFLOAT4 col[kFinalMaxBounceLights];   // rgb = flickered warm flux * colour, w reserved
    XMFLOAT4 axis[kFinalMaxBounceLights];  // xyz = half-vector of a short line light (0 for points)
    XMFLOAT4 params;                       // x = count, y = time, z = diffuse gain, w = specular gain
    XMFLOAT4 params2;                      // x = sheen gain, y = bounce gain, z = rim gain, w = legacy particle-light gain
};
static_assert(sizeof(BounceAuxCB) == 3 * sizeof(XMFLOAT4) * kFinalMaxBounceLights + 2 * sizeof(XMFLOAT4), "BounceAuxCB layout must match HLSL cbuffer BounceCB");

// Per-frame fuel field (world box is chosen adaptively around the live flame
// particles, see buildFuelVolume); these are the fixed voxel counts.
constexpr int kFuelW = 112;
constexpr int kFuelH = 72;
constexpr int kFuelD = 28;

// Fire look constants (stage3-flame revision).  Kept together so the report can
// quote them exactly.
// stage3-flame round 2 (reports/stage3-flame/round2-README.md)
constexpr float kFireGain = 4.20f;        // HDR emission scale of the raymarch (round1: 2.20, round2: 4.10)
constexpr int   kFireSteps = 64;          // raymarch samples through the fuel box
constexpr float kFireSigma = 16.0f;       // absorption/extinction coefficient (1/m)
constexpr float kBloomTight = 0.10f;      // weight of the 1/4-res bloom when composited (round1: 0.22)
constexpr float kBloomWide = 0.12f;       // weight of the 1/8-res bloom when composited (round1: 0.28)
constexpr float kBloomThresh = 0.30f;     // bloom bright-pass threshold (emission below this does not bloom)
constexpr float kFuelNormTarget = 2.60f;  // young-fire fuel normalisation target (see render())
constexpr float kFuelNormMax = 3.30f;     // clamp of that normalisation
constexpr float kYoungEmissionBoost = 0.45f; // emission multiplier extra for young fires (flux < ~15)
// Round 3: phase-stable body + procedural bed/side tongues (see round3-README.md)
constexpr float kBaseDensity = 0.07f;     // low-density warm "lick" always present inside the fuel envelope
constexpr float kBaseTemp = 0.42f;        // temperature of that base body (deep golden-orange, never cream)
constexpr float kBedPedestal = 0.80f;     // strength of the three low bed pedestal columns (CPU fuel volume)
constexpr float kSideTongue = 1.00f;      // strength of the two procedural flank tongues
// [fire] contact-fire volume + smoke look (reports/fire/README.md).
// The flame tongues are deliberately smaller, but the volume they are marched in is
// larger than their support: CF_RADIAL_MAX reaches past the soft radial skirt (which
// is exactly zero at that reach), and every side gets an extra world-metre margin.
constexpr float kCfRadialMax = 2.45f;        // keep in sync with CF_RADIAL_MAX in contact_fire.hlsl
constexpr float kCfBoxMarginXZ = 0.045f;     // extra lateral (x/z) slack on every side (m)
constexpr float kCfBoxMarginTop = 0.070f;    // extra slack above the tallest tongue tip (m)
constexpr float kCfBoxMarginBottom = 0.030f; // extra slack below the lowest contact foot (m)
constexpr float kSmokeSigma = 0.78f;         // smoke extinction scale (1/m at soft density 1, mature fire); pass3 was 1.60 (x0.4875)

// Development-only tuning hooks: the final exe uses the constants above; setting
// FLAME_GAIN / FLAME_SIGMA / FLAME_BLOOM_T / FLAME_BLOOM_W / FLAME_BLOOM_THR /
// FLAME_NORM_TARGET / FLAME_NORM_MAX overrides them for experiments without a rebuild.
float flameTune(const char* name, float def) {
    const char* v = std::getenv(name);
    return v ? (float)std::atof(v) : def;
}

// world rack board vertex: world position/normal, texture uv, tint (rgb) + kind (a)
// [facade] attr carries the joinery/material channels added for the
// chamfered, grained rack: x = edge wear, y = grain mode, z = per-board random,
// w = AO multiplier.
struct RackVertex {
    XMFLOAT3 p, n;
    XMFLOAT2 uv;
    XMFLOAT4 tint;
    XMFLOAT4 attr;
};
// 6 inset faces + 12 chamfer strips + 8 corner triangles = 44 triangles = 132 vertices.
constexpr int kRackVertsPerBox = 132;

// [legacy-fire, world] Host anchor for the legacy fire volume.  The final-v13
// fire box was authored around one canonical hearth pile.  In 3D the
// hearth logs are arbitrary Jolt bodies among 12 rack logs, so the legacy fire
// is anchored to the centroid of the HEARTH bodies only (bodyXform[i].y = 1;
// the rack spares are excluded, held logs are excluded).  The returned count is
// the number of hearth logs; the caller shifts the legacy volume by
// (fireRef - centroid) in legacy metres.  The AABB is a conservative world
// box of the rotated log axes expanded by the butt radius, for diagnostics.
int legacyPileMetrics(const GameRenderState& st, int nb, XMFLOAT3& centroid, XMFLOAT3& mn, XMFLOAT3& mx) {
    centroid = { 0.0f, 0.0f, 0.0f };
    mn = { 1.0e9f, 1.0e9f, 1.0e9f };
    mx = { -1.0e9f, -1.0e9f, -1.0e9f };
    int count = 0;
    for (int i = 0; i < nb; ++i) {
        const XMFLOAT4& p = st.bodyPose[i];
        const XMFLOAT4& d = st.bodyDims[i];
        const XMFLOAT4& q = st.bodyQuat[i];
        // [gameplay] Keep the legacy anchor on the whole pile: core clears
        // bodyXform.y for a CONSUMED log, so membership comes from the combustion
        // flags (bit0 active | bit1 consumed) with xform.y as the pre-ignition fallback.
        const unsigned flags = (unsigned)std::lround(st.bodyFuelInfo[i].w);
        if ((flags & 3u) == 0u && st.bodyXform[i].y < 0.5f) continue; // rack spare: not part of the fire
        if (p.w > 0.5f) continue;                        // held: outside the solver / not placed
        centroid.x += p.x; centroid.y += p.y; centroid.z += p.z;
        ++count;
        const float halfLen = d.y * 0.5f, rad = d.x;
        // rotate the physics long axis (0,1,0) by quaternion q = (x,y,z,w)
        const float ax = 2.0f * (q.x * q.y - q.w * q.z);
        const float ay = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
        const float az = 2.0f * (q.y * q.z + q.w * q.x);
        for (int e = -1; e <= 1; e += 2) {
            const float P[3] = { p.x + ax * e * halfLen, p.y + ay * e * halfLen, p.z + az * e * halfLen };
            if (P[0] - rad < mn.x) mn.x = P[0] - rad; if (P[0] + rad > mx.x) mx.x = P[0] + rad;
            if (P[1] - rad < mn.y) mn.y = P[1] - rad; if (P[1] + rad > mx.y) mx.y = P[1] + rad;
            if (P[2] - rad < mn.z) mn.z = P[2] - rad; if (P[2] + rad > mx.z) mx.z = P[2] + rad;
        }
    }
    if (count > 0) { centroid.x /= count; centroid.y /= count; centroid.z /= count; }
    return count;
}

// [facade] deterministic per-box hash (no RNG state, stable captures).
inline float rackHash(uint32_t x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return (float)(x & 0x00ffffffu) * (1.0f / 16777216.0f);
}

// world: six textured faces of one rack board box.  [facade] Every board
// is now a chamfered timber (inset faces, 12 full-radius bevel strips, 8 corner
// triangles) with per-board grain UVs and edge-wear/grain attributes.  Meshes
// stay inside the Jolt collider extents (the chamfer only rounds the arrises in
// by a few millimetres), so the physics is untouched.
void buildRackVertices(const RackBoxDraw& b, RackVertex* out) {
    const float x0 = b.x0, x1 = b.x1, y0 = b.y0, y1 = b.y1, z0 = b.z0, z1 = b.z1;
    const float dx = x1 - x0, dy = y1 - y0, dz = z1 - z0;
    const int kind = b.kind;
    // aged, oiled walnut / dark oak tones (rgb multiplier over the barewood maps);
    // [facade r2] less orange, ~20% darker: weathered smoke-brown timber.
    XMFLOAT3 tone{ 0.258f, 0.196f, 0.140f };
    float bev = 0.0036f;
    int grain = 0;                       // 0 = long X, 1 = long Y, 2 = end-grain, 3 = long Z
    switch (kind) {
        case 0: tone = { 0.262f, 0.200f, 0.144f }; bev = 0.0038f; grain = 0; break;  // legacy shelf / tier planks
        // [stage14 wood niche] rough-hewn aged oak / walnut shelf boards: a
        // darker, greyer oiled-walnut tone and a much larger worn bevel (7 mm)
        // so the arrises catch the soft niche light.  Grain runs along X; the
        // two short ends map to end grain in RackPS.
        case 7: tone = { 0.232f, 0.176f, 0.128f }; bev = 0.0072f; grain = 0; break;
        case 1: tone = { 0.280f, 0.215f, 0.157f }; bev = 0.0046f; grain = 0; break;  // front lip
        case 2: tone = { 0.220f, 0.169f, 0.123f }; bev = 0.0055f; grain = 1; break;  // legs / corner posts
        case 3: tone = { 0.238f, 0.183f, 0.132f }; bev = 0.0030f; grain = 1; break;  // side / back boards
        case 4: tone = { 0.360f, 0.292f, 0.215f }; bev = 0.0022f; grain = 2; break;  // pegs
        case 5: tone = { 0.250f, 0.193f, 0.140f }; bev = 0.0048f; grain = (dx >= dz) ? 0 : 3; break; // cap rails
        default: tone = { 0.226f, 0.174f, 0.124f }; bev = 0.0030f; grain = (dx >= dz) ? 0 : 3; break; // cleats
    }
    // deterministic per-board variation from the box placement + kind
    uint32_t hsh = (uint32_t)(int)(b.x0 * 7919.0f) * 0x9E3779B1u
                 ^ (uint32_t)(int)(b.y0 * 104729.0f) * 0x85EBCA77u
                 ^ (uint32_t)(int)(b.z0 * 1299709.0f) * 0xC2B2AE3Du
                 ^ (uint32_t)(kind + 1) * 0x27D4EB2Fu;
    float rnd = rackHash(hsh);
    float rnd2 = rackHash(hsh ^ 0x68E31DA4u);
    float rnd3 = rackHash(hsh + 0x51ED270Bu);
    const float shade = 0.84f + 0.30f * rnd;
    const XMFLOAT4 tint{ tone.x * shade, tone.y * shade * (0.95f + 0.10f * rnd2), tone.z * shade * (0.92f + 0.14f * rnd3), (float)kind };
    const float T = 2.6f;                // wood tile ~0.385 m
    const float ou = rnd2 * 17.3f, ov = rnd3 * 11.7f;
    const float r = std::min(bev, 0.45f * std::min(dx, std::min(dy, dz)));

    struct UvMap { float ux, uy, uz, vx, vy, vz; int mode; };
    // UV frame of the six axis-aligned faces for the board's grain direction:
    // U runs across the grain, V along it (barewood's fibres follow texture V).
    auto mapFor = [&](int axis) -> UvMap {
        if (grain == 0) {                                   // long along X
            if (axis == 2) return { 0,1,0,  1,0,0,  0 };    // ±Z: across Y, along X
            if (axis == 1) return { 0,0,1,  1,0,0,  0 };    // ±Y: across Z, along X
            return { 0,1,0,  0,0,1,  2 };                   // ±X: end grain
        }
        if (grain == 1) {                                   // long along Y
            if (axis == 0) return { 0,0,1,  0,1,0,  1 };    // ±X: across Z, along Y
            if (axis == 2) return { 1,0,0,  0,1,0,  1 };    // ±Z: across X, along Y
            return { 1,0,0,  0,0,1,  2 };                   // ±Y: end grain
        }
        if (grain == 3) {                                   // long along Z
            if (axis == 1) return { 1,0,0,  0,0,1,  3 };    // ±Y: across X, along Z
            if (axis == 0) return { 0,1,0,  0,0,1,  3 };    // ±X: across Y, along Z
            return { 1,0,0,  0,1,0,  2 };                   // ±Z: end grain
        }
        if (axis == 2) return { 1,0,0,  0,1,0,  2 };        // pegs: end grain everywhere
        if (axis == 0) return { 0,0,1,  0,1,0,  2 };
        return { 1,0,0,  0,0,1,  2 };
    };
    int w = 0;
    auto vert = [&](XMFLOAT3 P, XMFLOAT3 N, const UvMap& m, float edge) {
        RackVertex& v = out[w++];
        v.p = P; v.n = N; v.tint = tint;
        if (grain == 2) {
            // pegs: UVs are centred on the box so the end-grain growth rings in RackPS
            // radiate from the peg's own axis, not from a random tile corner.
            const float ccx = 0.5f * (x0 + x1), ccy = 0.5f * (y0 + y1), ccz = 0.5f * (z0 + z1);
            const float cu = P.x * m.ux + P.y * m.uy + P.z * m.uz - (ccx * m.ux + ccy * m.uy + ccz * m.uz);
            const float cv = P.x * m.vx + P.y * m.vy + P.z * m.vz - (ccx * m.vx + ccy * m.vy + ccz * m.vz);
            v.uv = XMFLOAT2{ cu * T + 0.5f, cv * T + 0.5f };
        } else {
            v.uv = XMFLOAT2{ (P.x * m.ux + P.y * m.uy + P.z * m.uz) * T + ou,
                             (P.x * m.vx + P.y * m.vy + P.z * m.vz) * T + ov };
        }
        v.attr = XMFLOAT4{ edge, (float)m.mode, rnd, 1.0f };
    };
    auto quad = [&](XMFLOAT3 p0, XMFLOAT3 p1, XMFLOAT3 p2, XMFLOAT3 p3, XMFLOAT3 n, const UvMap& m, float edge) {
        vert(p0, n, m, edge); vert(p1, n, m, edge); vert(p2, n, m, edge);
        vert(p0, n, m, edge); vert(p2, n, m, edge); vert(p3, n, m, edge);
    };
    auto tri = [&](XMFLOAT3 p0, XMFLOAT3 p1, XMFLOAT3 p2, XMFLOAT3 n, const UvMap& m, float edge) {
        vert(p0, n, m, edge); vert(p1, n, m, edge); vert(p2, n, m, edge);
    };

    // ---- six inset faces ---------------------------------------------------------
    const UvMap mX = mapFor(0), mY = mapFor(1), mZ = mapFor(2);
    quad({ x0 + r, y0 + r, z1 }, { x1 - r, y0 + r, z1 }, { x1 - r, y1 - r, z1 }, { x0 + r, y1 - r, z1 }, { 0,0,1 }, mZ, 0.0f);
    quad({ x1 - r, y0 + r, z0 }, { x0 + r, y0 + r, z0 }, { x0 + r, y1 - r, z0 }, { x1 - r, y1 - r, z0 }, { 0,0,-1 }, mZ, 0.0f);
    quad({ x1, y0 + r, z1 - r }, { x1, y0 + r, z0 + r }, { x1, y1 - r, z0 + r }, { x1, y1 - r, z1 - r }, { 1,0,0 }, mX, 0.0f);
    quad({ x0, y0 + r, z0 + r }, { x0, y0 + r, z1 - r }, { x0, y1 - r, z1 - r }, { x0, y1 - r, z0 + r }, { -1,0,0 }, mX, 0.0f);
    quad({ x0 + r, y1, z1 - r }, { x1 - r, y1, z1 - r }, { x1 - r, y1, z0 + r }, { x0 + r, y1, z0 + r }, { 0,1,0 }, mY, 0.0f);
    quad({ x0 + r, y0, z0 + r }, { x1 - r, y0, z0 + r }, { x1 - r, y0, z1 - r }, { x0 + r, y0, z1 - r }, { 0,-1,0 }, mY, 0.0f);

    // ---- 4 chamfer strips parallel to X (edge wear = 1) ----------------------------
    for (int syi = -1; syi <= 1; syi += 2) for (int szi = -1; szi <= 1; szi += 2) {
        const float sy = (float)syi, sz = (float)szi;
        const float yE = sy > 0 ? y1 : y0, zE = sz > 0 ? z1 : z0;
        const float yIn = sy > 0 ? y1 - r : y0 + r, zIn = sz > 0 ? z1 - r : z0 + r;
        UvMap m{ 0, sy, sz, 1, 0, 0, (grain == 0) ? 0 : 2 };
        XMFLOAT3 n = { 0, sy, sz };
        quad({ x0 + r, yIn, zE }, { x1 - r, yIn, zE }, { x1 - r, yE, zIn }, { x0 + r, yE, zIn }, n, m, 1.0f);
    }
    // ---- 4 chamfer strips parallel to Y --------------------------------------------
    for (int sxi = -1; sxi <= 1; sxi += 2) for (int szi = -1; szi <= 1; szi += 2) {
        const float sx = (float)sxi, sz = (float)szi;
        const float xE = sx > 0 ? x1 : x0, zE = sz > 0 ? z1 : z0;
        const float xIn = sx > 0 ? x1 - r : x0 + r, zIn = sz > 0 ? z1 - r : z0 + r;
        UvMap m{ sx, 0, sz, 0, 1, 0, (grain == 1) ? 1 : 2 };
        XMFLOAT3 n = { sx, 0, sz };
        quad({ xIn, y0 + r, zE }, { xIn, y1 - r, zE }, { xE, y1 - r, zIn }, { xE, y0 + r, zIn }, n, m, 1.0f);
    }
    // ---- 4 chamfer strips parallel to Z --------------------------------------------
    for (int sxi = -1; sxi <= 1; sxi += 2) for (int syi = -1; syi <= 1; syi += 2) {
        const float sx = (float)sxi, sy = (float)syi;
        const float xE = sx > 0 ? x1 : x0, yE = sy > 0 ? y1 : y0;
        const float xIn = sx > 0 ? x1 - r : x0 + r, yIn = sy > 0 ? y1 - r : y0 + r;
        UvMap m{ sx, sy, 0, 0, 0, 1, (grain == 3) ? 3 : 2 };
        XMFLOAT3 n = { sx, sy, 0 };
        quad({ xIn, yE, z0 + r }, { xIn, yE, z1 - r }, { xE, yIn, z1 - r }, { xE, yIn, z0 + r }, n, m, 1.0f);
    }
    // ---- 8 rounded corner triangles -------------------------------------------------
    for (int sxi = -1; sxi <= 1; sxi += 2) for (int syi = -1; syi <= 1; syi += 2) for (int szi = -1; szi <= 1; szi += 2) {
        const float sx = (float)sxi, sy = (float)syi, sz = (float)szi;
        const float xE = sx > 0 ? x1 : x0, yE = sy > 0 ? y1 : y0, zE = sz > 0 ? z1 : z0;
        const float xIn = sx > 0 ? x1 - r : x0 + r, yIn = sy > 0 ? y1 - r : y0 + r, zIn = sz > 0 ? z1 - r : z0 + r;
        UvMap m{ sx, 0, 0, 0, sy, 0, 2 };
        XMFLOAT3 n = { sx, sy, sz };
        tri({ xE, yIn, zIn }, { xIn, yE, zIn }, { xIn, yIn, zE }, n, m, 1.0f);
    }
}

} // namespace

namespace {

void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[256];
        sprintf_s(buf, "HRESULT 0x%08X", (unsigned)hr);
        throw std::runtime_error(std::string("D3D/WIC failure: ") + what + " (" + buf + ")");
    }
}

double qpc_ms() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c; QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1000.0 / (double)freq.QuadPart;
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return {};
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::vector<std::string> split_ws(const std::string& s) {
    std::istringstream is(s);
    std::vector<std::string> out;
    std::string tok;
    while (is >> tok) out.push_back(tok);
    return out;
}

struct Vertex {
    XMFLOAT3 p, n, t, b;
    XMFLOAT2 uv;
    UINT chunk = 0;   // [visual] axial chunk id for the split-log burn morph
};

struct MtlDef {
    std::string name;
    std::map<std::string, std::string> keys;
};

struct ParsedMtl {
    std::vector<MtlDef> defs;
};

ParsedMtl parse_mtl(const fs::path& path) {
    std::ifstream f(path);
    if (!f) throw std::runtime_error("cannot open MTL: " + path.string());
    ParsedMtl out;
    std::string line;
    while (std::getline(f, line)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == '#') continue;
        size_t sp = s.find_first_of(" \t");
        std::string key = (sp == std::string::npos) ? s : s.substr(0, sp);
        std::string val = (sp == std::string::npos) ? "" : trim(s.substr(sp + 1));
        if (key == "newmtl") { MtlDef d; d.name = val; out.defs.push_back(d); }
        else if (!out.defs.empty() && (key == "map_Kd" || key == "norm" || key == "map_Pr" || key == "map_ao" || key == "map_Bump")) {
            out.defs.back().keys[key] = val;
        }
    }
    return out;
}

UINT parse_obj_index(const std::string& tok, int count, const char* what) {
    int idx = std::stoi(tok);
    if (idx < 0) idx = count + idx + 1;
    if (idx <= 0 || idx > count) throw std::runtime_error(std::string("OBJ index out of range for ") + what);
    return (UINT)(idx - 1);
}

struct ParsedMesh {
    std::vector<Vertex> verts;
    std::vector<uint32_t> indices;
    std::vector<FinalRenderer::Group> groups;
    std::string mtllib;
    int triangles = 0;
};

ParsedMesh load_obj_clean(const fs::path& objPath) {
    std::ifstream f(objPath);
    if (!f) throw std::runtime_error("cannot open OBJ: " + objPath.string());
    std::vector<XMFLOAT3> vp, vn;
    std::vector<XMFLOAT2> vt;
    std::string mtllib, curMat;
    struct Tri { UINT v[3], t[3], n[3]; std::string mat; };
    std::vector<Tri> tris;
    std::string line;
    while (std::getline(f, line)) {
        std::string s = trim(line);
        if (s.empty() || s[0] == '#') continue;
        auto tok = split_ws(s);
        if (tok[0] == "v" && tok.size() >= 4) vp.push_back({ std::stof(tok[1]), std::stof(tok[2]), std::stof(tok[3]) });
        else if (tok[0] == "vt" && tok.size() >= 3) vt.push_back({ std::stof(tok[1]), std::stof(tok[2]) });
        else if (tok[0] == "vn" && tok.size() >= 4) vn.push_back({ std::stof(tok[1]), std::stof(tok[2]), std::stof(tok[3]) });
        else if (tok[0] == "mtllib" && tok.size() >= 2) mtllib = trim(s.substr(s.find_first_of(" \t") + 1));
        else if (tok[0] == "usemtl" && tok.size() >= 2) curMat = trim(s.substr(s.find_first_of(" \t") + 1));
        else if (tok[0] == "f") {
            if (tok.size() != 4) throw std::runtime_error("OBJ: only triangles expected");
            Tri t{}; t.mat = curMat;
            for (int k = 0; k < 3; ++k) {
                const std::string& c = tok[k + 1];
                size_t p1 = c.find('/');
                size_t p2 = (p1 == std::string::npos) ? std::string::npos : c.find('/', p1 + 1);
                if (p1 == std::string::npos) throw std::runtime_error("OBJ: face corner without UV/normal");
                std::string sv = c.substr(0, p1);
                std::string st = c.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1);
                std::string sn = (p2 == std::string::npos) ? "" : c.substr(p2 + 1);
                t.v[k] = parse_obj_index(sv, (int)vp.size(), "v");
                t.t[k] = parse_obj_index(st, (int)vt.size(), "vt");
                t.n[k] = parse_obj_index(sn, (int)vn.size(), "vn");
            }
            tris.push_back(t);
        }
    }
    if (tris.empty()) throw std::runtime_error("OBJ contains no faces");
    ParsedMesh mesh;
    mesh.mtllib = mtllib;
    mesh.triangles = (int)tris.size();

    std::map<std::tuple<UINT, UINT, UINT>, uint32_t> vmap;
    std::vector<uint32_t> triVerts(tris.size() * 3);
    auto getVert = [&](UINT vi, UINT ti, UINT ni) -> uint32_t {
        auto key = std::make_tuple(vi, ti, ni);
        auto it = vmap.find(key);
        if (it != vmap.end()) return it->second;
        Vertex v{};
        v.p = vp[vi]; v.uv = vt[ti]; v.n = vn[ni];
        v.t = { 0, 0, 0 }; v.b = { 0, 0, 0 };
        uint32_t id = (uint32_t)mesh.verts.size();
        mesh.verts.push_back(v);
        vmap.emplace(key, id);
        return id;
    };
    for (size_t fi = 0; fi < tris.size(); ++fi) {
        for (int k = 0; k < 3; ++k) triVerts[fi * 3 + k] = getVert(tris[fi].v[k], tris[fi].t[k], tris[fi].n[k]);
    }
    // per-vertex tangent accumulation from UVs (identical to stage3-combined)
    for (size_t fi = 0; fi < tris.size(); ++fi) {
        uint32_t ia = triVerts[fi * 3 + 0], ib = triVerts[fi * 3 + 1], ic = triVerts[fi * 3 + 2];
        const Vertex& A = mesh.verts[ia]; const Vertex& B = mesh.verts[ib]; const Vertex& C = mesh.verts[ic];
        XMFLOAT3 e1{ B.p.x - A.p.x, B.p.y - A.p.y, B.p.z - A.p.z };
        XMFLOAT3 e2{ C.p.x - A.p.x, C.p.y - A.p.y, C.p.z - A.p.z };
        float du1 = B.uv.x - A.uv.x, dv1 = B.uv.y - A.uv.y;
        float du2 = C.uv.x - A.uv.x, dv2 = C.uv.y - A.uv.y;
        float det = du1 * dv2 - du2 * dv1;
        if (fabsf(det) < 1e-14f) continue;
        float r = 1.0f / det;
        XMFLOAT3 T{ (e1.x * dv2 - e2.x * dv1) * r, (e1.y * dv2 - e2.y * dv1) * r, (e1.z * dv2 - e2.z * dv1) * r };
        XMFLOAT3 Bobj{ (e2.x * du1 - e1.x * du2) * r, (e2.y * du1 - e1.y * du2) * r, (e2.z * du1 - e1.z * du2) * r };
        XMFLOAT3 Bimg{ -Bobj.x, -Bobj.y, -Bobj.z };
        for (uint32_t id : { ia, ib, ic }) {
            mesh.verts[id].t.x += T.x; mesh.verts[id].t.y += T.y; mesh.verts[id].t.z += T.z;
            mesh.verts[id].b.x += Bimg.x; mesh.verts[id].b.y += Bimg.y; mesh.verts[id].b.z += Bimg.z;
        }
    }
    for (auto& v : mesh.verts) {
        float lt = sqrtf(v.t.x * v.t.x + v.t.y * v.t.y + v.t.z * v.t.z);
        if (lt < 1e-12f) { v.t = { 1, 0, 0 }; } else { v.t.x /= lt; v.t.y /= lt; v.t.z /= lt; }
        float lb = sqrtf(v.b.x * v.b.x + v.b.y * v.b.y + v.b.z * v.b.z);
        if (lb < 1e-12f) { v.b = { 0, 0, 1 }; } else { v.b.x /= lb; v.b.y /= lb; v.b.z /= lb; }
    }

    const char* order[] = { "log_bark", "log_endgrain", "log_barewood" };
    const int kindForOrder[] = { 0, 1, 2 };
    for (int oi = 0; oi < 3; ++oi) {
        FinalRenderer::Group g; g.material = order[oi]; g.kind = kindForOrder[oi];
        g.start = (UINT)mesh.indices.size();
        for (size_t fi = 0; fi < tris.size(); ++fi) {
            if (tris[fi].mat != order[oi]) continue;
            for (int k = 0; k < 3; ++k) mesh.indices.push_back(triVerts[fi * 3 + k]);
        }
        g.count = (UINT)mesh.indices.size() - g.start;
        if (g.count > 0) mesh.groups.push_back(g);
    }
    for (const auto& t : tris) {
        bool known = t.mat == "log_bark" || t.mat == "log_endgrain" || t.mat == "log_barewood";
        if (!known) throw std::runtime_error("OBJ: unknown material '" + t.mat + "'");
    }
    return mesh;
}

class FileInclude : public ID3DInclude {
public:
    explicit FileInclude(fs::path base) : base_(std::move(base)) {}
    HRESULT __stdcall Open(D3D_INCLUDE_TYPE, LPCSTR n, LPCVOID, LPCVOID* d, UINT* b) override {
        fs::path p = base_ / n;
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        if (!f) return E_FAIL;
        std::streamsize nbytes = f.tellg();
        f.seekg(0, std::ios::beg);
        char* buf = new char[(size_t)nbytes];
        if (!f.read(buf, nbytes)) { delete[] buf; return E_FAIL; }
        *d = buf; *b = (UINT)nbytes;
        return S_OK;
    }
    HRESULT __stdcall Close(LPCVOID d) override { delete[] (const char*)d; return S_OK; }
private:
    fs::path base_;
};

ComPtr<ID3DBlob> compile_entry(const fs::path& path, const char* entry, const char* target,
                               D3D_SHADER_MACRO* macros, FileInclude& inc, std::string& log,
                               UINT optLevel = D3DCOMPILE_OPTIMIZATION_LEVEL3) {
    ComPtr<ID3DBlob> blob, err;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | optLevel;
    double tCompile0 = qpc_ms();
    HRESULT hr = D3DCompileFromFile(path.c_str(), macros, &inc, entry, target, flags, 0, &blob, &err);
    if (FAILED(hr)) {
        std::string msg = "shader compile failed";
        if (err) msg += ": " + std::string((const char*)err->GetBufferPointer(), err->GetBufferSize());
        throw std::runtime_error(msg);
    }
    if (err && err->GetBufferSize() > 0) {
        log += "  compiler notes: " + std::string((const char*)err->GetBufferPointer(), err->GetBufferSize()) + "\n";
    }
    char buf[256];
    sprintf_s(buf, "  compiled %s %s %s (%zu bytes, %.0f ms)\n", path.filename().string().c_str(), entry, target, (size_t)blob->GetBufferSize(), qpc_ms() - tCompile0);
    log += buf;
    return blob;
}

} // namespace

// -----------------------------------------------------------------------------
// WIC helpers
// -----------------------------------------------------------------------------
FinalImageRGBA finalLoadImageWic(IWICImagingFactory* wic, const fs::path& path) {
    ComPtr<IWICBitmapDecoder> dec;
    check(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec),
          ("WIC decoder: " + path.string()).c_str());
    ComPtr<IWICBitmapFrameDecode> frame;
    check(dec->GetFrame(0, &frame), "WIC GetFrame");
    UINT w = 0, h = 0;
    check(frame->GetSize(&w, &h), "WIC GetSize");
    ComPtr<IWICFormatConverter> conv;
    check(wic->CreateFormatConverter(&conv), "WIC CreateFormatConverter");
    check(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                           WICBitmapPaletteTypeCustom), "WIC FormatConverter Initialize");
    FinalImageRGBA img;
    img.width = (int)w; img.height = (int)h;
    img.px.resize((size_t)w * h * 4);
    check(conv->CopyPixels(nullptr, w * 4, (UINT)img.px.size(), img.px.data()), "WIC CopyPixels");
    return img;
}

void finalSavePngWic(IWICImagingFactory* wic, const fs::path& path,
                     const std::vector<uint8_t>& bgra, int w, int h) {
    if (path.has_parent_path()) fs::create_directories(path.parent_path());
    ComPtr<IWICStream> stream;
    check(wic->CreateStream(&stream), "WIC CreateStream");
    check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "WIC InitializeFromFilename(out)");
    ComPtr<IWICBitmapEncoder> enc;
    check(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc), "WIC CreateEncoder(PNG)");
    check(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache), "WIC encoder Initialize");
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    check(enc->CreateNewFrame(&frame, &props), "WIC CreateNewFrame");
    check(frame->Initialize(props.Get()), "WIC frame Initialize");
    check(frame->SetSize((UINT)w, (UINT)h), "WIC SetSize");
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    check(frame->SetPixelFormat(&fmt), "WIC SetPixelFormat");
    if (fmt != GUID_WICPixelFormat32bppBGRA) throw std::runtime_error("WIC encoder did not accept BGRA8");
    check(frame->WritePixels((UINT)h, (UINT)w * 4, (UINT)bgra.size(), const_cast<uint8_t*>(bgra.data())), "WIC WritePixels");
    check(frame->Commit(), "WIC frame Commit");
    check(enc->Commit(), "WIC encoder Commit");
    check(stream->Commit(STGC_DEFAULT), "WIC stream Commit");
}

// -----------------------------------------------------------------------------
// Setup
// -----------------------------------------------------------------------------
ComPtr<ID3D11ShaderResourceView> FinalRenderer::makeWhiteSrv() {
    D3D11_TEXTURE2D_DESC td{};
    td.Width = td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_IMMUTABLE;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    uint8_t px[4] = { 255, 255, 255, 255 };
    D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = px; sd.SysMemPitch = 4;
    ComPtr<ID3D11Texture2D> tex;
    check(device_->CreateTexture2D(&td, &sd, &tex), "CreateTexture2D(white)");
    ComPtr<ID3D11ShaderResourceView> srv;
    check(device_->CreateShaderResourceView(tex.Get(), nullptr, &srv), "CreateSRV(white)");
    return srv;
}

// ---- [environment] CC0 texture loading for env_render.hlsl -----------------
// Same job as FinalRenderer::makeSrv (WIC decode -> RGBA8 + mips -> SRV), but
// decodes with WICDecodeMetadataCacheOnDemand: three of the CC0 JPEGs
// (medieval_red_brick_diff_2k.jpg, medieval_red_brick_rough_2k.jpg,
// burned_ground_01_nor_dx_2k.jpg) fail WIC's eager metadata parse with
// E_INVALIDARG.  The shared makeSrv/finalLoadImageWic path (OnLoad) is left
// untouched for the log materials.
static ComPtr<ID3D11ShaderResourceView> envMakeSrv(ID3D11Device* device, ID3D11DeviceContext* ctx,
                                                   IWICImagingFactory* wic, const fs::path& path, const char* label,
                                                   std::string& log)
{
    double t0 = qpc_ms();
    ComPtr<IWICBitmapDecoder> dec;
    check(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec),
          ("env WIC decoder " + path.string()).c_str());
    ComPtr<IWICBitmapFrameDecode> frame;
    check(dec->GetFrame(0, &frame), "env WIC GetFrame");
    UINT w = 0, h = 0;
    check(frame->GetSize(&w, &h), "env WIC GetSize");
    ComPtr<IWICFormatConverter> conv;
    check(wic->CreateFormatConverter(&conv), "env WIC CreateFormatConverter");
    check(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                           WICBitmapPaletteTypeCustom), "env WIC FormatConverter Initialize");
    std::vector<uint8_t> px((size_t)w * h * 4);
    check(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()), "env WIC CopyPixels");
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h; td.MipLevels = 0; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
    ComPtr<ID3D11Texture2D> tex;
    check(device->CreateTexture2D(&td, nullptr, &tex), "env CreateTexture2D");
    ctx->UpdateSubresource(tex.Get(), 0, nullptr, px.data(), w * 4, 0);
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = td.Format; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0; sd.Texture2D.MipLevels = (UINT)-1;
    ComPtr<ID3D11ShaderResourceView> srv;
    check(device->CreateShaderResourceView(tex.Get(), &sd, &srv), "env CreateSRV");
    ctx->GenerateMips(srv.Get());
    char buf[512];
    sprintf_s(buf, "  env texture %-20s %4ux%-4u +mips [%.0f ms] %s\n", label, w, h, qpc_ms() - t0, path.filename().string().c_str());
    log += buf;
    return srv;
}

ComPtr<ID3D11ShaderResourceView> FinalRenderer::makeSrv(IWICImagingFactory* wic, const fs::path& path,
                                                        const char* label, bool mips, bool /*compress*/) {
    double t0 = qpc_ms();
    FinalImageRGBA img = finalLoadImageWic(wic, path);
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)img.width; td.Height = (UINT)img.height;
    td.MipLevels = mips ? 0 : 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | (mips ? D3D11_BIND_RENDER_TARGET : 0);
    td.MiscFlags = mips ? D3D11_RESOURCE_MISC_GENERATE_MIPS : 0;
    ComPtr<ID3D11Texture2D> tex;
    if (mips) {
        check(device_->CreateTexture2D(&td, nullptr, &tex), "CreateTexture2D(mips)");
        ctx_->UpdateSubresource(tex.Get(), 0, nullptr, img.px.data(), (UINT)img.width * 4, 0);
    } else {
        D3D11_SUBRESOURCE_DATA sd{}; sd.pSysMem = img.px.data(); sd.SysMemPitch = (UINT)img.width * 4;
        check(device_->CreateTexture2D(&td, &sd, &tex), "CreateTexture2D");
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = td.Format; sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0; sd.Texture2D.MipLevels = mips ? (UINT)-1 : 1;
    ComPtr<ID3D11ShaderResourceView> srv;
    check(device_->CreateShaderResourceView(tex.Get(), &sd, &srv), "CreateShaderResourceView");
    if (mips) ctx_->GenerateMips(srv.Get());
    char buf[512];
    sprintf_s(buf, "  texture %-34s %dx%d%s [%.0f ms] %s\n", label, img.width, img.height,
              mips ? " +mips" : "", qpc_ms() - t0, fs::path(path).filename().string().c_str());
    initLog += buf;
    return srv;
}

FinalRenderer::Material* FinalRenderer::materialFor(const std::string& name) {
    for (auto& m : materials_) if (m.name == name) return &m;
    throw std::runtime_error("material not found: " + name);
}

FinalRenderer::Material* FinalRenderer::splitMaterialFor(const std::string& name) {
    for (auto& m : splitMaterials_) if (m.name == name) return &m;
    throw std::runtime_error("split material not found: " + name);
}

void FinalRenderer::init(IWICImagingFactory* wic, const FinalRendererConfig& cfg) {
    double tInit = qpc_ms();
    width_ = cfg.width; height_ = cfg.height;
    // [shell] Progress fractions cover the whole interactive startup.
    // The offscreen --capture path leaves cfg.progress null; all work below is
    // otherwise unchanged.
    auto report = [&](float fraction, const wchar_t* status, const wchar_t* detail) {
        if (cfg.progress) cfg.progress->OnProgress(fraction, status, detail);
    };
    report(0.114f, i18n::T(i18n::StrId::ProgInitializingGraphics), i18n::T(i18n::StrId::ProgDirect3D11Detail));

    // ---- [portable] D3D11 device selection -------------------------------
    // 1. Hardware GPU (D3D_DRIVER_TYPE_HARDWARE), exactly as before.
    // 2. If hardware device creation fails (no usable adapter / driver) the app
    //    automatically falls back to the Microsoft WARP software rasterizer.
    // 3. --software-render or FIRELIGHT_FORCE_WARP=1 forces WARP (QA / no-GPU use).
    // Shaders are compiled at runtime with D3DCompileFromFile; WARP supports the
    // SM 5.0 feature set the renderer needs (tested: see reports/portable).
    const bool cliForceWarp = cfg.forceWarp;
    const char* envForceWarpRaw = std::getenv("FIRELIGHT_FORCE_WARP");
    const bool envForceWarp = envForceWarpRaw && envForceWarpRaw[0] && std::strcmp(envForceWarpRaw, "0") != 0;
    const bool forceWarp = cliForceWarp || envForceWarp;
    const char* simNoGpuRaw = std::getenv("FIRELIGHT_SIMULATE_NO_GPU");
    const bool simulateNoGpu = simNoGpuRaw && simNoGpuRaw[0] && std::strcmp(simNoGpuRaw, "0") != 0;
    softwareRenderer = false;
    softwareForced = false;
    hardwareAttemptFailed = false;
    adapterVendorId = 0;
    adapterDeviceId = 0;
    renderBackendReason.clear();
    D3D_FEATURE_LEVEL got{};
    D3D_FEATURE_LEVEL hwLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL warpLevels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    bool haveDevice = false;
    HRESULT hrHw = E_FAIL;
    std::string hwAttemptNote;
    if (!forceWarp && !simulateNoGpu) {
        hrHw = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                 hwLevels, 2, D3D11_SDK_VERSION, &device_, &got, &ctx_);
        if (FAILED(hrHw)) hrHw = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                                   &hwLevels[1], 1, D3D11_SDK_VERSION, &device_, &got, &ctx_);
        if (SUCCEEDED(hrHw)) {
            // A "hardware" device that resolves to a DXGI software adapter is not a
            // usable hardware GPU for our purpose: treat it as no hardware and use WARP.
            ComPtr<IDXGIDevice> probeDev;
            ComPtr<IDXGIAdapter> probeAdapter;
            ComPtr<IDXGIAdapter1> probeAdapter1;
            DXGI_ADAPTER_DESC1 probeDesc{};
            if (SUCCEEDED(device_.As(&probeDev)) && SUCCEEDED(probeDev->GetAdapter(&probeAdapter)) &&
                SUCCEEDED(probeAdapter.As(&probeAdapter1)) && SUCCEEDED(probeAdapter1->GetDesc1(&probeDesc))) {
                if (probeDesc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) {
                    char nb[256] = {};
                    WideCharToMultiByte(CP_UTF8, 0, probeDesc.Description, -1, nb, sizeof(nb), nullptr, nullptr);
                    hwAttemptNote = std::string("hardware request resolved to DXGI software adapter \"") + nb + "\"";
                    hrHw = DXGI_ERROR_UNSUPPORTED;
                }
            }
            if (SUCCEEDED(hrHw)) haveDevice = true;
            else { ctx_.Reset(); device_.Reset(); }
        }
    }
    if (!haveDevice) {
        if (forceWarp) {
            softwareForced = true;
            hardwareAttemptFailed = false;
            renderBackendReason = cliForceWarp ? "forced by --software-render; hardware GPU bypassed" : "forced by FIRELIGHT_FORCE_WARP; hardware GPU bypassed";
        } else if (simulateNoGpu) {
            softwareForced = false;
            hardwareAttemptFailed = false;
            renderBackendReason = "No GPU detected (QA simulation: FIRELIGHT_SIMULATE_NO_GPU skips the hardware attempt and enters the automatic WARP fallback path)";
        } else {
            softwareForced = false;
            hardwareAttemptFailed = true;
            char buf[512];
            sprintf_s(buf, "hardware D3D11CreateDevice failed hr=0x%08X%s%s", (unsigned)hrHw,
                      hwAttemptNote.empty() ? "" : "; ", hwAttemptNote.c_str());
            renderBackendReason = buf;
        }
        // WARP software rasterizer.  Try FL 11.1 first, then FL 11.0 (SM5 shaders).
        HRESULT hrWarp = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                           warpLevels, 2, D3D11_SDK_VERSION, &device_, &got, &ctx_);
        if (FAILED(hrWarp)) hrWarp = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                                       &warpLevels[1], 1, D3D11_SDK_VERSION, &device_, &got, &ctx_);
        if (FAILED(hrWarp)) {
            char eb[768];
            sprintf_s(eb, "D3D11 device creation failed: %s; WARP software fallback (D3D_DRIVER_TYPE_WARP) also failed hr=0x%08X", renderBackendReason.c_str(), (unsigned)hrWarp);
            throw std::runtime_error(eb);
        }
        softwareRenderer = true;
    }
    featureLevel = (UINT)got;
    {
        ComPtr<IDXGIDevice> dxgiDev; ComPtr<IDXGIAdapter> adapter; DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(device_.As(&dxgiDev)) && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && SUCCEEDED(adapter->GetDesc(&desc))) {
            char nb[256];
            int n = WideCharToMultiByte(CP_UTF8, 0, desc.Description, -1, nb, sizeof(nb), nullptr, nullptr);
            gpuName = (n > 0) ? std::string(nb, (size_t)(n - 1)) : std::string();
            vramMB = (size_t)(desc.DedicatedVideoMemory / (1024ull * 1024ull));
            adapterVendorId = desc.VendorId;
            adapterDeviceId = desc.DeviceId;
        }
    }
    if (gpuName.empty() && softwareRenderer) gpuName = "Microsoft WARP software rasterizer";
    {
        char buf[768];
        sprintf_s(buf, "GPU: %s | VRAM %zu MB | feature level 0x%X\n", gpuName.c_str(), vramMB, featureLevel);
        initLog += buf;
        sprintf_s(buf, "renderer-backend: backend=%s software=%d forced=%d hardware_attempt_failed=%d adapter_vendor=0x%04X adapter_device=0x%04X feature_level=0x%X reason=\"%s\"\n",
                  softwareRenderer ? "warp" : "hardware", (int)softwareRenderer, (int)softwareForced, (int)hardwareAttemptFailed,
                  adapterVendorId, adapterDeviceId, featureLevel, renderBackendReason.c_str());
        initLog += buf;
        if (softwareRenderer) {
            if (softwareForced) {
                initLog += "renderer-backend: WARP software rendering active (forced; hardware GPU bypassed) — no GPU is used for rendering. Adapter is the Microsoft WARP software rasterizer (D3D_DRIVER_TYPE_WARP).\n";
            } else {
                initLog += "renderer-backend: No GPU detected — WARP software rendering active. Continuing with the Microsoft WARP software rasterizer (D3D_DRIVER_TYPE_WARP); all rendering runs on the CPU.\n";
            }
        } else {
            initLog += "renderer-backend: hardware GPU rendering active.\n";
        }
    }
    report(0.132f, i18n::T(i18n::StrId::ProgGraphicsDeviceReady),
           i18n::T(softwareRenderer ? i18n::StrId::ProgWarpSoftwareDetail : i18n::StrId::ProgHardwareD3D11Detail));

    report(0.136f, i18n::T(i18n::StrId::ProgReadingGeometry), i18n::T(i18n::StrId::ProgLogAndRackModelsDetail));
    ParsedMesh mesh = load_obj_clean(cfg.objPath);
    vertexCount = mesh.verts.size();
    meshTriangles = mesh.triangles;
    groupCount = (int)mesh.groups.size();
    groups_ = mesh.groups;
    {
        char buf[384];
        sprintf_s(buf, "OBJ: %zu verts, %d triangles, %d material groups (%s)\n", vertexCount, meshTriangles, groupCount, cfg.objPath.string().c_str());
        initLog += buf;
    }
    report(0.158f, i18n::T(i18n::StrId::ProgLoadingMaterials), i18n::T(i18n::StrId::ProgBarkAndWoodDetail));

    fs::path mtlPath = cfg.objPath.parent_path() / mesh.mtllib;
    ParsedMtl pm = parse_mtl(mtlPath);
    fs::path mtlDir = mtlPath.parent_path();
    whiteSrv_ = makeWhiteSrv();
    materials_.resize(pm.defs.size());
    for (size_t i = 0; i < pm.defs.size(); ++i) {
        materials_[i].name = pm.defs[i].name;
        const auto& keys = pm.defs[i].keys;
        auto req = [&](const std::string& key, bool optional, const char* label) -> ComPtr<ID3D11ShaderResourceView> {
            auto it = keys.find(key);
            if (it == keys.end()) {
                if (optional) return nullptr;
                throw std::runtime_error("material " + pm.defs[i].name + " lacks " + key);
            }
            fs::path p = fs::path(it->second);
            if (p.is_relative()) p = mtlDir / p;
            std::string lab = pm.defs[i].name + " " + label;
            return makeSrv(wic, p, lab.c_str(), true, false);
        };
        materials_[i].albedo = req("map_Kd", false, "albedo");
        materials_[i].normal = req("norm", false, "normal");
        materials_[i].rough = req("map_Pr", false, "roughness");
        materials_[i].ao = req("map_ao", true, "ao");
        if (!materials_[i].ao) materials_[i].ao = whiteSrv_;
        report(0.158f + 0.060f * (float)(i + 1) / (float)pm.defs.size(), i18n::T(i18n::StrId::ProgLoadingMaterials), i18n::T(i18n::StrId::ProgLogModelTexturesDetail));
    }

    // ---- [splitwood] four real split-log meshes + their PBR maps --------
    // The round log.obj/materials above remain loaded only for the rack boards and
    // env texture root.  Every dynamic body is drawn from one of these variants.
    {
        if (cfg.splitwoodDir.empty()) throw std::runtime_error("splitwoodDir not configured");
        report(0.222f, i18n::T(i18n::StrId::ProgAssemblingLogs), i18n::T(i18n::StrId::ProgFourWoodsPrepareDetail));
        ParsedMtl spm = parse_mtl(cfg.splitwoodDir / L"splitwood.mtl");
        splitMaterials_.clear();
        splitMaterials_.resize(spm.defs.size());
        for (size_t i = 0; i < spm.defs.size(); ++i) {
            splitMaterials_[i].name = spm.defs[i].name;
            const auto& keys = spm.defs[i].keys;
            auto req = [&](const std::string& key, bool optional, const char* label) -> ComPtr<ID3D11ShaderResourceView> {
                auto it = keys.find(key);
                if (it == keys.end()) {
                    if (optional) return nullptr;
                    throw std::runtime_error("split material " + spm.defs[i].name + " lacks " + key);
                }
                fs::path p = fs::path(it->second);
                if (p.is_relative()) p = cfg.splitwoodDir / p;
                std::string lab = "split " + spm.defs[i].name + " " + label;
                return makeSrv(wic, p, lab.c_str(), true, false);
            };
            splitMaterials_[i].albedo = req("map_Kd", false, "albedo");
            splitMaterials_[i].normal = req("norm", false, "normal");
            splitMaterials_[i].rough = req("map_Pr", false, "roughness");
            splitMaterials_[i].ao = req("map_ao", true, "ao");
            if (!splitMaterials_[i].ao) splitMaterials_[i].ao = whiteSrv_;
        }
        static const wchar_t* kSplitFiles[4] = {
            L"split_quarter_oak.obj", L"split_quarter_ash.obj",
            L"split_half_birch.obj", L"split_kindling_birch.obj"
        };
        static const char* kSplitNames[4] = {
            "split_quarter_oak", "split_quarter_ash", "split_half_birch", "split_kindling_birch"
        };
        // [visual] V7_CHUNKS must match firelight_render.hlsl.  A chunk is a
        // contiguous axial slice of the raw wedge; boundary vertices are duplicated
        // per chunk so one index buffer + one draw per body/material still draws the
        // whole log.  The VS reads the chunk id per vertex and morphs that slice.
        constexpr int kVisualChunks = 12;
        const float kSplitLengths[4] = { 0.40f, 0.36f, 0.42f, 0.30f };
        for (int v = 0; v < 4; ++v) {
            ParsedMesh sm = load_obj_clean(cfg.splitwoodDir / kSplitFiles[v]);
            SplitMeshBuffers& out = splitMeshes_[v];
            out.name = kSplitNames[v];
            out.groups = sm.groups;
            out.triangles = sm.triangles;
            out.vertices = sm.verts.size();
            std::vector<Vertex> chunkVerts;
            chunkVerts.reserve(sm.verts.size() + 2048);
            std::vector<uint32_t> chunkIndices(sm.indices.size(), 0);
            std::vector<int> remap(sm.verts.size() * (size_t)kVisualChunks, -1);
            const float invLen = 1.0f / kSplitLengths[v];
            for (size_t t = 0; t + 2 < sm.indices.size(); t += 3) {
                const uint32_t i0 = sm.indices[t], i1 = sm.indices[t + 1], i2 = sm.indices[t + 2];
                const float cx = (sm.verts[i0].p.x + sm.verts[i1].p.x + sm.verts[i2].p.x) * (1.0f / 3.0f);
                int c = (int)std::floor((cx * invLen + 0.5f) * (float)kVisualChunks);
                c = std::clamp(c, 0, kVisualChunks - 1);
                const uint32_t idx[3] = { i0, i1, i2 };
                for (int k = 0; k < 3; ++k) {
                    const size_t key = (size_t)idx[k] * (size_t)kVisualChunks + (size_t)c;
                    if (remap[key] < 0) {
                        Vertex cv = sm.verts[idx[k]];
                        cv.chunk = (UINT)c;
                        remap[key] = (int)chunkVerts.size();
                        chunkVerts.push_back(cv);
                    }
                    chunkIndices[t + (size_t)k] = (uint32_t)remap[key];
                }
            }
            out.bufferVertices = chunkVerts.size();
            D3D11_BUFFER_DESC svbd{}; svbd.ByteWidth = (UINT)(chunkVerts.size() * sizeof(Vertex));
            svbd.Usage = D3D11_USAGE_IMMUTABLE; svbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            D3D11_SUBRESOURCE_DATA svd{}; svd.pSysMem = chunkVerts.data();
            check(device_->CreateBuffer(&svbd, &svd, &out.vb), "CreateBuffer(split VB)");
            D3D11_BUFFER_DESC sibd{}; sibd.ByteWidth = (UINT)(chunkIndices.size() * sizeof(uint32_t));
            sibd.Usage = D3D11_USAGE_IMMUTABLE; sibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
            D3D11_SUBRESOURCE_DATA sidd{}; sidd.pSysMem = chunkIndices.data();
            check(device_->CreateBuffer(&sibd, &sidd, &out.ib), "CreateBuffer(split IB)");
            char buf[448];
            sprintf_s(buf, "split mesh[%d] %-22s %zu verts (chunked %zu), %d tris, %zu material groups (%s)\n",
                      v, out.name.c_str(), out.vertices, out.bufferVertices, out.triangles, out.groups.size(),
                      (cfg.splitwoodDir / kSplitFiles[v]).string().c_str());
            initLog += buf;
            wchar_t pdetail[64];
            swprintf_s(pdetail, i18n::T(i18n::StrId::ProgFourWoodsDetail), v + 1);
            report(0.222f + 0.068f * (float)(v + 1) / 4.0f, i18n::T(i18n::StrId::ProgAssemblingLogs), pdetail);
        }
    }
    report(0.292f, i18n::T(i18n::StrId::ProgLoadingTextures), i18n::T(i18n::StrId::ProgCharcoalAndAshDetail));
    charSrv_ = makeSrv(wic, cfg.charPath, "char palette (charred_wood)", true, false);
    ashSrv_ = makeSrv(wic, cfg.ashPath, "ash palette (burned_ground_01)", true, false);
    report(0.312f, i18n::T(i18n::StrId::ProgLoadingTextures), i18n::T(i18n::StrId::ProgHearthMaterialsZeroDetail));

    // ---- [environment] 18 CC0 material maps for env_render.hlsl (t6..t23) ----
    // Order = register order of env_render.hlsl: brick D,N,R,H,AO; rock D,N,R,H,AO;
    // ash D,N,R,H; sand D,N,R,H.  ~240 MiB VRAM, WIC decode is OnDemand (see envMakeSrv).
    {
        struct EnvTexDef { const wchar_t* rel; const char* label; };
        static const EnvTexDef envTexDefs[] = {
            { L"brick_fired_clay/medieval_red_brick_diff_2k.jpg", "env brick diffuse" },
            { L"brick_fired_clay/medieval_red_brick_nor_dx_2k.jpg", "env brick normal" },
            { L"brick_fired_clay/medieval_red_brick_rough_2k.jpg", "env brick rough" },
            { L"brick_fired_clay/medieval_red_brick_disp_2k.jpg", "env brick height" },
            { L"brick_fired_clay/medieval_red_brick_ao_2k.jpg", "env brick AO" },
            { L"rock_surface/rock_surface_diff_1k.jpg", "env rock diffuse" },
            { L"rock_surface/rock_surface_nor_dx_1k.jpg", "env rock normal" },
            { L"rock_surface/rock_surface_rough_1k.jpg", "env rock rough" },
            { L"rock_surface/rock_surface_disp_1k.jpg", "env rock height" },
            { L"rock_surface/rock_surface_ao_1k.jpg", "env rock AO" },
            { L"ash_burned_ground/burned_ground_01_diff_2k.jpg", "env ash diffuse" },
            { L"ash_burned_ground/burned_ground_01_nor_dx_2k.jpg", "env ash normal" },
            { L"ash_burned_ground/burned_ground_01_rough_2k.jpg", "env ash rough" },
            { L"ash_burned_ground/burned_ground_01_disp_2k.jpg", "env ash height" },
            { L"sand_01/sand_01_diff_1k.jpg", "env sand diffuse" },
            { L"sand_01/sand_01_nor_dx_1k.jpg", "env sand normal" },
            { L"sand_01/sand_01_rough_1k.jpg", "env sand rough" },
            { L"sand_01/sand_01_disp_1k.jpg", "env sand height" },
        };
        fs::path texRoot = cfg.objPath.parent_path() / L"textures";   // assets/log_model/textures
        envSrvs_.clear();
        constexpr size_t kEnvTexCount = sizeof(envTexDefs) / sizeof(envTexDefs[0]);
        for (size_t ei = 0; ei < kEnvTexCount; ++ei) {
            const EnvTexDef& et = envTexDefs[ei];
            wchar_t tdetail[96];
            swprintf_s(tdetail, i18n::T(i18n::StrId::ProgHearthMaterialsDetail), ei, kEnvTexCount);
            report(0.312f + 0.146f * (float)ei / (float)kEnvTexCount, i18n::T(i18n::StrId::ProgLoadingTextures), tdetail);
            envSrvs_.push_back(envMakeSrv(device_.Get(), ctx_.Get(), wic, texRoot / et.rel, et.label, initLog));
        }
        char ebuf[160];
        sprintf_s(ebuf, "  env background: %zu CC0 textures bound t6..t%u (env_render.hlsl, HDR output, live-flame lights)\n",
                  envSrvs_.size(), (unsigned)(6 + envSrvs_.size() - 1));
        initLog += ebuf;
    }

    // ---- shaders ----------------------------------------------------------------
    fs::path shaderDir = cfg.shaderPath.parent_path();
    D3D_SHADER_MACRO macros[] = { { "FLB_ENABLE_RELIEF", "1" }, { nullptr, nullptr } };
    // PSMain carries several dynamic loops (bodies, contacts, 8 fire lights) and the
    // shared pyrolysis include; at optimization level 3 fxc spends 20+ s optimizing
    // it.  Level 1 compiles in a fraction of that with no measurable runtime cost.
    // [perf] FIRELIGHT_PS_OPT=0..3 is an experiment hook to compare PSMain
    // optimization levels at runtime (compile time vs. GPU time of the logs pass).
    UINT psOptLevel = D3DCOMPILE_OPTIMIZATION_LEVEL1;
    if (const char* po = std::getenv("FIRELIGHT_PS_OPT")) {
        switch (std::atoi(po)) {
        case 0: psOptLevel = D3DCOMPILE_OPTIMIZATION_LEVEL0; break;
        case 2: psOptLevel = D3DCOMPILE_OPTIMIZATION_LEVEL2; break;
        case 3: psOptLevel = D3DCOMPILE_OPTIMIZATION_LEVEL3; break;
        default: break;
        }
    }
    // world: EnvPS flame-light loop count must match kFinalMaxFlames (56)
    D3D_SHADER_MACRO envMacros[] = { { "FLB_ENABLE_RELIEF", "1" }, { "ENV_MAX_FLAMES", "56" }, { nullptr, nullptr } };
    ComPtr<ID3DBlob> vsBlob, psBlob, bgVsBlob, bgPsBlob, envPsBlob, rackVsBlob, rackPsBlob, firePsBlob,
                   legacyFirePsBlob, contactFirePsBlob, bloomPsBlob, compPsBlob, hudVsBlob, hudPsBlob,
                   compScalePsBlob, compTrimPsBlob;

    // [shell] Keep the exact compilation order and flags, but describe
    // the work as data so it can run asynchronously when a progress sink is
    // attached.  D3DCompileFromFile is blocking (PSMain alone can spend 20+ s
    // in fxc), so running it on the UI thread would freeze the splash and make
    // Windows mark the new window "Not Responding".  With a sink the compiler
    // runs on one worker while the UI thread dispatches the progress/paint
    // messages it posts.  --capture (null sink) still runs the same jobs inline.
    struct ShaderJob {
        i18n::StrId label;
        bool hudOverlay;
        const char* entry;
        const char* target;
        D3D_SHADER_MACRO* macros;
        UINT optLevel;
        ComPtr<ID3DBlob>* output;
    };
    const ShaderJob jobs[] = {
        { i18n::StrId::ShaderLogVertices,         false, "VSMain",        "vs_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &vsBlob },
        { i18n::StrId::ShaderLogMaterials,        false, "PSMain",        "ps_5_0", macros,    psOptLevel,                     &psBlob },
        { i18n::StrId::ShaderBackgroundVertices,  false, "BgVS",          "vs_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &bgVsBlob },
        { i18n::StrId::ShaderBackgroundPixels,    false, "BgPS",          "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &bgPsBlob },
        { i18n::StrId::ShaderHearthLighting,      false, "EnvPS",         "ps_5_0", envMacros, D3DCOMPILE_OPTIMIZATION_LEVEL3, &envPsBlob },
        { i18n::StrId::ShaderWoodpileVertices,    false, "RackVS",        "vs_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &rackVsBlob },
        { i18n::StrId::ShaderWoodpilePixels,      false, "RackPS",        "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL1, &rackPsBlob },
        { i18n::StrId::ShaderVolumetricFlame,     false, "FirePS",        "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &firePsBlob },
        { i18n::StrId::ShaderClassicFlame,        false, "LegacyFirePS",  "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &legacyFirePsBlob },
        { i18n::StrId::ShaderContactFire,         false, "ContactFirePS", "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &contactFirePsBlob },
        { i18n::StrId::ShaderBloom,               false, "BloomPS",       "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &bloomPsBlob },
        { i18n::StrId::ShaderComposite,           false, "CompositePS",   "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &compPsBlob },
        { i18n::StrId::ShaderHudVertices,         true,  "HudOverlayVS",  "vs_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &hudVsBlob },
        { i18n::StrId::ShaderHudPixels,           true,  "HudOverlayPS",  "ps_5_0", macros,    D3DCOMPILE_OPTIMIZATION_LEVEL3, &hudPsBlob },
        // [hi-res] reduced-internal-resolution composite (never used by native captures)
        { i18n::StrId::ShaderComposite,           false, "CompositeTrimPS",  "ps_5_0", macros, D3DCOMPILE_OPTIMIZATION_LEVEL3, &compTrimPsBlob },
        { i18n::StrId::ShaderComposite,           false, "CompositeScalePS", "ps_5_0", macros, D3DCOMPILE_OPTIMIZATION_LEVEL3, &compScalePsBlob },
    };
    constexpr int kShaderJobCount = (int)(sizeof(jobs) / sizeof(jobs[0]));
    auto runCompileJobs = [&]() {
        FileInclude inc(shaderDir);
        for (int j = 0; j < kShaderJobCount; ++j) {
            const ShaderJob& job = jobs[j];
            if (cfg.progress) {
                wchar_t detail[160];
                swprintf_s(detail, i18n::T(i18n::StrId::ProgShaderJobDetail), i18n::T(job.label), j + 1, kShaderJobCount);
                report(0.462f + 0.408f * (float)j / (float)kShaderJobCount, i18n::T(i18n::StrId::ProgCompilingShaders), detail);
            }
            *job.output = compile_entry(job.hudOverlay ? shaderDir / L"hud_overlay.hlsl" : cfg.shaderPath,
                                        job.entry, job.target, job.macros, inc, initLog, job.optLevel);
            if (cfg.progress) {
                wchar_t detail[160];
                swprintf_s(detail, i18n::T(i18n::StrId::ProgShaderDoneDetail), i18n::T(job.label), j + 1, kShaderJobCount);
                report(0.462f + 0.408f * (float)(j + 1) / (float)kShaderJobCount, i18n::T(i18n::StrId::ProgCompilingShaders), detail);
            }
        }
    };
    if (cfg.progress) {
        std::exception_ptr compileError;
        std::thread compiler([&]() {
            try { runCompileJobs(); } catch (...) { compileError = std::current_exception(); }
        });
        HANDLE done = static_cast<HANDLE>(compiler.native_handle());
        for (;;) {
            if (WaitForSingleObject(done, 12) == WAIT_OBJECT_0) break;
            MsgWaitForMultipleObjects(1, &done, FALSE, 12, QS_ALLINPUT);
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) continue;   // splash must not stop the compile wait
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
        }
        compiler.join();
        if (compileError) std::rethrow_exception(compileError);
    } else {
        runCompileJobs();
    }
    report(0.874f, i18n::T(i18n::StrId::ProgSettingUpGraphics), i18n::T(i18n::StrId::ProgShadersAndBuffersDetail));
    check(device_->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &vs_), "CreateVertexShader(log)");
    check(device_->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &ps_), "CreatePixelShader(log)");
    check(device_->CreateVertexShader(bgVsBlob->GetBufferPointer(), bgVsBlob->GetBufferSize(), nullptr, &bgVS_), "CreateVertexShader(bg)");
    check(device_->CreatePixelShader(bgPsBlob->GetBufferPointer(), bgPsBlob->GetBufferSize(), nullptr, &bgPS_), "CreatePixelShader(bg)");
    check(device_->CreatePixelShader(envPsBlob->GetBufferPointer(), envPsBlob->GetBufferSize(), nullptr, &envPS_), "CreatePixelShader(env)");
    check(device_->CreateVertexShader(rackVsBlob->GetBufferPointer(), rackVsBlob->GetBufferSize(), nullptr, &rackVS_), "CreateVertexShader(rack)");
    check(device_->CreatePixelShader(rackPsBlob->GetBufferPointer(), rackPsBlob->GetBufferSize(), nullptr, &rackPS_), "CreatePixelShader(rack)");
    check(device_->CreatePixelShader(firePsBlob->GetBufferPointer(), firePsBlob->GetBufferSize(), nullptr, &firePS_), "CreatePixelShader(fire)");
    check(device_->CreatePixelShader(legacyFirePsBlob->GetBufferPointer(), legacyFirePsBlob->GetBufferSize(), nullptr, &legacyFirePS_), "CreatePixelShader(legacy fire)");   // [legacy-fire]
    check(device_->CreatePixelShader(contactFirePsBlob->GetBufferPointer(), contactFirePsBlob->GetBufferSize(), nullptr, &contactFirePS_), "CreatePixelShader(contact fire)");   // [contact fire]
    check(device_->CreatePixelShader(bloomPsBlob->GetBufferPointer(), bloomPsBlob->GetBufferSize(), nullptr, &bloomPS_), "CreatePixelShader(bloom)");
    check(device_->CreatePixelShader(compPsBlob->GetBufferPointer(), compPsBlob->GetBufferSize(), nullptr, &compPS_), "CreatePixelShader(composite)");
    check(device_->CreatePixelShader(compTrimPsBlob->GetBufferPointer(), compTrimPsBlob->GetBufferSize(), nullptr, &compTrimPS_), "CreatePixelShader(composite trim)");
    check(device_->CreatePixelShader(compScalePsBlob->GetBufferPointer(), compScalePsBlob->GetBufferSize(), nullptr, &compScalePS_), "CreatePixelShader(composite scale)");
    check(device_->CreateVertexShader(hudVsBlob->GetBufferPointer(), hudVsBlob->GetBufferSize(), nullptr, &hudVS_), "CreateVertexShader(hud overlay)");
    check(device_->CreatePixelShader(hudPsBlob->GetBufferPointer(), hudPsBlob->GetBufferSize(), nullptr, &hudPS_), "CreatePixelShader(hud overlay)");

    D3D11_INPUT_ELEMENT_DESC il[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(Vertex, p), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(Vertex, n), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, (UINT)offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TANGENT",  0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(Vertex, t), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "BINORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(Vertex, b), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32_UINT,         0, (UINT)offsetof(Vertex, chunk), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    check(device_->CreateInputLayout(il, 6, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &layout_), "CreateInputLayout");
    // world rack boards: POSITION, NORMAL, TEXCOORD0, COLOR0
    D3D11_INPUT_ELEMENT_DESC ril[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(RackVertex, p), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "NORMAL",   0, DXGI_FORMAT_R32G32B32_FLOAT, 0, (UINT)offsetof(RackVertex, n), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,    0, (UINT)offsetof(RackVertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(RackVertex, tint), D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, (UINT)offsetof(RackVertex, attr), D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    check(device_->CreateInputLayout(ril, 5, rackVsBlob->GetBufferPointer(), rackVsBlob->GetBufferSize(), &rackLayout_), "CreateInputLayout(rack)");

    // ---- static states ------------------------------------------------------------
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID; rd.CullMode = D3D11_CULL_NONE; rd.DepthClipEnable = TRUE;
    check(device_->CreateRasterizerState(&rd, &rast_), "CreateRasterizerState");
    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    check(device_->CreateSamplerState(&sd, &samp_), "CreateSamplerState");
    D3D11_SAMPLER_DESC sdc = sd;
    sdc.AddressU = sdc.AddressV = sdc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    check(device_->CreateSamplerState(&sdc, &sampClamp_), "CreateSamplerState(clamp)");

    D3D11_BLEND_DESC bd{};
    bd.RenderTarget[0].BlendEnable = FALSE;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    check(device_->CreateBlendState(&bd, &blendOpaque_), "CreateBlendState(opaque)");
    D3D11_BLEND_DESC ba{};
    ba.RenderTarget[0].BlendEnable = TRUE;
    ba.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    ba.RenderTarget[0].DestBlend = D3D11_BLEND_ONE;
    ba.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    ba.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    ba.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_ONE;
    ba.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    ba.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    check(device_->CreateBlendState(&ba, &blendAdd_), "CreateBlendState(additive)");
    // [perf] premultiplied-alpha blend for the cached HUD overlay (ONE + INV_SRC_ALPHA).
    D3D11_BLEND_DESC bp = ba;
    bp.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bp.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    check(device_->CreateBlendState(&bp, &blendPremul_), "CreateBlendState(premultiplied)");

    D3D11_DEPTH_STENCIL_DESC dsd{};
    dsd.DepthEnable = TRUE; dsd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL; dsd.DepthFunc = D3D11_COMPARISON_LESS;
    check(device_->CreateDepthStencilState(&dsd, &depthOn_), "CreateDepthStencilState(on)");
    D3D11_DEPTH_STENCIL_DESC dsdOff = dsd;
    dsdOff.DepthEnable = FALSE; dsdOff.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    check(device_->CreateDepthStencilState(&dsdOff, &depthOff_), "CreateDepthStencilState(off)");
    D3D11_DEPTH_STENCIL_DESC dsdNoWrite = dsd;
    dsdNoWrite.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO; dsdNoWrite.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    check(device_->CreateDepthStencilState(&dsdNoWrite, &depthNoWrite_), "CreateDepthStencilState(no-write)");

    // ---- geometry / constant buffers -------------------------------------------------
    D3D11_BUFFER_DESC vbd{}; vbd.ByteWidth = (UINT)(mesh.verts.size() * sizeof(Vertex));
    vbd.Usage = D3D11_USAGE_IMMUTABLE; vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vd{}; vd.pSysMem = mesh.verts.data();
    check(device_->CreateBuffer(&vbd, &vd, &vb_), "CreateBuffer(VB)");
    D3D11_BUFFER_DESC ibd{}; ibd.ByteWidth = (UINT)(mesh.indices.size() * sizeof(uint32_t));
    ibd.Usage = D3D11_USAGE_IMMUTABLE; ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    D3D11_SUBRESOURCE_DATA idd{}; idd.pSysMem = mesh.indices.data();
    check(device_->CreateBuffer(&ibd, &idd, &ib_), "CreateBuffer(IB)");
    D3D11_BUFFER_DESC cbd{}; cbd.ByteWidth = sizeof(FinalFrameCB); cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    check(device_->CreateBuffer(&cbd, nullptr, &cb_), "CreateBuffer(CB)");
    D3D11_BUFFER_DESC fbd{}; fbd.ByteWidth = sizeof(FlameAuxCB); fbd.Usage = D3D11_USAGE_DYNAMIC;
    fbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; fbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    check(device_->CreateBuffer(&fbd, nullptr, &flameCB_), "CreateBuffer(FlameCB)");
    // [lighting] b3 bounce-light constant buffer (contact-rooted fire lighting).
    D3D11_BUFFER_DESC bbd{}; bbd.ByteWidth = sizeof(BounceAuxCB); bbd.Usage = D3D11_USAGE_DYNAMIC;
    bbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER; bbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    check(device_->CreateBuffer(&bbd, nullptr, &bounceCB_), "CreateBuffer(BounceCB)");
    // [splitwood] VS b2: a tiny immutable constant buffer per body slot.
    // One DrawIndexedInstanced(...,1,...) per body shares all per-body GPU arrays.
    for (int bi = 0; bi < kFinalMaxBodies; ++bi) {
        const uint32_t slotData[4] = { (uint32_t)bi, 0u, 0u, 0u };
        D3D11_BUFFER_DESC dcd{};
        dcd.ByteWidth = 16;
        dcd.Usage = D3D11_USAGE_IMMUTABLE;
        dcd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        D3D11_SUBRESOURCE_DATA dcdInit{}; dcdInit.pSysMem = slotData;
        check(device_->CreateBuffer(&dcd, &dcdInit, &drawCB_[bi]), "CreateBuffer(draw CB)");
    }
    D3D11_BUFFER_DESC rbd{}; rbd.ByteWidth = (UINT)(kFinalMaxRackBoxes * kRackVertsPerBox * sizeof(RackVertex));
    rbd.Usage = D3D11_USAGE_DYNAMIC; rbd.BindFlags = D3D11_BIND_VERTEX_BUFFER; rbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    check(device_->CreateBuffer(&rbd, nullptr, &rackVB_), "CreateBuffer(rack VB)");
    {
        char buf[256];
        sprintf_s(buf, "FrameCB(world): %zu bytes (%d full-quaternion bodies: pose/dims/thermal/quat/xform + %d contact slots + %d flame slots)\n",
                  sizeof(FinalFrameCB), kFinalMaxBodies, kFinalMaxBodies * kFinalContactsPerBody, kFinalMaxFlames);
        initLog += buf;
        sprintf_s(buf, "FlameCB: %zu bytes; fuel volume %dx%dx%d R32_FLOAT; fire raymarch %d steps, gain %.2f, sigma %.2f, bloom %.2f/%.2f\n",
                  sizeof(FlameAuxCB), kFuelW, kFuelH, kFuelD, kFireSteps, kFireGain, kFireSigma, kBloomTight, kBloomWide);
        initLog += buf;
        sprintf_s(buf, "BounceCB(lighting): %zu bytes, %d contact-rooted point/short-line lights (b3)\n",
                  sizeof(BounceAuxCB), kFinalMaxBounceLights);
        initLog += buf;
    }

    // ---- per-frame fuel volume (3D texture, updated from the CPU each frame) --------
    {
        D3D11_TEXTURE3D_DESC vd{};
        vd.Width = kFuelW; vd.Height = kFuelH; vd.Depth = kFuelD; vd.MipLevels = 1;
        vd.Format = DXGI_FORMAT_R32_FLOAT; vd.Usage = D3D11_USAGE_DEFAULT; vd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        check(device_->CreateTexture3D(&vd, nullptr, &fuelTex_), "CreateTexture3D(fuel)");
        D3D11_SHADER_RESOURCE_VIEW_DESC vsd{};
        vsd.Format = vd.Format; vsd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
        vsd.Texture3D.MostDetailedMip = 0; vsd.Texture3D.MipLevels = 1;
        check(device_->CreateShaderResourceView(fuelTex_.Get(), &vsd, &fuelSrv_), "CreateSRV(fuel)");
        fuelVol_.assign((size_t)kFuelW * kFuelH * kFuelD, 0.0f);
    }

    offscreenScale_ = std::clamp(cfg.renderScale, 0.25f, 1.0f);
    sharpenStrength_ = std::clamp(cfg.sharpenStrength, 0.0f, 1.0f);
    // [hi-res] 1x1 R32_FLOAT target holding the composite emission trim. The
    // 220-tap trim estimate is evaluated once here instead of once per output
    // pixel by the scaled composite (the native CompositePS is untouched).
    if (compTrimPS_ && compScalePS_) {
        D3D11_TEXTURE2D_DESC tq{};
        tq.Width = 1; tq.Height = 1; tq.MipLevels = 1; tq.ArraySize = 1;
        tq.Format = DXGI_FORMAT_R32_FLOAT; tq.SampleDesc.Count = 1; tq.Usage = D3D11_USAGE_DEFAULT;
        tq.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(device_->CreateTexture2D(&tq, nullptr, &trimTex_), "CreateTexture2D(composite trim)");
        check(device_->CreateRenderTargetView(trimTex_.Get(), nullptr, &trimRtv_), "CreateRTV(composite trim)");
        check(device_->CreateShaderResourceView(trimTex_.Get(), nullptr, &trimSrv_), "CreateSRV(composite trim)");
    }
    createTargets(width_, height_);
    updateCamera();
    // GPU timestamp instrumentation is opt-in: FIRELIGHT_PROFILE=1 for diagnostics,
    // or cfg.enableGpuTiming for the adaptive high-resolution live path.
    profileGpu = cfg.enableGpuTiming || (std::getenv("FIRELIGHT_PROFILE") != nullptr);
    if (profileGpu) {
        D3D11_QUERY_DESC qd{};
        qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
        HRESULT qhr = device_->CreateQuery(&qd, &tsDisjoint_);
        qd.Query = D3D11_QUERY_TIMESTAMP;
        for (int i = 0; i < 7 && SUCCEEDED(qhr); ++i) {
            ComPtr<ID3D11Query> q;
            qhr = device_->CreateQuery(&qd, &q);
            if (SUCCEEDED(qhr)) tsMarks_.push_back(q);
        }
        // Ring for the non-blocking live path.
        for (int s = 0; s < kTsRing && SUCCEEDED(qhr); ++s) {
            qd.Query = D3D11_QUERY_TIMESTAMP_DISJOINT;
            qhr = device_->CreateQuery(&qd, &tsRing_[s].disjoint);
            qd.Query = D3D11_QUERY_TIMESTAMP;
            for (int i = 0; i < 7 && SUCCEEDED(qhr); ++i) qhr = device_->CreateQuery(&qd, &tsRing_[s].marks[i]);
        }
        if (FAILED(qhr) || tsMarks_.size() != 7 || !tsRing_[kTsRing - 1].marks[6]) {
            profileGpu = false;
            tsMarks_.clear();
            tsDisjoint_.Reset();
            for (int s = 0; s < kTsRing; ++s) { tsRing_[s].disjoint.Reset(); for (int i = 0; i < 7; ++i) tsRing_[s].marks[i].Reset(); }
        }
        initLog += (profileGpu ? "  [perf] GPU timestamp profiling enabled\n" : "  [perf] GPU timestamp queries unavailable\n");
    }
    report(0.889f, i18n::T(i18n::StrId::ProgGraphicsReady), i18n::T(i18n::StrId::ProgSceneAndMaterialsDetail));
    initMs = qpc_ms() - tInit;
}

void FinalRenderer::createTargets(int rw, int rh) {
    // [hi-res] rw/rh = internal 3D size (<= native width_/height_). The LDR
    // composite target / staging texture stay native: the composite pass always
    // writes the full output resolution (and the HUD is composited at native).
    renderW_ = std::min(width_, std::max(1, rw));
    renderH_ = std::min(height_, std::max(1, rh));
    renderLogicalScale_ = std::min((float)renderW_ / 1600.0f, (float)renderH_ / 900.0f);
    renderLogicalOffX_ = ((float)renderW_ - 1600.0f * renderLogicalScale_) * 0.5f;
    renderLogicalOffY_ = ((float)renderH_ - 900.0f * renderLogicalScale_) * 0.5f;
    rt_.Reset(); rtv_.Reset(); depthTex_.Reset(); dsv_.Reset(); depthSrv_.Reset(); staging_.Reset();
    hdrScene_.Reset(); hdrSceneRtv_.Reset(); hdrSceneSrv_.Reset();
    hdrFire_.Reset(); hdrFireRtv_.Reset(); hdrFireSrv_.Reset();
    bloomA_.Reset(); bloomARtv_.Reset(); bloomASrv_.Reset();
    bloomB_.Reset(); bloomBRtv_.Reset(); bloomBSrv_.Reset();
    bloomC_.Reset(); bloomCRtv_.Reset(); bloomCSrv_.Reset();
    bloomD_.Reset(); bloomDRtv_.Reset(); bloomDSrv_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)width_; td.Height = (UINT)height_; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM; td.SampleDesc.Count = 1; td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    check(device_->CreateTexture2D(&td, nullptr, &rt_), "CreateTexture2D(RT)");
    check(device_->CreateRenderTargetView(rt_.Get(), nullptr, &rtv_), "CreateRTV");
    // Depth is R32_FLOAT (no stencil needed) so FirePS can also read it as an SRV and
    // clamp the raymarch at the log surface: smooth occlusion, no step-depth bands.
    D3D11_TEXTURE2D_DESC dd{}; dd.Width = (UINT)renderW_; dd.Height = (UINT)renderH_; dd.MipLevels = 1; dd.ArraySize = 1;
    dd.Format = DXGI_FORMAT_R32_TYPELESS; dd.SampleDesc.Count = 1; dd.Usage = D3D11_USAGE_DEFAULT;
    dd.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;
    check(device_->CreateTexture2D(&dd, nullptr, &depthTex_), "CreateTexture2D(depth)");
    D3D11_DEPTH_STENCIL_VIEW_DESC dsvd{};
    dsvd.Format = DXGI_FORMAT_D32_FLOAT; dsvd.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    check(device_->CreateDepthStencilView(depthTex_.Get(), &dsvd, &dsv_), "CreateDSV");
    D3D11_SHADER_RESOURCE_VIEW_DESC dsrd{};
    dsrd.Format = DXGI_FORMAT_R32_FLOAT; dsrd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    dsrd.Texture2D.MostDetailedMip = 0; dsrd.Texture2D.MipLevels = 1;
    check(device_->CreateShaderResourceView(depthTex_.Get(), &dsrd, &depthSrv_), "CreateSRV(depth)");
    D3D11_TEXTURE2D_DESC st{}; st.Width = (UINT)width_; st.Height = (UINT)height_; st.MipLevels = 1; st.ArraySize = 1;
    st.Format = DXGI_FORMAT_B8G8R8A8_UNORM; st.SampleDesc.Count = 1; st.Usage = D3D11_USAGE_STAGING;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    check(device_->CreateTexture2D(&st, nullptr, &staging_), "CreateTexture2D(staging)");

    auto makeHdr = [&](int w, int h, ID3D11Texture2D** tex, ID3D11RenderTargetView** rtv, ID3D11ShaderResourceView** srv, const char* what) {
        D3D11_TEXTURE2D_DESC hd{};
        hd.Width = (UINT)std::max(1, w); hd.Height = (UINT)std::max(1, h); hd.MipLevels = 1; hd.ArraySize = 1;
        hd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; hd.SampleDesc.Count = 1; hd.Usage = D3D11_USAGE_DEFAULT;
        hd.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        check(device_->CreateTexture2D(&hd, nullptr, tex), what);
        check(device_->CreateRenderTargetView(*tex, nullptr, rtv), what);
        check(device_->CreateShaderResourceView(*tex, nullptr, srv), what);
    };
    fireW_ = renderW_; fireH_ = renderH_;
    bloomW_ = (renderW_ + 3) / 4; bloomH_ = (renderH_ + 3) / 4;
    bloomWW_ = (renderW_ + 7) / 8; bloomWH_ = (renderH_ + 7) / 8;
    makeHdr(renderW_, renderH_, hdrScene_.GetAddressOf(), hdrSceneRtv_.GetAddressOf(), hdrSceneSrv_.GetAddressOf(), "HDR scene target");
    makeHdr(fireW_, fireH_, hdrFire_.GetAddressOf(), hdrFireRtv_.GetAddressOf(), hdrFireSrv_.GetAddressOf(), "HDR fire target");
    makeHdr(bloomW_, bloomH_, bloomA_.GetAddressOf(), bloomARtv_.GetAddressOf(), bloomASrv_.GetAddressOf(), "bloom A");
    makeHdr(bloomW_, bloomH_, bloomB_.GetAddressOf(), bloomBRtv_.GetAddressOf(), bloomBSrv_.GetAddressOf(), "bloom B");
    makeHdr(bloomWW_, bloomWH_, bloomC_.GetAddressOf(), bloomCRtv_.GetAddressOf(), bloomCSrv_.GetAddressOf(), "bloom C");
    makeHdr(bloomWW_, bloomWH_, bloomD_.GetAddressOf(), bloomDRtv_.GetAddressOf(), bloomDSrv_.GetAddressOf(), "bloom D");

    frame_.assign((size_t)width_ * height_ * 4, 0);
}

void FinalRenderer::setLiveRenderScale(float scale) {
    liveScale_ = std::clamp(scale, 0.25f, 1.0f);
}

void FinalRenderer::setOffscreenRenderScale(float scale) {
    offscreenScale_ = std::clamp(scale, 0.25f, 1.0f);
}

void FinalRenderer::retarget(int rw, int rh) {
    rw = std::min(width_, std::max(1, rw));
    rh = std::min(height_, std::max(1, rh));
    if (rw == renderW_ && rh == renderH_ && hdrScene_ && depthTex_) return;
    // Release every reference to the targets that are about to be recreated
    // before resetting them (bound RTV/SRVs keep the old D3D resources alive).
    ID3D11RenderTargetView* nullRtv = nullptr;
    ctx_->OMSetRenderTargets(1, &nullRtv, nullptr);
    ID3D11ShaderResourceView* nullSrvs[24] = {};
    ctx_->PSSetShaderResources(0, 24, nullSrvs);
    ctx_->Flush();
    createTargets(rw, rh);
}

// -----------------------------------------------------------------------------
// Fuel volume: the contact-rooted flame particles become a soft, connected 3D
// field.  Each live tongue paints a widening, slightly bending, depth-thin
// column; overlapping columns add linearly (clamped) so neighbouring contacts
// fuse into one coherent, denser base while the fringes stay tenuous.  FirePS
// later sculpts this field with animated rising turbulence, so the billboard
// silhouette is gone: only the source positions, widths, heights and
// intensities of the physics-driven particles survive.
// -----------------------------------------------------------------------------
void FinalRenderer::buildFuelVolume(const GameRenderState& st, int nf,
                                    XMFLOAT3& boxMin, XMFLOAT3& boxMax) {
    std::fill(fuelVol_.begin(), fuelVol_.end(), 0.0f);
    lastFuelMax_ = 0.0f;

    float x0 = 1.0e9f, x1 = -1.0e9f, y0 = 1.0e9f, y1 = -1.0e9f, z0 = 1.0e9f, z1 = -1.0e9f;
    float rxmin = 1.0e9f, rxmax = -1.0e9f, rymin = 1.0e9f, rzmin = 1.0e9f, rzmax = -1.0e9f;
    float totalFlux = 0.0f;
    int active = 0;
    for (int j = 0; j < nf; ++j) {
        const XMFLOAT4& fp = st.flamePos[j];
        const XMFLOAT4& fd = st.flameData[j];
        if (!(fd.z > 0.008f) || !(fd.x > 0.01f) || !(fp.w > 0.004f)) continue;
        const float reach = 2.5f * fp.w + 0.02f;
        const float reachZ = 1.95f * fp.w + 0.015f;
        x0 = std::min(x0, fp.x - reach - 0.05f); x1 = std::max(x1, fp.x + reach + 0.05f);
        y0 = std::min(y0, fp.y - 0.05f);          y1 = std::max(y1, fp.y + fd.x * 1.10f + 0.06f);
        z0 = std::min(z0, fp.z - reachZ - 0.04f); z1 = std::max(z1, fp.z + reachZ + 0.04f);
        rxmin = std::min(rxmin, fp.x - fp.w); rxmax = std::max(rxmax, fp.x + fp.w);
        rymin = std::min(rymin, fp.y); rzmin = std::min(rzmin, fp.z); rzmax = std::max(rzmax, fp.z);
        totalFlux += fd.z;
        ++active;
    }
    if (active == 0) {
        x0 = -0.45f; x1 = 0.45f; y0 = -0.05f; y1 = 0.60f; z0 = -0.18f; z1 = 0.18f;
    }
    // minimum extents so a single young particle still gets a usable box
    auto widen = [](float& a, float& b, float minExtent) {
        float c = 0.5f * (a + b), e = std::max(b - a, minExtent);
        a = c - 0.5f * e; b = c + 0.5f * e;
    };
    // Round 3: procedural "bed" sources derived from the live particle extents: three
    // low, wide pedestal columns that keep the base connected, plus two narrower side
    // tongues at the left / right flank of the live fire.  They are always active
    // (scaled by how mature the fire is) so the active tongue count and the connected
    // base stay stable after ignition, independent of the random particle mixture.
    const float tunePed = flameTune("FLAME_PEDESTAL", kBedPedestal);
    const float tuneSide = flameTune("FLAME_SIDETONGUE", kSideTongue);
    const float maturity = std::clamp(totalFlux / 22.0f, 0.35f, 1.0f);
    const float rcx = 0.5f * (rxmin + rxmax), rhalf = 0.5f * (rxmax - rxmin);
    const float rcz = 0.5f * (rzmin + rzmax), ry = rymin + 0.004f;
    XMFLOAT4 ped[3] = {}; XMFLOAT4 side[2] = {};
    if (active > 0) {
        ped[0] = { rcx - 0.52f * rhalf, ry, rcz - 0.010f, 0.105f };  // x, y, z, half width
        ped[1] = { rcx,                  ry, rcz + 0.006f, 0.125f };
        ped[2] = { rcx + 0.52f * rhalf, ry, rcz - 0.006f, 0.105f };
        side[0] = { rcx - 0.96f * rhalf - 0.010f, ry, rcz - 0.012f, 0.052f };
        side[1] = { rcx + 0.96f * rhalf + 0.010f, ry, rcz + 0.010f, 0.058f };
        // widen the world box so the synthetic columns are fully inside it
        for (int s = 0; s < 3; ++s) {
            const float r = 2.5f * ped[s].w + 0.02f;
            x0 = std::min(x0, ped[s].x - r - 0.03f); x1 = std::max(x1, ped[s].x + r + 0.03f);
            z0 = std::min(z0, ped[s].z - (1.95f * ped[s].w + 0.015f) - 0.03f);
            z1 = std::max(z1, ped[s].z + (1.95f * ped[s].w + 0.015f) + 0.03f);
        }
        for (int s = 0; s < 2; ++s) {
            const float r = 2.5f * side[s].w + 0.02f;
            x0 = std::min(x0, side[s].x - r - 0.08f); x1 = std::max(x1, side[s].x + r + 0.08f);
            z0 = std::min(z0, side[s].z - (1.95f * side[s].w + 0.015f) - 0.04f);
            z1 = std::max(z1, side[s].z + (1.95f * side[s].w + 0.015f) + 0.04f);
        }
        y1 = std::max(y1, ry + 0.300f * 1.10f + 0.06f);
    }
    widen(x0, x1, 0.45f); widen(y0, y1, 0.35f); widen(z0, z1, 0.24f);
    // clamp to a sane world region around the hearth bed
    x0 = std::max(x0, -1.05f); x1 = std::min(x1, 1.05f);
    y0 = std::max(y0, -0.06f); y1 = std::min(y1, 1.35f);
    z0 = std::max(z0, -0.40f); z1 = std::min(z1, 0.45f);
    if (x1 - x0 < 0.05f) x1 = x0 + 0.05f;
    if (y1 - y0 < 0.05f) y1 = y0 + 0.05f;
    if (z1 - z0 < 0.05f) z1 = z0 + 0.05f;
    boxMin = { x0, y0, z0 }; boxMax = { x1, y1, z1 };
    if (active == 0) return;

    const float dx = (x1 - x0) / (float)kFuelW;
    const float dy = (y1 - y0) / (float)kFuelH;
    const float dz = (z1 - z0) / (float)kFuelD;
    auto smoothstepf = [](float e0, float e1, float v) {
        float t = std::clamp((v - e0) / (e1 - e0), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    // paint one bendable column (base x,y,z, half width, height, intensity, bends in m)
    auto paintColumn = [&](float bx, float by, float bz, float hw, float h, float inten, float bendX, float bendZ) {
        h = std::max(h, 0.02f);
        const float sigMax = hw * (0.40f + 0.48f * 1.05f) + 0.005f;
        const float xa = bx - 3.1f * sigMax, xb = bx + 3.1f * sigMax + std::fabs(bendX);
        const float za = bz - 4.6f * sigMax - std::fabs(bendZ), zb = bz + 4.6f * sigMax + std::fabs(bendZ);
        const float ya = by - 0.24f * h, yb = by + 1.10f * h;
        int ix0 = std::clamp((int)std::floor((xa - x0) / dx), 0, kFuelW);
        int ix1 = std::clamp((int)std::ceil((xb - x0) / dx) + 1, 0, kFuelW);
        int iy0 = std::clamp((int)std::floor((ya - y0) / dy), 0, kFuelH);
        int iy1 = std::clamp((int)std::ceil((yb - y0) / dy) + 1, 0, kFuelH);
        int iz0 = std::clamp((int)std::floor((za - z0) / dz), 0, kFuelD);
        int iz1 = std::clamp((int)std::ceil((zb - z0) / dz) + 1, 0, kFuelD);
        for (int k = iz0; k < iz1; ++k) {
            const float z = z0 + ((float)k + 0.5f) * dz;
            for (int iy = iy0; iy < iy1; ++iy) {
                const float y = y0 + ((float)iy + 0.5f) * dy;
                const float t = (y - by) / h;
                if (t < -0.24f || t > 1.10f) continue;
                const float tc = std::clamp(t, 0.0f, 1.05f);
                const float vp = smoothstepf(-0.20f, 0.12f, t) * (1.0f - smoothstepf(0.46f, 1.08f, t));
                if (vp <= 0.0005f) continue;
                const float sig = hw * (0.40f + 0.48f * tc) + 0.003f;
                const float inv2s2 = 1.0f / (2.0f * sig * sig);
                // thin in depth (sigma_z = 0.51*sigma_x): flame sheets that sit inside
                // the silhouette of the logs instead of veiling them from the front
                const float inv2s2z = inv2s2 / 0.26f;
                const float cx = bx + bendX * t * t;
                const float cz = bz + bendZ * t * t;
                const float amp = inten * vp * 0.55f;
                for (int ix = ix0; ix < ix1; ++ix) {
                    const float x = x0 + ((float)ix + 0.5f) * dx;
                    const float ddx = x - cx, ddz = z - cz;
                    float w = amp * std::exp(-(ddx * ddx) * inv2s2 - (ddz * ddz) * inv2s2z);
                    if (w < 0.002f) continue;
                    float& cell = fuelVol_[((size_t)k * kFuelH + (size_t)iy) * kFuelW + (size_t)ix];
                    cell = std::min(cell + w, 4.0f);            // linear sum, clamped
                }
            }
        }
    };

    for (int j = 0; j < nf; ++j) {
        const XMFLOAT4& fp = st.flamePos[j];
        const XMFLOAT4& fd = st.flameData[j];
        if (!(fd.z > 0.008f) || !(fd.x > 0.01f) || !(fp.w > 0.004f)) continue;
        // deterministic per-particle bend ("lean") from its seed: the column centre
        // wanders sideways toward the tip, so the field is not a bundle of straight rods
        const float bendX = std::sin(fd.y * 2.39f) * 0.050f + std::sin(fd.y * 0.71f + 1.3f) * 0.020f;
        const float bendZ = std::cos(fd.y * 1.31f) * 0.034f + std::cos(fd.y * 0.53f + 0.4f) * 0.014f;
        paintColumn(fp.x, fp.y, fp.z, fp.w, fd.x, fd.z, bendX, bendZ);
    }
    // procedural bed pedestal (low, wide, slightly warm) + two side tongues
    const float pedI = tunePed * maturity;
    const float sideI = tuneSide * maturity;
    paintColumn(ped[0].x, ped[0].y, ped[0].z, ped[0].w, 0.085f, 0.440f * pedI, 0.0f, 0.0f);
    paintColumn(ped[1].x, ped[1].y, ped[1].z, ped[1].w, 0.105f, 0.500f * pedI, 0.010f, 0.0f);
    paintColumn(ped[2].x, ped[2].y, ped[2].z, ped[2].w, 0.085f, 0.440f * pedI, 0.0f, 0.0f);
    paintColumn(side[0].x, side[0].y, side[0].z, side[0].w, 0.225f, 0.760f * sideI, -0.055f, -0.022f);
    paintColumn(side[1].x, side[1].y, side[1].z, side[1].w, 0.265f, 0.700f * sideI, 0.062f, 0.024f);
    for (float v : fuelVol_) lastFuelMax_ = std::max(lastFuelMax_, v);
}
void FinalRenderer::resize(int w, int h) {
    if (w < 8 || h < 8 || (w == width_ && h == height_)) return;
    width_ = w; height_ = h;
    // [perf] A flip-model swap chain must be resized together with the offscreen
    // targets; every reference to its back buffers has to be released first.
    if (swapChain_) {
        backbufferRtv_.Reset();
        ID3D11RenderTargetView* nullRtv = nullptr;
        ctx_->OMSetRenderTargets(1, &nullRtv, nullptr);
        ctx_->Flush();
        const UINT flags = tearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
        const HRESULT hr = swapChain_->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, flags);
        if (SUCCEEDED(hr)) {
            ComPtr<ID3D11Texture2D> bb;
            check(swapChain_->GetBuffer(0, IID_PPV_ARGS(&bb)), "swap chain GetBuffer(resize)");
            check(device_->CreateRenderTargetView(bb.Get(), nullptr, &backbufferRtv_), "CreateBackbufferRTV(resize)");
        }
    }
    {
        // [hi-res] keep the active internal scale across the resize; the next
        // renderLive()/render() re-checks it against the new native size.
        const float s = swapChain_ ? liveScale_ : offscreenScale_;
        const int rw = std::max(1, (int)std::lround((double)w * (double)s));
        const int rh = std::max(1, (int)std::lround((double)h * (double)s));
        createTargets(rw, rh);
    }
    if (swapChain_) createHudResources();
    updateCamera();
}

// -----------------------------------------------------------------------------
// [perf] Live presentation: DXGI flip-model swap chain + cached GPU HUD layer.
// -----------------------------------------------------------------------------
void FinalRenderer::createHudResources() {
    hudBaseTex_.Reset(); hudBaseSrv_.Reset(); hudOverlayTex_.Reset(); hudOverlaySrv_.Reset();
    if (width_ < 1 || height_ < 1) return;
    D3D11_TEXTURE2D_DESC hd{};
    hd.Width = (UINT)width_; hd.Height = (UINT)height_; hd.MipLevels = 1; hd.ArraySize = 1;
    hd.Format = DXGI_FORMAT_B8G8R8A8_UNORM; hd.SampleDesc.Count = 1; hd.Usage = D3D11_USAGE_DEFAULT;
    hd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    check(device_->CreateTexture2D(&hd, nullptr, &hudBaseTex_), "CreateTexture2D(HUD base layer)");
    check(device_->CreateShaderResourceView(hudBaseTex_.Get(), nullptr, &hudBaseSrv_), "CreateSRV(HUD base layer)");
    check(device_->CreateTexture2D(&hd, nullptr, &hudOverlayTex_), "CreateTexture2D(HUD overlay layer)");
    check(device_->CreateShaderResourceView(hudOverlayTex_.Get(), nullptr, &hudOverlaySrv_), "CreateSRV(HUD overlay layer)");
}

bool FinalRenderer::initLive(HWND hwnd) {
    if (swapChain_) return true;
    ComPtr<IDXGIDevice> dxgiDev;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIFactory2> factory;
    if (FAILED(device_.As(&dxgiDev)) || FAILED(dxgiDev->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory)))) {
        initLog += "  [live] no IDXGIFactory2\n";
        return false;
    }
    {
        ComPtr<IDXGIFactory5> f5;
        if (SUCCEEDED(factory.As(&f5))) {
            BOOL allow = FALSE;
            if (SUCCEEDED(f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow)))) tearingSupported = (allow == TRUE);
        }
    }
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = (UINT)width_; sd.Height = (UINT)height_; sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.Stereo = FALSE; sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2; sd.Scaling = DXGI_SCALING_STRETCH; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.AlphaMode = DXGI_ALPHA_MODE_UNSPECIFIED;
    sd.Flags = tearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
    HRESULT hr = factory->CreateSwapChainForHwnd(device_.Get(), hwnd, &sd, nullptr, nullptr, &swapChain_);
    if (FAILED(hr)) {
        char buf[160];
        sprintf_s(buf, "  [live] CreateSwapChainForHwnd failed 0x%08X (tearing=%d)\n", (unsigned)hr, (int)tearingSupported);
        initLog += buf;
        swapChain_.Reset();
        return false;
    }
    factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
    ComPtr<ID3D11Texture2D> bb;
    hr = swapChain_->GetBuffer(0, IID_PPV_ARGS(&bb));
    if (FAILED(hr)) {
        initLog += "  [live] swap chain GetBuffer failed\n";
        swapChain_.Reset(); backbufferRtv_.Reset();
        return false;
    }
    hr = device_->CreateRenderTargetView(bb.Get(), nullptr, &backbufferRtv_);
    if (FAILED(hr)) {
        initLog += "  [live] CreateRenderTargetView(backbuffer) failed\n";
        swapChain_.Reset(); backbufferRtv_.Reset();
        return false;
    }
    try { createHudResources(); }
    catch (const std::exception& e) { initLog += std::string("  [live] HUD layer: ") + e.what() + "\n"; swapChain_.Reset(); backbufferRtv_.Reset(); return false; }
    char buf[224];
    sprintf_s(buf, "  [live] DXGI flip-model swap chain %dx%d, B8G8R8A8, 2 buffers, tearingSupported=%d, vsync-capable\n", width_, height_, (int)tearingSupported);
    initLog += buf;
    return true;
}

void FinalRenderer::resolveGpuSlot(int slot) {
    if (!tsRingPending_[slot]) return;
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
    if (ctx_->GetData(tsRing_[slot].disjoint.Get(), &dj, sizeof(dj), 0) != S_OK) return;   // not ready: try again on the next reuse
    tsRingPending_[slot] = false;
    if (dj.Disjoint || dj.Frequency == 0) return;
    UINT64 ts[7] = {};
    for (int i = 0; i < 7; ++i) {
        if (ctx_->GetData(tsRing_[slot].marks[i].Get(), &ts[i], sizeof(UINT64), 0) != S_OK) return;
    }
    const double k = 1000.0 / (double)dj.Frequency;
    auto dt = [&](int a, int b) { return ts[b] >= ts[a] ? (double)(ts[b] - ts[a]) * k : 0.0; };
    gpuLiveAccumMs_[0] += dt(0, 1);
    gpuLiveAccumMs_[1] += dt(1, 2);
    gpuLiveAccumMs_[2] += dt(2, 3);
    gpuLiveAccumMs_[3] += dt(3, 4);
    gpuLiveAccumMs_[4] += dt(4, 5);
    gpuLiveAccumMs_[5] += dt(5, 6);
    gpuLiveAccumMs_[6] += dt(0, 6);
    ++gpuLiveSamples_;
}

bool FinalRenderer::consumeGpuProfile(double outAvgMs[7], int& outSamples) {
    if (!profileGpu) { outSamples = 0; return false; }
    // Pick up any completed slots (the most recent frames resolve after Present).
    for (int s = 0; s < kTsRing; ++s) resolveGpuSlot(s);
    outSamples = gpuLiveSamples_;
    for (int i = 0; i < 7; ++i) { outAvgMs[i] = gpuLiveSamples_ > 0 ? gpuLiveAccumMs_[i] / (double)gpuLiveSamples_ : 0.0; gpuLiveAccumMs_[i] = 0.0; }
    gpuLiveSamples_ = 0;
    return outSamples > 0;
}

// Camera and logical-canvas fit.
// [polish] Round61 Visual QA: the old zoom-0.68 framing left the hearth
// small in the lower-left quarter and ~45 % of the picture was empty brick wall.
// Two framings of ONE camera eye (az 2, el 15, dist 2.0 m, fov 31, target
// (0.46, 0.25, 0)) share the ray-marched environment:
//   * wide (viewMode 0, all interactive states): zoom 0.86 - the hearth floor
//     interior is ~660 px wide (was ~513), the wall above the mantel drops from
//     ~405 px to ~300 px, and the whole right-hand rack stays inside the canvas
//     (right edge at logical x=1572) for picking, with the same mouse-ray code.
//   * fire hero (viewMode 1, Burning / BurnedOut): zoom 1.24 - the hearth fills
//     the frame (floor interior ~955 px wide), the mantel sits at the top edge
//     and only a sliver of the rack remains; fire is the hero while burning.
// The logical fit is expressed as (zoom, offX, offY): logical = zoom*base+off,
// computed offline from tools/proj.py (Cam) at 1600x900 and resolution-independent.
namespace {
struct CamPreset {
    float az, el, dist, fov, tx, ty, zoom, offX, offY;
};
constexpr CamPreset kCamWide{ 2.0f, 15.0f, 2.0f, 31.0f, 0.46f, 0.25f, 0.86f, 46.5396f, 218.5090f };
constexpr CamPreset kCamFireHero{ 2.0f, 15.0f, 2.0f, 31.0f, 0.46f, 0.25f, 1.24f, 174.8489f, -23.4069f };
} // namespace
void FinalRenderer::updateCamera(int viewMode) {
    const CamPreset& cp = (viewMode == 1) ? kCamFireHero : kCamWide;
    const float az = cp.az, el = cp.el, dist = cp.dist, fov = cp.fov, tx = cp.tx, ty = cp.ty;
    const float zoom = cp.zoom;
    logicalScale_ = std::min((float)width_ / 1600.0f, (float)height_ / 900.0f);
    logicalOffX_ = ((float)width_ - 1600.0f * logicalScale_) * 0.5f;
    logicalOffY_ = ((float)height_ - 900.0f * logicalScale_) * 0.5f;

    float azr = XMConvertToRadians(az), elr = XMConvertToRadians(el);
    XMVECTOR target = XMVectorSet(tx, ty, 0.0f, 1.0f);
    XMVECTOR eye = target + dist * XMVectorSet(sinf(azr) * cosf(elr), sinf(elr), cosf(azr) * cosf(elr), 0.0f);
    XMVECTOR up = XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
    XMMATRIX view = XMMatrixLookAtRH(eye, target, up);
    XMMATRIX proj = XMMatrixPerspectiveFovRH(XMConvertToRadians(fov), 1600.0f / 900.0f, 0.02f, 20.0f);
    XMMATRIX base = view * proj;

    // logical = zoom * base_logical + (offX, offY)  (see tools/proj.py Cam)
    const float ox = zoom - 1.0f + cp.offX / 800.0f;
    const float oy = 1.0f - zoom - cp.offY / 450.0f;
    XMMATRIX fit = XMMatrixSet(zoom, 0, 0, 0,
                               0, zoom, 0, 0,
                               0, 0, 1, 0,
                               ox, oy, 0, 1);
    XMMATRIX wvp = base * fit;
    XMStoreFloat4x4(&viewProj_, wvp);
    XMStoreFloat4x4(&invViewProj_, XMMatrixInverse(nullptr, wvp));
    XMFLOAT3 ep; XMStoreFloat3(&ep, eye);
    eye_ = ep;
    // camera-horizontal (screen-right) axis: one shared formula with the game
    // session (final_frame.h) so the native selftest and the D3D app agree bit for bit.
    {
        float rx = 1.0f, ry = 0.0f, rz = 0.0f;
        CameraRightAxis(kCameraAzimuthDeg, rx, ry, rz);
        camRight_ = { rx, ry, rz };
    }
}

bool FinalRenderer::projectWorldToLogical(float x, float y, float z, float& lx, float& ly) const {
    XMFLOAT3 n;
    XMStoreFloat3(&n, XMVector3TransformCoord(XMVectorSet(x, y, z, 1.0f), XMLoadFloat4x4(&viewProj_)));
    if (!std::isfinite(n.x) || !std::isfinite(n.y)) return false;
    lx = (n.x * 0.5f + 0.5f) * 1600.0f;
    ly = (0.5f - n.y * 0.5f) * 900.0f;
    return true;
}

bool FinalRenderer::screenToWorldPlane(float lx, float ly, float planeY, float& wx, float& wz) const {
    const float nx = lx / 1600.0f * 2.0f - 1.0f;
    const float ny = 1.0f - ly / 900.0f * 2.0f;
    XMFLOAT3 farP;
    XMStoreFloat3(&farP, XMVector3TransformCoord(XMVectorSet(nx, ny, 1.0f, 1.0f), XMLoadFloat4x4(&invViewProj_)));
    const float dx = farP.x - eye_.x, dy = farP.y - eye_.y, dz = farP.z - eye_.z;
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz) || std::fabs(dy) < 1.0e-7f) return false;
    const float t = (planeY - eye_.y) / dy;
    if (!(t > 0.0f) || !std::isfinite(t)) return false;
    wx = eye_.x + dx * t;
    wz = eye_.z + dz * t;
    return std::isfinite(wx) && std::isfinite(wz);
}

bool FinalRenderer::screenToWorldRay(float lx, float ly, float& ox, float& oy, float& oz, float& fx, float& fy, float& fz) const {
    const float nx = lx / 1600.0f * 2.0f - 1.0f;
    const float ny = 1.0f - ly / 900.0f * 2.0f;
    XMFLOAT3 farP;
    XMStoreFloat3(&farP, XMVector3TransformCoord(XMVectorSet(nx, ny, 1.0f, 1.0f), XMLoadFloat4x4(&invViewProj_)));
    if (!std::isfinite(farP.x) || !std::isfinite(farP.y) || !std::isfinite(farP.z)) return false;
    ox = eye_.x; oy = eye_.y; oz = eye_.z;
    fx = farP.x; fy = farP.y; fz = farP.z;
    return true;
}

// -----------------------------------------------------------------------------
// Frame
// -----------------------------------------------------------------------------
void FinalRenderer::render(const GameRenderState& st) { renderInternal(st, false, nullptr, nullptr); }
void FinalRenderer::renderLive(const GameRenderState& st, const std::vector<uint8_t>* hudOverlayPixels, const std::vector<uint8_t>* hudBasePixels) { renderInternal(st, true, hudOverlayPixels, hudBasePixels); }
void FinalRenderer::renderInternal(const GameRenderState& st, bool live, const std::vector<uint8_t>* hudOverlayPixels, const std::vector<uint8_t>* hudBasePixels) {
    const double tRender0 = qpc_ms();
    // [hi-res] Internal 3D scale.  The live path follows liveScale_ (adaptive or
    // --render-scale fixed); render() (F12 / --capture) follows offscreenScale_,
    // which is 1.0 (native, original code path) unless --render-scale was given.
    {
        const float wantScale = live ? liveScale_ : offscreenScale_;
        const int rw = std::max(1, (int)std::lround((double)width_ * (double)wantScale));
        const int rh = std::max(1, (int)std::lround((double)height_ * (double)wantScale));
        retarget(rw, rh);
    }
    // The cheap composite path is used only when explicitly in high-res mode
    // (adaptive live, fixed live scale < 1) or for a scaled offscreen capture.
    // Everything else keeps the untouched native CompositePS (byte-exact captures).
    const bool hiResComposite = live ? (liveAdaptiveComposite_ || liveScale_ < 0.9999f) : (offscreenScale_ < 0.9999f);
    // [polish] per-state framing: wide while interacting, fire hero close-up
    // when the hearth is burning / burned out.  Keeps viewProj_ in sync for HUD
    // projection and screenToWorldPlane() (mouse aim always runs in wide mode).
    updateCamera(st.viewMode);
    const int nb = std::min(st.bodyCount, kFinalMaxBodies);
    const int nf = std::min(st.flameCount, kFinalMaxFlames);
    float bgFire = 0.0f;
    float bedMaturity = 0.0f;   // stage3-char: mean burn progress of the HEARTH (fire) bodies
    float meanHeat = 0.0f;      // [legacy-fire] mean body heat, used only for the ignition ramp
    int fireBodies = 0;         // logs that are active members or terminal embers (not rack spares)
    for (int i = 0; i < nb; ++i) {
        if (st.bodyPose[i].w > 0.5f) continue;                       // held: not in the hearth
        // [gameplay] Drive the fire budget from the CORE per-log combustion
        // channels instead of bodyXform.y: core sets bodyXform.y = 0 for a CONSUMED
        // log (it is no longer a fire member), so gating on it alone would drop
        // bgFire to zero at the exact moment the last log becomes an ember bed.
        const unsigned flags = (unsigned)std::lround(st.bodyFuelInfo[i].w);
        const bool active = (flags & 1u) != 0u;                      // live burning member
        const bool consumed = (flags & 2u) != 0u;                    // terminal ash / embers
        if (active) {
            float b = std::clamp(st.bodyFuel[i].x, 0.0f, 1.0f);      // core per-log burn
            float h = std::clamp(st.bodyThermal[i].x, 0.0f, 1.0f);   // live contact heat
            // [visual] The firebox spill heats up with the first few percent
            // of the 600 s-normalised burn (it used to assume a 46 s burn where
            // 0.06..0.42 was the visible ignition ramp).
            float p = std::clamp((b - 0.004f) / 0.11f, 0.0f, 1.0f);
            bgFire += p * (0.25f + 0.75f * h);
            bedMaturity += b;
            meanHeat += h;
            ++fireBodies;
        } else if (consumed) {
            // [gameplay] Terminal embers: fully converted (maturity 1) and a
            // warm firebox that decays with residual emberHeat (fuel.w), reaching
            // the same ~0.97 budget the active ramp had at consumption -> no pop.
            float emb = std::clamp(st.bodyFuel[i].w, 0.0f, 1.0f);   // residual emberHeat
            bgFire += emb * (0.25f + 0.75f * emb);
            bedMaturity += 1.0f;
            meanHeat += emb;
            ++fireBodies;
        }
    }
    bgFire *= 0.20f;
    if (fireBodies > 0) { bedMaturity /= (float)fireBodies; meanHeat /= (float)fireBodies; }

    FinalFrameCB data{};
    data.viewProj = viewProj_;
    data.invViewProj = invViewProj_;
    data.camPos = { eye_.x, eye_.y, eye_.z, st.time };
    data.params = { st.time, st.seed, st.exposure, st.ember };
    data.res = { (float)renderW_, (float)renderH_, (float)nb, st.relief };
    data.misc = { 0.0f, -0.24f, 0.0f, bgFire };
    for (int i = 0; i < kFinalMaxBodies; ++i) {
        data.bodyPose[i] = (i < nb) ? st.bodyPose[i] : XMFLOAT4{ 0, 0, 0, 0 };
        data.bodyDims[i] = (i < nb) ? st.bodyDims[i] : XMFLOAT4{ 0, 0, 0, 0 };
        data.bodyThermal[i] = (i < nb) ? st.bodyThermal[i] : XMFLOAT4{ 0, 0, 0, 0 };
        data.bodyQuat[i] = (i < nb) ? st.bodyQuat[i] : XMFLOAT4{ 0, 0, 0, 1 };
        data.bodyXform[i] = (i < nb) ? st.bodyXform[i] : XMFLOAT4{ 0, 0, 0, 0 };
        // [gameplay] per-log combustion channels -> GPU (ember heat, age, flags)
        data.bodyFuel[i] = (i < nb) ? st.bodyFuel[i] : XMFLOAT4{ 0, 0, 0, 0 };
        data.bodyFuelInfo[i] = (i < nb) ? st.bodyFuelInfo[i] : XMFLOAT4{ 0, 0, 0, 0 };
        for (int k = 0; k < kFinalContactsPerBody; ++k)
            data.bodyContact[i * kFinalContactsPerBody + k] = (i < nb) ? st.bodyContact[i * kFinalContactsPerBody + k] : XMFLOAT4{ 0, 0, 0, 0 };
        // [char] per-contact hotness / kind / weight / partner -> GPU
        for (int k = 0; k < kFinalContactsPerBody; ++k)
            data.bodyContactHeat[i * kFinalContactsPerBody + k] = (i < nb) ? st.bodyContactHeat[i * kFinalContactsPerBody + k] : XMFLOAT4{ 0, 2, 0, 0 };
    }
    // world: every live body is drawn from its simulated pose.  The held log
    // is one of these instances (pose.w = 1); there is no extra aim-only ghost.
    for (int i = 0; i < kFinalMaxFlames; ++i) {
        data.flamePos[i] = (i < nf) ? st.flamePos[i] : XMFLOAT4{ 0, 0, 0, 0 };
        data.flameData[i] = (i < nf) ? st.flameData[i] : XMFLOAT4{ 0, 0, 0, 0 };
    }
    // [char] Optional diagnostic frame dump for the mask / contact-
    // correlation metrics (FIRELIGHT_FRAME_DUMP=<path>): header {magic, cb bytes,
    // width, height} + the exact FinalFrameCB that is about to be uploaded.
    // Off by default; deterministic; never read by gameplay.
    if (const char* dumpPath = std::getenv("FIRELIGHT_FRAME_DUMP")) {
        if (dumpPath[0] != 0) {
            std::ofstream df(dumpPath, std::ios::binary | std::ios::trunc);
            if (df) {
                const std::uint32_t hdr[4] = { 0x39434841u, (std::uint32_t)sizeof(FinalFrameCB),
                                               (std::uint32_t)width_, (std::uint32_t)height_ };
                df.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
                df.write(reinterpret_cast<const char*>(&data), sizeof(data));
                df.flush();
            }
        }
    }
    auto uploadFrame = [&](float kind, float bg) {
        data.misc.z = kind;
        data.misc.w = bg;
        D3D11_MAPPED_SUBRESOURCE ms{};
        check(ctx_->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms), "Map(CB)");
        memcpy(ms.pData, &data, sizeof(FinalFrameCB));
        ctx_->Unmap(cb_.Get(), 0);
    };

    // ---- per-frame fuel volume from the contact-rooted flame particles ------------
    // [perf] The legacy analytic fire (LF_MODE > 0, the default) never samples the
    // CPU-voxelised 3D fuel texture.  Skip the 225k-voxel rebuild + 0.9 MB texture upload
    // unless the legacy FirePS path or the FLAME_DEBUG diagnostics actually need it.
    // (Pixels are unchanged: lastFuelMax_ only feeds gFireB.x, read by FirePS, not by LegacyFirePS.)
    const bool legacyFirePath = flameTune("LF_MODE", 1.0f) > 0.5f;
    const bool fuelNeeded = !legacyFirePath || std::getenv("FLAME_DEBUG") != nullptr || std::getenv("FLAME_DEBUG_DUMP") != nullptr;
    XMFLOAT3 boxMin{ -0.45f, -0.05f, -0.18f }, boxMax{ 0.45f, 0.60f, 0.18f };
    if (fuelNeeded) {
        buildFuelVolume(st, nf, boxMin, boxMax);
        ctx_->UpdateSubresource(fuelTex_.Get(), 0, nullptr, fuelVol_.data(),
                                (UINT)kFuelW * 4u, (UINT)kFuelW * kFuelH * 4u);
    }

    FlameAuxCB aux{};
    aux.boxMin = { boxMin.x, boxMin.y, boxMin.z, 0.0f };
    aux.boxMax = { boxMax.x, boxMax.y, boxMax.z, 0.0f };
    static const float tuneGain = flameTune("FLAME_GAIN", kFireGain);
    static const float tuneSigma = flameTune("FLAME_SIGMA", kFireSigma);
    static const float tuneBloomT = flameTune("FLAME_BLOOM_T", kBloomTight);
    static const float tuneBloomW = flameTune("FLAME_BLOOM_W", kBloomWide);
    static const float tuneBloomThr = flameTune("FLAME_BLOOM_THR", kBloomThresh);
    static const float tuneNormTarget = flameTune("FLAME_NORM_TARGET", kFuelNormTarget);
    static const float tuneNormMax = flameTune("FLAME_NORM_MAX", kFuelNormMax);
    // Young fires (few, small, low-intensity flame particles) fill much less of the
    // fuel volume; normalising the peak voxel back to kFuelNormTarget keeps their
    // ridges hot and structured instead of a dim pale bubble.  Mature fires
    // (fuelMax > target) are untouched (scale = 1).
    const float fuelScale = std::clamp(tuneNormTarget / std::max(lastFuelMax_, 0.05f), 1.0f, tuneNormMax);
    // Live flux (sum of particle intensities): young fires have much less of it.
    // They get a modest emission boost (gFireA.w, 1.0 for mature fires) so the first
    // tongue tips after ignition read clearly instead of as a dim orange smudge.
    float totalFlux = 0.0f;
    for (int j = 0; j < nf; ++j) {
        const XMFLOAT4& fp = st.flamePos[j];
        const XMFLOAT4& fd = st.flameData[j];
        if (fd.z > 0.008f && fd.x > 0.01f && fp.w > 0.004f) totalFlux += fd.z;
    }
    const float young = 1.0f - std::clamp((totalFlux - 15.0f) / 9.0f, 0.0f, 1.0f);   // 1 below flux 15, 0 above 24
    static const float tuneYoung = flameTune("FLAME_YOUNG_BOOST", kYoungEmissionBoost);
    const float youngBoost = 1.0f + tuneYoung * (young * young * (3.0f - 2.0f * young));
    aux.fireA = { st.time, tuneGain, (float)kFireSteps, youngBoost };
    aux.fireB = { fuelScale, tuneBloomT, tuneBloomW, tuneSigma };
    static const float tuneBaseD = flameTune("FLAME_BASE_DENS", kBaseDensity);
    static const float tuneBaseT = flameTune("FLAME_BASE_TEMP", kBaseTemp);
    aux.fireC = { tuneBaseD, tuneBaseT, 0.0f, bedMaturity };   // .w = ash-bed burn maturity (stage3-char)
    // [legacy-fire] final-v13 fire bridge parameters. Development-only env hooks:
    //   LF_MODE 0=current legacy FirePS, 1=legacy deepFolds (default), 2=legacy plain
    //   LF_GAIN fireSample gain, LF_EXT extinction scale, LF_TRIM fixed composite trim
    //   LF_SCALE legacy metres per legacy metre, LF_OFFX/Y/Z legacy-space offset
    //   LF_STEPS raymarch steps (8..160), LF_BLOOM_T / LF_BLOOM_W legacy bloom weights
    static const float tuneLegacyMode = flameTune("LF_MODE", 1.0f);
    // Tuned prototype defaults = candidate v12 of reports/stage3-legacy-fire:
    // gain 0.85, extinction x0.8, volume scale 0.70, offZ -0.0121, bloom 0.06/0.07.
    // [perf] Ray-march samples 88 -> 56 (LF_STEPS can still override, 8..160):
    // measured vs 88 at 1440x810 burning bt2.5/bt5.0: PSNR 57.1/55.9 dB, SSIM 0.99988/
    // 0.99992, mean abs diff 0.040/255, Y'>=240 pixel count still 0 (see reports/perf).
    static const float tuneLegacyGain = flameTune("LF_GAIN", 0.85f);
    static const float tuneLegacyExt = flameTune("LF_EXT", 0.80f);
    static const float tuneLegacyTrim = flameTune("LF_TRIM", 1.0f);
    static const float tuneLegacyScale = flameTune("LF_SCALE", 0.70f);
    static const float tuneLegacyOffX = flameTune("LF_OFFX", 0.0f);
    static const float tuneLegacyOffY = flameTune("LF_OFFY", 0.155f);
    static const float tuneLegacyOffZ = flameTune("LF_OFFZ", -0.0121f);
    static const float tuneLegacySteps = flameTune("LF_STEPS", 56.0f);
    static const float tuneLegacyBloomT = flameTune("LF_BLOOM_T", 0.06f);
    static const float tuneLegacyBloomW = flameTune("LF_BLOOM_W", 0.07f);
    // [legacy-fire] Pile anchoring.  LF_ANCHOR=1 (default) translates the legacy
    // volume with the placed pile centroid relative to the canonical settled pile;
    // LF_ANCHOR=0 keeps the prototype's fixed canonical offset.
    static const float tuneLegacyAnchor = flameTune("LF_ANCHOR", 1.0f);
    // legacy reference centroid of the canonical settled 7-log DOF pile, used
    // ONLY when the host has not supplied a fire anchor (st.fireRefValid).
    static const float kLegacyRefCx = 0.00419f, kLegacyRefCy = 0.08752f, kLegacyRefCz = -0.02500f;
    XMFLOAT3 pileC{}, pileMin{}, pileMax{};
    const int hearthLogs = legacyPileMetrics(st, nb, pileC, pileMin, pileMax);
    const float refCx = st.fireRefValid ? st.fireRef.x : kLegacyRefCx;
    const float refCy = st.fireRefValid ? st.fireRef.y : kLegacyRefCy;
    const float refCz = st.fireRefValid ? st.fireRef.z : kLegacyRefCz;
    // [legacy-fire] Ignition ramp.  The final-v13 fire volume is a fixed, fully
    // developed hearth fire; legacy must not show it before ignition or while
    // the fire is still small/dying.  Modulate its gain by the live mean burn
    // progress and mean body heat so the overlay follows the game's lifecycle
    // (ready/empty/aim -> no fire, bt2 -> partial, bt5+ -> full, burnout -> fade).
    // LF_RAMP=0 disables the ramp (legacy full-strength fire in every state).
    static const float tuneLegacyRampOn = flameTune("LF_RAMP", 1.0f);
    static const float tuneLegacyBurnLo = flameTune("LF_BURN_LO", 0.08f);
    static const float tuneLegacyBurnHi = flameTune("LF_BURN_HI", 0.42f);
    static const float tuneLegacyHeatLo = flameTune("LF_HEAT_LO", 0.25f);
    static const float tuneLegacyHeatHi = flameTune("LF_HEAT_HI", 0.80f);
    auto ramp01 = [](float x, float lo, float hi) {
        float t = std::clamp((x - lo) / std::max(hi - lo, 1.0e-4f), 0.0f, 1.0f);
        return t * t * (3.0f - 2.0f * t);
    };
    float legacyRamp = 1.0f;
    if (tuneLegacyRampOn > 0.5f)
        legacyRamp = ramp01(bedMaturity, tuneLegacyBurnLo, tuneLegacyBurnHi) * ramp01(meanHeat, tuneLegacyHeatLo, tuneLegacyHeatHi);
    const float legacySc = 1.0f / std::max(tuneLegacyScale, 0.05f);
    float legacyOffX = tuneLegacyOffX, legacyOffY = tuneLegacyOffY, legacyOffZ = tuneLegacyOffZ;
    if (tuneLegacyAnchor > 0.5f && hearthLogs > 0) {
        // world: anchor to the live centroid of the HEARTH logs relative to the
        // centroid captured at ignition (fireRef).  Rack spares are ignored.
        legacyOffX += legacySc * (refCx - pileC.x);
        legacyOffY += legacySc * (refCy - pileC.y);
        legacyOffZ += legacySc * (refCz - pileC.z);
    }
    // Development-only anchor trace (stderr; never affects rendering).
    static int dbgLegacyAnchorOnce = 0;
    if (std::getenv("LF_WORLD_TRACE") && dbgLegacyAnchorOnce++ == 0) {
        fprintf(stderr, "S4FIRE hearthLogs=%d centroid=(%.5f,%.5f,%.5f) ref=(%.5f,%.5f,%.5f) valid=%d ramp=%.4f off=(%.5f,%.5f,%.5f) gain=%.4f\n",
                hearthLogs, pileC.x, pileC.y, pileC.z, refCx, refCy, refCz, (int)st.fireRefValid, legacyRamp,
                legacyOffX, legacyOffY, legacyOffZ, tuneLegacyGain * legacyRamp);
    }
    aux.legacyMap0 = { legacyOffX, legacyOffY, legacyOffZ, legacySc };
    aux.legacyMap1 = { tuneLegacyGain * legacyRamp, tuneLegacyExt, tuneLegacyTrim, tuneLegacyMode };
    if (tuneLegacyMode > 0.5f) {
        aux.fireA.z = std::clamp(tuneLegacySteps, 8.0f, 160.0f);   // legacy march uses gFireA.z too
        aux.fireB.y = tuneLegacyBloomT;                            // legacy bloom weights replace the legacy ones
        aux.fireB.z = tuneLegacyBloomW;
    }
    // [contact fire] Contact-rooted fire (default CF_MODE=1).  It replaces
    // the visible legacy final-v13 volume: the march is evaluated directly from
    // the tongue roots in st.rootPos/rootData/rootShape (real Jolt contact
    // points, filled by GameSession::UpdateFireRoots).  CF_MODE=0 restores the
    // legacy centroid-anchored volume for A/B captures with the same exe.
    static const float tuneContactMode = flameTune("CF_MODE", 1.0f);
    // [fire] emission gain 0.92 -> 0.82: the on-screen flame is smaller inside
    // the larger sampling volume (shorter/narrower tongues, see UpdateFireRoots, plus a
    // lower emission amplitude so the dim outer skirts fall into the fade of the skirt).
    static const float tuneContactGain = flameTune("CF_GAIN", 0.82f);
    // [final] 96 -> 56 samples on the merged contact+split candidate.
    // [final] 56 -> 44 after the three-way merge: the sideways earlier-throw
    // pile exposes 30 real contact roots (vs 25 at earlier) inside the enlarged soft
    // bounds from earlier-fire, raising the 56-step fire pass from ~8.56 ms to
    // ~11.0 ms and pushing the 16.67 ms vsync budget. At 44 the merged exe restores
    // burning uncapped FPS to the earlier baseline (59.06 vs 59.07 mean) and vsync
    // to 54.0 vs 53.4 mean in this session. Quality A/B at 1600x900 (44 vs 56):
    // bt2.5 PSNR 58.03 dB / SSIM8 0.999750, bt5.0 55.10 dB / 0.999290,
    // bt7.0 54.15 dB / 0.999312; zero clipped pixels, smoke and light unchanged.
    // See reports/final/README.md. CF_STEPS still overrides 8..160 for experiments.
    // [perf] Sampler count stays 44 (quality unchanged vs final). The
    // speed-up comes from the reports/perf shader-loop work: a conservative
    // per-root reach reject before sway/pow, lazy shared turbulence, CPU-packed
    // 1/H, a squared ellipse test and moving radialWin past the dRaw reject.
    // Measured at 1440x810 vsync (mean of burning windows): fire 9.06 -> 7.25 ms, total
    // 15.48 -> 13.73 ms, burning mean 50.26 -> 58.2-58.8 fps. CF_STEPS=40 was
    // probed (fire 6.67 ms, total 13.13 ms) but lowers PSNR/SSIM vs default
    // (50.2-54.7 dB / 0.9976-0.9994), so it is not the baked default.
    static const float tuneContactSteps = flameTune("CF_STEPS", 44.0f);
    static const float tuneContactExt = flameTune("CF_EXT", 0.80f);
    const bool contactFireOn = tuneContactMode > 0.5f;
    float crownX = 0.0f, crownZ = 0.0f;       // heat-weighted crown axis (also drives the bounce-light sway)
    float crownMerge = 1.0f;
    if (contactFireOn) {
        aux.fireA = { st.time, tuneContactGain, std::clamp(tuneContactSteps, 8.0f, 160.0f), 1.0f };
        aux.legacyMap0 = { 0.0f, 0.0f, 0.0f, 1.0f };     // contact shader does not read it
        aux.legacyMap1 = { tuneContactGain, tuneContactExt, tuneLegacyTrim, 1.0f }; // .w>0.5 keeps the fixed composite trim
        aux.fireB.y = tuneLegacyBloomT;
        aux.fireB.z = tuneLegacyBloomW;
        // [fire] the contact shader writes smoke coverage in the fire target alpha.
        aux.smoke = { 0.0f, 0.0f, 0.0f, 1.0f };
        const int nr = std::clamp(st.rootCount, 0, kFinalMaxFireRoots);
        static const float tuneContactMerge = flameTune("CF_MERGE", 1.00f);   // plume convergence toward the crown axis
        // Heat-weighted crown axis above the pile (buoyant flames merge into it).
        crownMerge = tuneContactMerge;
        float crownW = 0.0f;
        float crownBaseW = 0.0f;
        crownX = 0.0f; crownZ = 0.0f;
        for (int j = 0; j < nr; ++j) {
            const XMFLOAT4& rp = st.rootPos[j];
            const XMFLOAT4& rdta = st.rootData[j];
            const float w = std::max(rdta.z, 0.0f) * rp.w * rdta.x;
            crownX += rp.x * w; crownZ += rp.z * w; crownW += w;
            crownBaseW += rp.w * rdta.x;
        }
        if (crownW > 1.0e-8f) { crownX /= crownW; crownZ /= crownW; }
        aux.rootParams = { (float)nr, crownX, crownZ, tuneContactMerge };
        XMFLOAT3 bmin{ 1.0e9f, 1.0e9f, 1.0e9f }, bmax{ -1.0e9f, -1.0e9f, -1.0e9f };
        float tipMaxY = -1.0e9f, footMinY = 1.0e9f;
        for (int j = 0; j < nr; ++j) {
            aux.rootPos[j] = st.rootPos[j];
            // [perf] GPU-facing copy packs 1/H into .w (the shader never
            // reads "kind"); cfFireSample turns the per-root height division
            // into a multiply.  st.rootData itself keeps kind in .w for the
            // bounce-light clustering below.
            aux.rootData[j] = { st.rootData[j].x, st.rootData[j].y, st.rootData[j].z,
                                1.0f / std::max(st.rootData[j].x, 0.01f) };
            aux.rootShape[j] = st.rootShape[j];
            const XMFLOAT4& rp = st.rootPos[j];
            const XMFLOAT4& rdta = st.rootData[j];
            const XMFLOAT4& rs = st.rootShape[j];
            tipMaxY = std::max(tipMaxY, rp.y + rdta.x);
            footMinY = std::min(footMinY, rp.y);
            bmin.x = std::min(bmin.x, rp.x - 0.06f); bmax.x = std::max(bmax.x, rp.x + 0.06f);
            bmin.z = std::min(bmin.z, rp.z - 0.06f); bmax.z = std::max(bmax.z, rp.z + 0.06f);
            bmin.y = std::min(bmin.y, rp.y - 0.006f); bmax.y = std::max(bmax.y, rp.y + rdta.x * 1.02f);
            // conservative per-root bounds from the actual tongue formula.
            // [fire] the radial reach is CF_RADIAL_MAX r (was 1.75 r), i.e. the
            // complete soft skirt is enclosed, and the whole box gets an extra margin.
            for (int k = 0; k <= 16; ++k) {
                const float h = std::min((float)k / 16.0f, 1.0f);
                const float r = rp.w * std::pow(std::max(1.0f - h, 0.0f), 0.60f) * (0.78f + 0.34f * std::sin(3.14159265f * std::min(h * 1.08f, 1.0f)));
                const float hs = std::sqrt(h);
                const float swayAmp = rs.w * h * hs * 1.48f;             // |sin + 0.48 sin| <= 1.48
                const float conv = tuneContactMerge * h * h * h;
                const float cx = rp.x + rs.x * h * h + (crownX - rp.x) * conv;
                const float cz = rp.z + rs.y * h * h + (crownZ - rp.z) * conv * 0.6f;
                const float zsway = 0.55f * rs.w * h * h;
                bmin.x = std::min(bmin.x, cx - kCfRadialMax * r - swayAmp); bmax.x = std::max(bmax.x, cx + kCfRadialMax * r + swayAmp);
                bmin.z = std::min(bmin.z, cz - kCfRadialMax * 0.80f * r - zsway);  bmax.z = std::max(bmax.z, cz + kCfRadialMax * 0.80f * r + zsway);
            }
        }
        if (nr > 0) {
            bmin.x -= kCfBoxMarginXZ; bmax.x += kCfBoxMarginXZ;
            bmin.z -= kCfBoxMarginXZ; bmax.z += kCfBoxMarginXZ;
            bmin.y = footMinY - kCfBoxMarginBottom;
            bmax.y = tipMaxY + kCfBoxMarginTop;
            aux.boxMin = { bmin.x, bmin.y, bmin.z, 0.0f };
            aux.boxMax = { bmax.x, bmax.y, bmax.z, 0.0f };
            // [fire] smoke plume: born just above the tallest tongue support (all
            // flame density is zero for y > tipMaxY) and fading inside the arch opening.
            const float archTop = -0.23133333f + std::sqrt(std::max(0.81133333f * 0.81133333f - crownX * crownX, 0.0f));
            const float smokeTop = std::min(0.535f, archTop - 0.060f);
            const float smokeBase = tipMaxY + 0.004f;
            static const float tuneSmoke = flameTune("CF_SMOKE", 1.0f);
            // Smoke production follows the fire's strength: the tongue-volume-weighted
            // mean intensity is ~0.66 at bt2.5 and ~0.9 from bt5 on, so the young fire
            // gets a lighter plume while mature stages keep the tuned density.
            const float meanRootI = crownW / std::max(crownBaseW, 1.0e-8f);
            const float smokeLoad = std::clamp((meanRootI - 0.50f) / 0.35f, 0.0f, 1.0f);
            aux.smoke = { smokeBase, smokeTop, kSmokeSigma * std::max(tuneSmoke, 0.0f) * (0.55f + 0.45f * smokeLoad), 1.0f };
            if (smokeTop <= smokeBase + 0.03f) aux.smoke = { 0.0f, 0.0f, 0.0f, 1.0f };
        }
        static int dbgContactTraceOnce = 0;   // dev-only trace, never affects pixels
        if (std::getenv("CF_TRACE") && dbgContactTraceOnce++ == 0) {
            fprintf(stderr, "CF roots=%d box=(%.3f,%.3f,%.3f)..(%.3f,%.3f,%.3f) smokeBase=%.3f smokeTop=%.3f smokeSigma=%.3f gain=%.3f steps=%.0f meanRootI=%.3f\n",
                    nr, bmin.x, bmin.y, bmin.z, bmax.x, bmax.y, bmax.z, aux.smoke.x, aux.smoke.y, aux.smoke.z, tuneContactGain, aux.fireA.z,
                    nr > 0 ? crownW / std::max(crownBaseW, 1.0e-8f) : 0.0f);
        }
    }
    aux.postA = { 0.0f, 0.0f, 0.0f, 1.0f };
    aux.postB = { 0.0f, 0.0f, 1.0f / (float)std::max(1, fireW_), 1.0f / (float)std::max(1, fireH_) };

    // ========================================================================
    // [lighting] Contact-rooted fire bounce lights (BounceCB, b3).
    // Up to 12 point lights clustered from the burning contact roots (on the same
    // tongue curve the contact fire raymarches) + up to 4 short-line lights on the
    // hot top surfaces of the burning logs.  Every flux is inverse-square with a
    // small core radius and multi-rate deterministic flicker.  Tunables are
    // development-only env hooks; the baked defaults are the submitted values.
    // ========================================================================
    BounceAuxCB bounce{};
    int fbRootLights = 0, fbTopLights = 0;
    {
        // [round64-tune / earlier-final r2] Bounded second calibration after visual review
        // of r1 ("overdone yellow-gold glaze, soot/shadow lost"). Compared with r1 defaults
        // (0.095/0.056/0.23/2.80/1.25/0.060/0.070, sheen target 0.36, top spec 1.0):
        // root/top flux x0.86/x0.75, diffuse x0.89, specular x0.80, sheen x0.64, bounce
        // x0.72, rim x0.63, top-line specular x0.60 (col.w), rougher sheen target (0.36 ->
        // 0.52) and +0.05..0.08 roughness on fire-lit surfaces. Net added lighting ~0.56x r1:
        // dark matte soot restored while warm pools and soft highlights remain. This is the
        // experiments/lighting r2 calibration (exe 318B37A3...8F96), merged value-for-value.
        static const float fbRootFlux   = flameTune("FB_ROOT_FLUX", 0.082f);
        static const float fbTopFlux    = flameTune("FB_TOP_FLUX", 0.042f);
        static const float fbDiffGain   = flameTune("FB_DIFF", 0.205f);
        static const float fbSpecGain   = flameTune("FB_SPEC", 2.25f);
        static const float fbSheenGain  = flameTune("FB_SHEEN", 0.80f);
        static const float fbBounceGain = flameTune("FB_BOUNCE", 0.043f);
        static const float fbRimGain    = flameTune("FB_RIM", 0.044f);
        static const float fbTopSpec    = flameTune("FB_TOP_SPEC", 0.60f);   // top-line specular weight (col.w)
        static const float fbRootSpec   = 1.0f;
        static const float fbOldGain    = flameTune("FB_OLD", 0.0f);
        static const float fbRootSoft   = flameTune("FB_SOFT", 0.018f);
        // 9 strongest root clusters + 3 hottest log-top short lines = 12 lights (the 3060
        // vsync budget; see reports/lighting README performance section).
        static const float fbRootCount  = flameTune("FB_ROOT_COUNT", 9.0f);
        static const float fbTopCount   = flameTune("FB_TOP_COUNT", 3.0f);
        static const float fbLogCount   = flameTune("FB_LOG_LIGHTS", 8.0f);   // logs pass: all tops + strongest roots
        static const float fbTopSoft    = flameTune("FB_TOP_SOFT", 0.022f);
        static const float fbLumH       = flameTune("FB_LUM_H", 0.40f);
        static const float fbClusterR   = flameTune("FB_CLUSTER_R", 0.105f);
        auto fbHash = [](float x, float y, float z, float salt) {
            const float v = std::sin(x * 127.1f + y * 311.7f + z * 74.7f + salt * 19.19f) * 43758.5453f;
            return v - std::floor(v);
        };
        int bi = 0;
        const float tt = st.time;
        const int nr = std::clamp(st.rootCount, 0, kFinalMaxFireRoots);
        if (contactFireOn && nr > 0) {
            struct RCl { float sx=0, sy=0, sz=0, sw=0, hot=0, maxH=0, maxW=0, cnt=0; };
            RCl cl[32];
            int nc = 0;
            const float h = fbLumH;
            const float hs = std::sqrt(h);
            for (int j = 0; j < nr; ++j) {
                const XMFLOAT4& rp = st.rootPos[j];
                const XMFLOAT4& rd = st.rootData[j];
                const XMFLOAT4& rs = st.rootShape[j];
                const float si = std::clamp(rd.z, 0.0f, 1.0f);
                if (si < 0.03f) continue;
                // Luminous centroid on the SAME tongue curve the GPU raymarches
                // (contact_fire.hlsl): zero at the root, buoyant lean + sway at h.
                const float tsw = tt * rs.z;
                const float sway = rs.w * h * hs * (std::sin(rd.y + 5.1f * h - tsw * 1.9f) + 0.48f * std::sin(rd.y * 1.6f + 9.4f * h - tsw * 3.15f));
                const float zsway = 0.55f * rs.w * h * h * std::sin(rd.y * 1.3f + 5.6f * h - tsw * 1.55f);
                const float conv = crownMerge * h * h * h;
                const float ex = rp.x + rs.x * h * h + (crownX - rp.x) * conv + sway;
                const float ez = rp.z + rs.y * h * h + (crownZ - rp.z) * conv * 0.6f + zsway;
                const float ey = rp.y + rd.x * h;
                const float kindK = (rd.w > 0.5f) ? 0.62f : 1.0f;
                const float w = si * kindK;
                // Cluster membership uses the sway-free anchor so a light never jumps
                // between clusters; only the cluster's luminous centroid sways.
                const float axp = rp.x + rs.x * h * h + (crownX - rp.x) * conv;
                const float azp = rp.z + rs.y * h * h + (crownZ - rp.z) * conv * 0.6f;
                int best = -1; float bestD = 1.0e9f;
                for (int c = 0; c < nc; ++c) {
                    const float cx = cl[c].sx / cl[c].sw, cy = cl[c].sy / cl[c].sw, cz = cl[c].sz / cl[c].sw;
                    const float dx = axp - cx, dy = ey - cy, dz = azp - cz;
                    const float d = dx * dx + 0.5f * dy * dy + dz * dz;
                    if (d < bestD) { bestD = d; best = c; }
                }
                if (best < 0 || bestD > fbClusterR * fbClusterR) {
                    if (nc >= 32) continue;
                    best = nc++;
                    cl[best] = RCl{};
                }
                RCl& c = cl[best];
                c.sx += ex * w; c.sy += ey * w; c.sz += ez * w; c.sw += w;
                c.hot += si * w;
                c.maxH = std::max(c.maxH, rd.x); c.maxW = std::max(c.maxW, rp.w);
                c.cnt += 1.0f;
            }
            struct OutL { float x, y, z, flux, hot, phase, rate; };
            OutL outs[32]; int no = 0;
            for (int c = 0; c < nc; ++c) {
                const RCl& q = cl[c];
                if (q.sw < 1.0e-5f) continue;
                const float meanI = q.hot / q.sw;
                const float areaK = std::clamp(q.maxW / 0.05f, 0.35f, 1.5f) * std::clamp(q.maxH / 0.24f, 0.30f, 1.45f);
                OutL o;
                o.x = q.sx / q.sw; o.y = q.sy / q.sw; o.z = q.sz / q.sw;
                o.flux = meanI * areaK * (0.70f + 0.30f * std::min(1.0f, q.cnt / 3.0f));
                o.hot = meanI;
                // deterministic phase / rate anchored to the static cluster centre
                o.phase = fbHash(o.x, o.y, o.z, 3.0f) * 6.2831853f;
                o.rate = 7.5f + 4.5f * fbHash(o.x, o.y, o.z, 7.0f);
                outs[no++] = o;
            }
            std::sort(outs, outs + no, [](const OutL& a, const OutL& b) { return a.flux > b.flux; });
            const int nUse = std::min(no, std::max(0, (int)fbRootCount));
            for (int k = 0; k < nUse && bi < kFinalMaxBounceLights; ++k) {
                const OutL& o = outs[k];
                // Visible multi-rate flicker (mean 1, range ~0.62..1.34), deterministic in time.
                float fl = 1.0f + 0.20f * std::sin(tt * o.rate + o.phase)
                                + 0.10f * std::sin(tt * (o.rate * 2.13f + 1.7f) + o.phase * 1.9f)
                                + 0.055f * std::sin(tt * (o.rate * 0.47f + 0.9f) + o.phase * 0.6f);
                fl = std::max(fl, 0.25f);
                const float flux = fbRootFlux * o.flux * fl;
                bounce.pos[bi] = { o.x, o.y, o.z, fbRootSoft };
                // col.w = per-light specular weight (root clusters keep 1.0)
                // [stage12-coals] less saturated warm flux (was 0.36/0.095): the hot shot
                // glowed neon orange on the red brick; a peachy warm keeps the pool.
                bounce.col[bi] = { flux, (0.425f + 0.10f * o.hot) * flux, (0.155f + 0.050f * o.hot) * flux, fbRootSpec };
                bounce.axis[bi] = { 0.0f, 0.0f, 0.0f, 0.0f };
                ++bi; ++fbRootLights;
            }
        }
        // Hot top surfaces of the burning logs: short-line lights along the log axis,
        // hugging the upward-facing bark at radius*0.86 (same frame as UpdateFlames).
        // (only while real contact roots burn: BurnedOut keeps the earlier legacy look)
        if (contactFireOn && fbRootLights > 0 && nb > 0 && fbTopCount > 0.5f) {
            struct TopL { int i; float flux, hot; };
            TopL tops[16]; int nt = 0;
            for (int i = 0; i < nb; ++i) {
                const XMFLOAT4& p = st.bodyPose[i];
                const XMFLOAT4& d = st.bodyDims[i];
                const XMFLOAT4& th = st.bodyThermal[i];
                if (p.w > 0.5f || st.bodyXform[i].y < 0.5f) continue;
                if (th.z < 0.04f || d.z < 0.08f) continue;
                const float fire = th.z * (0.40f + 0.60f * std::clamp(th.x, 0.0f, 1.0f));
                if (fire < 0.02f) continue;
                tops[nt++] = { i, fire * std::clamp(d.y / 0.36f, 0.5f, 1.5f), std::clamp(th.x, 0.0f, 1.0f) };
            }
            std::sort(tops, tops + nt, [](const TopL& a, const TopL& b) { return a.flux > b.flux; });
            const int nUse = std::min(nt, std::max(0, (int)fbTopCount));
            for (int k = 0; k < nUse && bi < kFinalMaxBounceLights; ++k) {
                const int i = tops[k].i;
                const XMFLOAT4& p = st.bodyPose[i];
                const XMFLOAT4& d = st.bodyDims[i];
                const XMFLOAT4& q = st.bodyQuat[i];
                float ax = 2.0f * (q.x * q.y - q.w * q.z);
                float ay = 1.0f - 2.0f * (q.x * q.x + q.z * q.z);
                float az = 2.0f * (q.y * q.z + q.w * q.x);
                const float al = std::sqrt(ax * ax + ay * ay + az * az);
                if (al > 1.0e-6f) { ax /= al; ay /= al; az /= al; }
                float rx = -ax * ay, ry = 1.0f - ay * ay, rz = -az * ay;
                float rl = std::sqrt(rx * rx + ry * ry + rz * rz);
                if (rl < 0.15f) { rx = 0.0f; ry = 1.0f; rz = 0.0f; rl = 1.0f; }
                rx /= rl; ry /= rl; rz /= rl;
                // [burn geometry] bodyDims.x/y are the EFFECTIVE (burn-scaled)
                // radius / length shared with the Jolt hull and VSMain.  There
                // is no separate visual drop or shrink mirror any more: this
                // short-line light hugs the same surface the flame sparks use.
                const float rad = d.x;
                const float cx = p.x + rx * rad * 0.86f, cy = p.y + ry * rad * 0.86f, cz = p.z + rz * rad * 0.86f;
                const float seg = d.y * 0.5f * 0.60f;
                const float phase = fbHash(p.x, p.y, p.z, 11.0f) * 6.2831853f;
                const float rate = 5.5f + 3.5f * fbHash(p.x, p.y, p.z, 17.0f);
                float fl = 1.0f + 0.16f * std::sin(tt * rate + phase)
                                + 0.08f * std::sin(tt * (rate * 2.31f + 1.3f) + phase * 2.0f)
                                + 0.045f * std::sin(tt * (rate * 0.53f) + phase * 0.7f);
                fl = std::max(fl, 0.3f);
                const float flux = fbTopFlux * tops[k].flux * fl;
                const float hot = tops[k].hot;
                bounce.pos[bi] = { cx, cy, cz, fbTopSoft };
                // [round64-tune] top-surface short lines emit mostly diffuse warmth; their
                // proximity to the logs made grazing highlights too strong -> col.w = FB_TOP_SPEC.
                bounce.col[bi] = { flux, (0.395f + 0.10f * hot) * flux, (0.125f + 0.040f * hot) * flux, fbTopSpec };
                bounce.axis[bi] = { ax * seg, ay * seg, az * seg, 0.0f };
                ++bi; ++fbTopLights;
            }
        }
        (void)fbLumH;
        // Order the buffer [top short-line lights][root point lights] (strongest first):
        // EnvPS shades all 12; the logs pass shades only the first gBLParams.y (8) =
        // all top-surface lines + the strongest root clusters (the 3060 vsync budget).
        const int fbNTops = fbTopLights, fbNRoots = fbRootLights;
        if (fbNTops > 0 && fbNRoots > 0) {
            XMFLOAT4 tp[kFinalMaxBounceLights], tc[kFinalMaxBounceLights], ta[kFinalMaxBounceLights];
            int m = 0;
            for (int k = fbNRoots; k < bi; ++k) { tp[m] = bounce.pos[k]; tc[m] = bounce.col[k]; ta[m] = bounce.axis[k]; ++m; }
            for (int k = 0; k < fbNRoots; ++k) { tp[m] = bounce.pos[k]; tc[m] = bounce.col[k]; ta[m] = bounce.axis[k]; ++m; }
            for (int k = 0; k < bi; ++k) { bounce.pos[k] = tp[k]; bounce.col[k] = tc[k]; bounce.axis[k] = ta[k]; }
        }
        // [visual, gameplay GPU/heat merge] Ember-bed glow: once a
        // log is mostly consumed its flame roots have gone, but the low coal heap
        // must keep warming the ash, hearth stone and firebox.  One deterministic,
        // slow-breathing low point light per hearth log sits in its heap.  The
        // drive is HEAT, not progress: an ACTIVE log ramps the ember light over the
        // final fifth of its own burn (burn 0.78..0.97, as visual did), and a
        // CONSUMED log uses the core's residual emberHeat (bodyFuel.w), which decays
        // exp(-t/180) after burnout -> warm tail on the ramp, dark cold ash later.
        // (Core sets bodyXform.y = 0 for consumed logs, so gating on xform.y would
        //  drop every ember light exactly when the bed becomes terminal embers.)
        if (contactFireOn && nb > 0) {
            static const float fbEmberFlux = flameTune("FB_EMBER_FLUX", 0.140f);
            for (int i = 0; i < nb && bi < kFinalMaxBounceLights; ++i) {
                const XMFLOAT4& p = st.bodyPose[i];
                if (p.w > 0.5f) continue;
                const unsigned flags = (unsigned)std::lround(st.bodyFuelInfo[i].w);
                const bool active = (flags & 1u) != 0u;
                const bool consumed = (flags & 2u) != 0u;
                float emb = 0.0f;
                if (consumed) {
                    emb = std::clamp(st.bodyFuel[i].w, 0.0f, 1.0f);        // residual emberHeat
                } else if (active) {
                    const float b = std::clamp(st.bodyFuel[i].x, 0.0f, 1.0f); // core per-log burn
                    const float e0 = std::clamp((b - 0.78f) / 0.19f, 0.0f, 1.0f);
                    emb = e0 * e0 * (3.0f - 2.0f * e0);
                } else {
                    continue;                                             // rack spare / cold log
                }
                if (emb < 0.02f) continue;
                const float phase = fbHash(p.x, p.y, p.z, 29.0f) * 6.2831853f;
                const float rate = 1.35f + 0.85f * fbHash(p.x, p.y, p.z, 31.0f);
                const float fl = 0.78f + 0.22f * std::sin(tt * rate + phase)
                                       * std::sin(tt * (rate * 0.57f + 0.4f) + phase * 1.8f);
                const float flux = fbEmberFlux * emb * std::max(fl, 0.25f);
                // [stage12-coals] a broader, stronger low ember light: the warm pool
                // on the ash/hearth was too weak next to the pale powder.
                bounce.pos[bi] = { p.x, 0.092f, p.z, 0.085f };
                bounce.col[bi] = { flux, 0.32f * flux, 0.070f * flux, 0.20f };
                bounce.axis[bi] = { 0.0f, 0.0f, 0.0f, 0.0f };
                ++bi;
            }
        }
        const int logLightCount = std::min(bi, std::max(0, (int)fbLogCount));
        // While any contact-rooted flame burns, the new lights replace the legacy
        // 8-column/56-particle loop (its gain is fbOldGain, default 0).  With no live
        // roots but residual embers (BurnedOut, extinct states) the legacy particle
        // lights stay at gain 1.0, so those states keep the accepted earlier look.
        const float fbLegacyGain = (bi > 0) ? fbOldGain : 1.0f;
        bounce.params = { (float)bi, (float)logLightCount, fbDiffGain, fbSpecGain };
        bounce.params2 = { fbSheenGain, fbBounceGain, fbRimGain, fbLegacyGain };
        static int dbgBounceOnce = 0;
        if (std::getenv("FB_TRACE") && dbgBounceOnce++ < 3) {
            fprintf(stderr, "FB count=%d roots=%d tops=%d logLights=%d diff=%.3f spec=%.3f sheen=%.3f bounce=%.3f rim=%.3f topSpec=%.2f old=%.3f\n",
                    bi, fbNRoots, fbNTops, logLightCount, fbDiffGain, fbSpecGain, fbSheenGain, fbBounceGain, fbRimGain, fbTopSpec, fbLegacyGain);
            for (int k = 0; k < bi; ++k)
                fprintf(stderr, "FBl[%02d] %s pos=(%.4f,%.4f,%.4f) flux=(%.4f,%.4f,%.4f) seg=(%.4f,%.4f,%.4f)\n", k,
                        k < fbNTops ? "top " : "root", bounce.pos[k].x, bounce.pos[k].y, bounce.pos[k].z,
                        bounce.col[k].x, bounce.col[k].y, bounce.col[k].z, bounce.axis[k].x, bounce.axis[k].y, bounce.axis[k].z);
        }
    }
    // Aggregate the live contact-rooted flame particles into 8 warm light columns
    // (equal x bins across the hearth).  Same per-particle flicker/flux weights as
    // the old per-particle loop, but the pixel shaders only loop over 8 lights.
    {
        float sumW[8] = {}, sx[8] = {}, sy[8] = {}, sz[8] = {}, cr[8] = {}, cg[8] = {}, cb[8] = {};
        for (int j = 0; j < nf; ++j) {
            const XMFLOAT4& fp = st.flamePos[j];
            const XMFLOAT4& fd = st.flameData[j];
            if (!(fd.z > 0.008f) || !(fd.x > 0.01f)) continue;
            const int b = std::clamp((int)std::floor((fp.x + 0.60f) / 0.15f), 0, 7);
            const float lpX = fp.x, lpY = fp.y + fd.x * (0.38f + 0.22f * fd.w), lpZ = fp.z;
            const float fr = fd.y * 0.137f - std::floor(fd.y * 0.137f);
            const float flick = 0.78f + 0.22f * std::sin(st.time * (6.5f + fr * 4.0f) + fd.y * 2.17f);
            const float hot = std::clamp(0.30f + fd.z * 0.75f, 0.0f, 1.0f);
            const float cr_col = 1.0f, cg_col = 0.225f + 0.245f * hot, cb_col = 0.032f + 0.093f * hot;
            const float w = fd.z * (0.65f + 0.35f * fd.z) * flick;
            sumW[b] += w; sx[b] += lpX * w; sy[b] += lpY * w; sz[b] += lpZ * w;
            cr[b] += cr_col * w; cg[b] += cg_col * w; cb[b] += cb_col * w;
        }
        for (int b = 0; b < 8; ++b) {
            if (sumW[b] > 1.0e-4f) {
                aux.lightPos[b] = { sx[b] / sumW[b], sy[b] / sumW[b], sz[b] / sumW[b], 0.0f };
                aux.lightCol[b] = { cr[b], cg[b], cb[b], 0.0f };
            }
        }
    }
    auto uploadAux = [&]() {
        D3D11_MAPPED_SUBRESOURCE ms{};
        check(ctx_->Map(flameCB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms), "Map(FlameCB)");
        memcpy(ms.pData, &aux, sizeof(FlameAuxCB));
        ctx_->Unmap(flameCB_.Get(), 0);
    };
    auto uploadBounce = [&]() {
        D3D11_MAPPED_SUBRESOURCE ms{};
        check(ctx_->Map(bounceCB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &ms), "Map(BounceCB)");
        memcpy(ms.pData, &bounce, sizeof(BounceAuxCB));
        ctx_->Unmap(bounceCB_.Get(), 0);
    };

    const float clearHdr[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    const bool prof = profileGpu && tsDisjoint_ && tsMarks_.size() == 7;
    int ringSlot = -1;
    if (prof) {
        if (live) {
            // non-blocking: pick the next ring slot whose previous query data is ready (or fresh)
            for (int attempt = 0; attempt < kTsRing; ++attempt) {
                const int cand = tsRingNext_;
                tsRingNext_ = (tsRingNext_ + 1) % kTsRing;
                if (tsRingPending_[cand]) resolveGpuSlot(cand);
                if (!tsRingPending_[cand]) { ringSlot = cand; break; }
            }
            if (ringSlot >= 0) ctx_->Begin(tsRing_[ringSlot].disjoint.Get());
        } else {
            ctx_->Begin(tsDisjoint_.Get());
        }
    }
    auto profMark = [&](int idx) {
        if (!prof) return;
        if (live) { if (ringSlot >= 0) ctx_->End(tsRing_[ringSlot].marks[idx].Get()); }
        else ctx_->End(tsMarks_[(size_t)idx].Get());
    };
    profMark(0);
    ctx_->ClearRenderTargetView(hdrSceneRtv_.Get(), clearHdr);
    ctx_->ClearRenderTargetView(hdrFireRtv_.Get(), clearHdr);
    ctx_->ClearDepthStencilView(dsv_.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    // b0 = FrameCB, b1 = FlameCB, b2 = per-draw DrawCB (set per body; null here), b3 = BounceCB.
    ID3D11Buffer* cbs[4] = { cb_.Get(), flameCB_.Get(), nullptr, bounceCB_.Get() };
    ctx_->VSSetConstantBuffers(0, 4, cbs);
    ctx_->PSSetConstantBuffers(0, 4, cbs);
    ID3D11SamplerState* samps[2] = { samp_.Get(), sampClamp_.Get() };
    ctx_->PSSetSamplers(0, 2, samps);
    ctx_->RSSetState(rast_.Get());
    uploadAux();
    uploadBounce();

    // ---- pass 1: fireplace environment backdrop (EnvPS) -> linear HDR scene (no depth write) ----
    // [environment] env_render.hlsl is compiled with ENV_HDR_OUTPUT / ENV_LIVE_FLAMES and
    // returns linear radiance into hdrScene; CompositePS applies exposure + ACES-like tone map
    // + gamma + vignette once for scene + fire + bloom.  Its 18 CC0 maps are bound at t6..t23
    // for this draw only and unbound immediately after (pass 3 reuses t6 for fuel, t11 for depth).
    {
        ID3D11RenderTargetView* sceneRtv = hdrSceneRtv_.Get();
        ctx_->OMSetRenderTargets(1, &sceneRtv, dsv_.Get());
        D3D11_VIEWPORT vp{ renderLogicalOffX_, renderLogicalOffY_, 1600.0f * renderLogicalScale_, 900.0f * renderLogicalScale_, 0.0f, 1.0f };
        ctx_->RSSetViewports(1, &vp);
        uploadFrame(0.0f, bgFire);
        ctx_->IASetInputLayout(nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT zero = 0;
        ID3D11Buffer* noVb = nullptr;
        ctx_->IASetVertexBuffers(0, 1, &noVb, &zero, &zero);
        ctx_->OMSetBlendState(blendOpaque_.Get(), nullptr, 0xffffffff);
        ctx_->OMSetDepthStencilState(depthOff_.Get(), 0);
        ctx_->VSSetShader(bgVS_.Get(), nullptr, 0);
        ctx_->PSSetShader(envPS_.Get(), nullptr, 0);   // [environment] was: bgPS_
        ID3D11ShaderResourceView* envSrvPtrs[18] = {};
        for (size_t k = 0; k < envSrvs_.size() && k < 18; ++k) envSrvPtrs[k] = envSrvs_[k].Get();
        ctx_->PSSetShaderResources(6, 18, envSrvPtrs);
        ctx_->Draw(3, 0);
        ID3D11ShaderResourceView* noEnvSrvs[18] = {};
        ctx_->PSSetShaderResources(6, 18, noEnvSrvs);   // unbind t6..t23: fuel/depth/bloom/composite reuse them
    }
    profMark(1);

    // ---- pass 2: instanced split logs -> linear HDR scene -----------------------
    // [splitwood] Each variant has its own real wedge geometry buffers.  A
    // small VS structured buffer remaps draw instance 0..count-1 to the original
    // body slot, so the per-body pose/thermal arrays stay unchanged.
    {
        ctx_->OMSetDepthStencilState(depthOn_.Get(), 0);
        ctx_->OMSetBlendState(blendOpaque_.Get(), nullptr, 0xffffffff);
        ctx_->IASetInputLayout(layout_.Get());
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT stride = sizeof(Vertex), off = 0;
        ctx_->VSSetShader(vs_.Get(), nullptr, 0);
        ctx_->PSSetShader(ps_.Get(), nullptr, 0);
        for (int v = 0; v < 4; ++v) {
            const SplitMeshBuffers& sm = splitMeshes_[v];
            bool any = false;
            for (int i = 0; i < nb; ++i) {
                const int mv = (int)std::lround(st.bodyXform[i].w);
                if (mv == v) { any = true; break; }
            }
            if (!any) continue;
            ID3D11Buffer* vbp = sm.vb.Get();
            ctx_->IASetVertexBuffers(0, 1, &vbp, &stride, &off);
            ctx_->IASetIndexBuffer(sm.ib.Get(), DXGI_FORMAT_R32_UINT, 0);
            for (const auto& g : sm.groups) {
                Material* m = splitMaterialFor(g.material);
                uploadFrame((float)g.kind, bgFire);
                ID3D11ShaderResourceView* srvs[6] = { m->albedo.Get(), m->normal.Get(), m->rough.Get(), m->ao.Get(), charSrv_.Get(), ashSrv_.Get() };
                ctx_->PSSetShaderResources(0, 6, srvs);
                for (int i = 0; i < nb; ++i) {
                    if ((int)std::lround(st.bodyXform[i].w) != v) continue;
                    ID3D11Buffer* dcb = drawCB_[i].Get();
                    ctx_->VSSetConstantBuffers(2, 1, &dcb);
                    ctx_->DrawIndexedInstanced(g.count, 1, g.start, 0, 0);
                }
            }
        }
        // ---- world: right-hand firewood rack boards at the Jolt static colliders ----
        if (st.rackBoxCount > 0) {
            const int nboxes = std::min(st.rackBoxCount, kFinalMaxRackBoxes);
            D3D11_MAPPED_SUBRESOURCE rm{};
            check(ctx_->Map(rackVB_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &rm), "Map(rack VB)");
            RackVertex* rv = (RackVertex*)rm.pData;
            for (int b = 0; b < nboxes; ++b) buildRackVertices(st.rackBoxes[b], rv + (size_t)b * kRackVertsPerBox);
            ctx_->Unmap(rackVB_.Get(), 0);
            Material* mat = materialFor("log_barewood");
            ID3D11ShaderResourceView* rsrvs[6] = { mat->albedo.Get(), mat->normal.Get(), mat->rough.Get(), mat->ao.Get(), charSrv_.Get(), ashSrv_.Get() };
            ctx_->PSSetShaderResources(0, 6, rsrvs);
            uploadFrame(2.0f, bgFire);
            ctx_->IASetInputLayout(rackLayout_.Get());
            UINT rstride = sizeof(RackVertex), roff = 0;
            ID3D11Buffer* rvb = rackVB_.Get();
            ctx_->IASetVertexBuffers(0, 1, &rvb, &rstride, &roff);
            ctx_->IASetIndexBuffer(nullptr, DXGI_FORMAT_R32_UINT, 0);
            ctx_->VSSetShader(rackVS_.Get(), nullptr, 0);
            ctx_->PSSetShader(rackPS_.Get(), nullptr, 0);
            ctx_->Draw((UINT)(nboxes * kRackVertsPerBox), 0);
        }
        ID3D11ShaderResourceView* nulls[6] = { nullptr, nullptr, nullptr, nullptr, nullptr, nullptr };
        ctx_->PSSetShaderResources(0, 6, nulls);
    }
    profMark(2);

    // ---- pass 3: volumetric fire raymarch -> HDR fire target ----------------------
    // No depth attachment here: FirePS reads the R32_FLOAT scene depth as an SRV and
    // clamps its rays at the log surface, which occludes fire behind the pile smoothly.
    {
        const float fx = (float)fireW_ / (float)std::max(1, renderW_);
        const float fy = (float)fireH_ / (float)std::max(1, renderH_);
        ID3D11RenderTargetView* frtv = hdrFireRtv_.Get();
        ctx_->OMSetRenderTargets(1, &frtv, nullptr);
        D3D11_VIEWPORT fvp{ renderLogicalOffX_ * fx, renderLogicalOffY_ * fy, 1600.0f * renderLogicalScale_ * fx, 900.0f * renderLogicalScale_ * fy, 0.0f, 1.0f };
        ctx_->RSSetViewports(1, &fvp);
        ctx_->IASetInputLayout(nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT zero = 0;
        ID3D11Buffer* noVb = nullptr;
        ctx_->IASetVertexBuffers(0, 1, &noVb, &zero, &zero);
        ctx_->OMSetDepthStencilState(depthOff_.Get(), 0);
        ctx_->OMSetBlendState(blendOpaque_.Get(), nullptr, 0xffffffff);
        ctx_->VSSetShader(bgVS_.Get(), nullptr, 0);
        // [legacy-fire] select the final-v13 analytic overlay or the legacy fuel FirePS;
        // [contact fire] CF_MODE=1 selects the contact-rooted ContactFirePS instead.
        ID3D11PixelShader* fireShader = (aux.legacyMap1.w > 0.5f) ? legacyFirePS_.Get() : firePS_.Get();
        if (contactFireOn) fireShader = contactFirePS_.Get();
        ctx_->PSSetShader(fireShader, nullptr, 0);
        ID3D11ShaderResourceView* fsrv[1] = { fuelSrv_.Get() };
        ctx_->PSSetShaderResources(6, 1, fsrv);
        ID3D11ShaderResourceView* dsrv[1] = { depthSrv_.Get() };
        ctx_->PSSetShaderResources(11, 1, dsrv);
        ctx_->Draw(3, 0);
        ID3D11ShaderResourceView* nullSrv[1] = { nullptr };
        ctx_->PSSetShaderResources(6, 1, nullSrv);    // null the fuel slot
        ctx_->PSSetShaderResources(11, 1, nullSrv);   // null the depth slot
    }
    profMark(3);

    // ---- pass 4: bloom chain from the fire emission --------------------------------
    //   fire(1/2) -> box down -> bloomA(1/4); H blur A->B; V blur B->A  (tight)
    //   bloomA -> box down -> bloomC(1/8);    H blur C->D; V blur D->C  (wide)
    {
        ctx_->IASetInputLayout(nullptr);
        ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        UINT zero = 0;
        ID3D11Buffer* noVb = nullptr;
        ctx_->IASetVertexBuffers(0, 1, &noVb, &zero, &zero);
        ctx_->OMSetDepthStencilState(depthOff_.Get(), 0);
        ctx_->OMSetBlendState(blendOpaque_.Get(), nullptr, 0xffffffff);
        ctx_->VSSetShader(bgVS_.Get(), nullptr, 0);
        ctx_->PSSetShader(bloomPS_.Get(), nullptr, 0);
        ID3D11ShaderResourceView* noSrv[1] = { nullptr };
        auto drawBloom = [&](ID3D11RenderTargetView* rtv, int tw, int th, ID3D11ShaderResourceView* src,
                             float mode, float dx, float dy, float thr) {
            ID3D11RenderTargetView* r = rtv;
            ctx_->OMSetRenderTargets(1, &r, nullptr);
            D3D11_VIEWPORT v{ 0.0f, 0.0f, (float)tw, (float)th, 0.0f, 1.0f };
            ctx_->RSSetViewports(1, &v);
            aux.postA = { 1.0f / (float)tw, 1.0f / (float)th, mode, 1.0f };
            aux.postB = { dx, dy, thr, 0.0f };
            uploadAux();
            ID3D11ShaderResourceView* s[1] = { src };
            ctx_->PSSetShaderResources(7, 1, s);
            ctx_->Draw(3, 0);
            ctx_->PSSetShaderResources(7, 1, noSrv);
        };
        drawBloom(bloomARtv_.Get(), bloomW_, bloomH_, hdrFireSrv_.Get(), 0.0f, 1.0f, 0.0f, tuneBloomThr);  // 1/2 -> 1/4, bright-passed
        drawBloom(bloomBRtv_.Get(), bloomW_, bloomH_, bloomASrv_.Get(), 1.0f, 1.0f, 0.0f, 0.0f);    // H blur
        drawBloom(bloomARtv_.Get(), bloomW_, bloomH_, bloomBSrv_.Get(), 1.0f, 0.0f, 1.0f, 0.0f);    // V blur -> tight
        drawBloom(bloomCRtv_.Get(), bloomWW_, bloomWH_, bloomASrv_.Get(), 0.0f, 1.0f, 0.0f, 0.0f);  // 1/4 -> 1/8
        drawBloom(bloomDRtv_.Get(), bloomWW_, bloomWH_, bloomCSrv_.Get(), 1.0f, 1.0f, 0.0f, 0.0f);  // H blur
        drawBloom(bloomCRtv_.Get(), bloomWW_, bloomWH_, bloomDSrv_.Get(), 1.0f, 0.0f, 1.0f, 0.0f);  // V blur -> wide
    }
    profMark(4);

    // ---- pass 5: composite scene + fire + bloom, export exposure/tonemap -> LDR ----
    {
        // [perf] live: tonemap straight into the swap-chain back buffer (no readback);
        // offscreen: unchanged render target rt_ whose pixels feed F12 / --capture.
        ID3D11RenderTargetView* rtvp = (live && backbufferRtv_) ? backbufferRtv_.Get() : rtv_.Get();
        ctx_->OMSetDepthStencilState(depthOff_.Get(), 0);
        ctx_->OMSetBlendState(blendOpaque_.Get(), nullptr, 0xffffffff);
        ctx_->VSSetShader(bgVS_.Get(), nullptr, 0);
        ID3D11ShaderResourceView* noSrv[4] = { nullptr, nullptr, nullptr, nullptr };
        if (hiResComposite) {
            // [hi-res] (a) emission trim: the exact 20x11 / 220-tap estimate is
            // evaluated once into a 1x1 R32_FLOAT target instead of once per
            // output pixel, then (b) the native-output composite resamples the
            // reduced internal HDR targets with hardware bilinear filtering and
            // an optional light unsharp mask (mode 2).
            ctx_->OMSetRenderTargets(1, &trimRtv_, nullptr);
            D3D11_VIEWPORT tv{ 0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f };
            ctx_->RSSetViewports(1, &tv);
            ctx_->PSSetShader(compTrimPS_.Get(), nullptr, 0);
            ID3D11ShaderResourceView* fsrv[1] = { hdrFireSrv_.Get() };
            ctx_->PSSetShaderResources(7, 1, fsrv);
            ctx_->Draw(3, 0);
            ID3D11ShaderResourceView* none = nullptr;
            ctx_->PSSetShaderResources(7, 1, &none);
            ctx_->OMSetRenderTargets(1, &rtvp, nullptr);
            D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f };
            ctx_->RSSetViewports(1, &vp);
            const bool scaledInternal = renderW_ != width_ || renderH_ != height_;
            const bool sharpen = scaledInternal && sharpenStrength_ > 0.004f;
            aux.compA = { (float)width_, (float)height_, (float)renderW_, (float)renderH_ };
            aux.compB = { scaledInternal ? (sharpen ? 2.0f : 1.0f) : 0.0f, sharpenStrength_, 0.0f, 0.0f };
            uploadAux();
            ctx_->PSSetShader(compScalePS_.Get(), nullptr, 0);
            ID3D11ShaderResourceView* csrvs[4] = { hdrSceneSrv_.Get(), hdrFireSrv_.Get(), bloomASrv_.Get(), bloomCSrv_.Get() };
            ctx_->PSSetShaderResources(7, 4, csrvs);
            ctx_->PSSetShaderResources(12, 1, trimSrv_.GetAddressOf());
            ctx_->Draw(3, 0);
            ctx_->PSSetShaderResources(7, 4, noSrv);
            ctx_->PSSetShaderResources(12, 1, &none);
        } else {
            // Original native composite: unchanged, byte-exact captures.
            ctx_->OMSetRenderTargets(1, &rtvp, nullptr);
            D3D11_VIEWPORT vp{ 0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f };
            ctx_->RSSetViewports(1, &vp);
            ctx_->PSSetShader(compPS_.Get(), nullptr, 0);
            ID3D11ShaderResourceView* csrvs[4] = { hdrSceneSrv_.Get(), hdrFireSrv_.Get(), bloomASrv_.Get(), bloomCSrv_.Get() };
            ctx_->PSSetShaderResources(7, 4, csrvs);
            ctx_->Draw(3, 0);
            ctx_->PSSetShaderResources(7, 4, noSrv);
        }
    }
    profMark(5);

    if (live) {
        // ---- [perf] live presentation: cached HUD overlay + swap-chain Present --------
        const size_t hudBytes = (size_t)width_ * (size_t)height_ * 4u;
        if (hudOverlayPixels && hudOverlayTex_ && hudOverlayPixels->size() == hudBytes)
            ctx_->UpdateSubresource(hudOverlayTex_.Get(), 0, nullptr, hudOverlayPixels->data(), (UINT)width_ * 4u, 0);
        if (hudBasePixels && hudBaseTex_ && hudBasePixels->size() == hudBytes)
            ctx_->UpdateSubresource(hudBaseTex_.Get(), 0, nullptr, hudBasePixels->data(), (UINT)width_ * 4u, 0);
        if (hudBaseSrv_ && hudOverlaySrv_ && swapChain_ && backbufferRtv_) {
            ID3D11RenderTargetView* bb = backbufferRtv_.Get();
            ctx_->OMSetRenderTargets(1, &bb, nullptr);
            D3D11_VIEWPORT hv{ 0.0f, 0.0f, (float)width_, (float)height_, 0.0f, 1.0f };
            ctx_->RSSetViewports(1, &hv);
            ctx_->IASetInputLayout(nullptr);
            ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            UINT zero = 0;
            ID3D11Buffer* noVb = nullptr;
            ctx_->IASetVertexBuffers(0, 1, &noVb, &zero, &zero);
            ctx_->OMSetDepthStencilState(depthOff_.Get(), 0);
            ctx_->OMSetBlendState(blendPremul_.Get(), nullptr, 0xffffffff);
            ctx_->VSSetShader(hudVS_.Get(), nullptr, 0);
            ctx_->PSSetShader(hudPS_.Get(), nullptr, 0);
            // Draw order == original Hud::Draw order: held-log overlay first, base above it.
            ID3D11ShaderResourceView* hs[2] = { hudOverlaySrv_.Get(), hudBaseSrv_.Get() };
            for (int layer = 0; layer < 2; ++layer) {
                ctx_->PSSetShaderResources(0, 1, &hs[layer]);
                ctx_->Draw(3, 0);
                ID3D11ShaderResourceView* ns = nullptr;
                ctx_->PSSetShaderResources(0, 1, &ns);
            }
        }
        profMark(6);
        if (prof && ringSlot >= 0) { ctx_->End(tsRing_[ringSlot].disjoint.Get()); tsRingPending_[ringSlot] = true; }
        const UINT sync = uncapped ? 0u : 1u;
        const UINT flags = (uncapped && tearingSupported) ? DXGI_PRESENT_ALLOW_TEARING : 0u;
        presentMode = sync ? 0 : (flags ? 1 : 2);
        const double tp0 = qpc_ms();
        const HRESULT phr = swapChain_ ? swapChain_->Present(sync, flags) : E_FAIL;
        lastPresentMs = qpc_ms() - tp0;
        if (FAILED(phr)) {
            static int presentWarned = 0;
            if (presentWarned++ < 3) fprintf(stderr, "[live] Present(%u, %u) failed 0x%08X\n", sync, flags, (unsigned)phr);
        }
        return;
    }

    // ---- CPU readback of the finished D3D frame (LDR, pre-HUD) ----
    ctx_->CopyResource(staging_.Get(), rt_.Get());
    profMark(6);
    if (prof) ctx_->End(tsDisjoint_.Get());
    D3D11_MAPPED_SUBRESOURCE ms{};
    check(ctx_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &ms), "Map(staging)");
    const size_t rowBytes = (size_t)width_ * 4;
    for (int y = 0; y < height_; ++y)
        memcpy(frame_.data() + (size_t)y * rowBytes, (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch, rowBytes);
    ctx_->Unmap(staging_.Get(), 0);
    if (prof) {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        if (ctx_->GetData(tsDisjoint_.Get(), &dj, sizeof(dj), 0) == S_OK && !dj.Disjoint && dj.Frequency != 0) {
            UINT64 ts[7] = {};
            bool allOk = true;
            for (int i = 0; i < 7; ++i) {
                if (ctx_->GetData(tsMarks_[(size_t)i].Get(), &ts[i], sizeof(UINT64), 0) != S_OK) { allOk = false; break; }
            }
            if (allOk) {
                const double k = 1000.0 / (double)dj.Frequency;
                auto dt = [&](int a, int b) { return ts[b] >= ts[a] ? (double)(ts[b] - ts[a]) * k : 0.0; };
                gpuMs[0] = dt(0, 1);   // env backdrop
                gpuMs[1] = dt(1, 2);   // logs + rack
                gpuMs[2] = dt(2, 3);   // fire raymarch
                gpuMs[3] = dt(3, 4);   // bloom chain
                gpuMs[4] = dt(4, 5);   // composite
                gpuMs[5] = dt(5, 6);   // copy to staging
                gpuMs[6] = dt(0, 6);   // whole GPU frame
            }
        }
    }

    // Optional deterministic diagnostics for the flame work (off unless the
    // environment variables FLAME_DEBUG (text stats file) / FLAME_DEBUG_DUMP
    // (directory for raw half-float HDR targets) are set).  Never affects pixels.
    static int dbgFrame = 0; ++dbgFrame;
    if (const char* dbg = std::getenv("FLAME_DEBUG")) {
        float mx = 0.0f; double sum = 0.0; size_t n05 = 0, n1 = 0, n2 = 0, n4 = 0, n8 = 0, n12 = 0;
        for (float v : fuelVol_) {
            mx = std::max(mx, v); sum += v;
            if (v > 0.05f) ++n05; if (v > 0.10f) ++n1; if (v > 0.20f) ++n2;
            if (v > 0.40f) ++n4; if (v > 0.80f) ++n8; if (v > 1.20f) ++n12;
        }
        if (FILE* f = std::fopen(dbg, dbgFrame == 1 ? "w" : "a")) {
            fprintf(f, "frame=%d nf=%d box=(%.3f,%.3f,%.3f)..(%.3f,%.3f,%.3f) renderMs=%.2f flux=%.2f youngBoost=%.3f fuelMax=%.3f fuelMean=%.4f frac>0.05=%.4f >0.1=%.4f >0.2=%.4f >0.4=%.4f >0.8=%.4f >1.2=%.4f\n",
                    dbgFrame, nf, boxMin.x, boxMin.y, boxMin.z, boxMax.x, boxMax.y, boxMax.z, qpc_ms() - tRender0, totalFlux, youngBoost, mx,
                    sum / (double)fuelVol_.size(), (double)n05 / fuelVol_.size(), (double)n1 / fuelVol_.size(),
                    (double)n2 / fuelVol_.size(), (double)n4 / fuelVol_.size(), (double)n8 / fuelVol_.size(), (double)n12 / fuelVol_.size());
            fclose(f);
        }
    }
    if (const char* dbgDir = std::getenv("FLAME_DEBUG_DUMP")) {
        auto dumpHdr = [&](ID3D11Texture2D* tex, int w, int h, const char* name) {
            D3D11_TEXTURE2D_DESC sd{};
            sd.Width = (UINT)w; sd.Height = (UINT)h; sd.MipLevels = 1; sd.ArraySize = 1;
            sd.Format = DXGI_FORMAT_R16G16B16A16_FLOAT; sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING; sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            ComPtr<ID3D11Texture2D> stg;
            if (FAILED(device_->CreateTexture2D(&sd, nullptr, &stg))) return;
            ctx_->CopyResource(stg.Get(), tex);
            D3D11_MAPPED_SUBRESOURCE mm{};
            if (FAILED(ctx_->Map(stg.Get(), 0, D3D11_MAP_READ, 0, &mm))) return;
            char path[1024];
            sprintf_s(path, "%s\\%s_%d.bin", dbgDir, name, dbgFrame);
            if (FILE* f = std::fopen(path, "wb")) {
                std::fwrite(&w, 4, 1, f); std::fwrite(&h, 4, 1, f);
                for (int y = 0; y < h; ++y) std::fwrite((const uint8_t*)mm.pData + (size_t)y * mm.RowPitch, 8, (size_t)w, f);
                std::fclose(f);
            }
            ctx_->Unmap(stg.Get(), 0);
        };
        dumpHdr(hdrFire_.Get(), fireW_, fireH_, "fire");
        dumpHdr(hdrScene_.Get(), renderW_, renderH_, "scene");
        char fpath[1024];
        sprintf_s(fpath, "%s\\fuel_%d.bin", dbgDir, dbgFrame);
        if (FILE* f = std::fopen(fpath, "wb")) {
            int dims[3] = { kFuelW, kFuelH, kFuelD };
            std::fwrite(dims, 4, 3, f);
            std::fwrite(fuelVol_.data(), sizeof(float), fuelVol_.size(), f);
            std::fclose(f);
        }
    }
}

// =============================================================================
// Firelight 3D-final - game shaders (true 3D JoltPhysics firewood).
//
// 3D RENDER CONTRACT: every log drawn by VSMain/PSMain is a rigid body
// of the live JoltPhysics world.  Its pose is a full 3D position + unit
// quaternion (gBodyPose, gBodyQuat); there is no planar body layout and no
// "presentation only" axis.  The rack boards are drawn by RackVS/RackPS as
// textured boxes at the exact Jolt static colliders.  LEGACY's flame /
// environment passes below are unchanged.
//
// Derived from the legacy combined renderer; historical experiment paths removed.
// the log pass and the analytic backdrop keep their geometry/material layout.
//
// Legacy-flame revision:
//   * linear HDR scene pass (logs + backdrop) -> R16G16B16A16_FLOAT;
//   * fire is NO LONGER 64 additive teardrop billboards.  The CPU host still
//     spawns its particles at the real physics contacts / hot surfaces; the
//     renderer rasterises them into a small 3D "fuel" volume (t6) and FirePS
//     raymarches that volume with animated turbulence, self-absorption and an
//     HDR blackbody-ish emission ramp.  The result is a single coherent,
//     depth-integrated fire body written to its own HDR target (depth-tested
//     against the logs so the pile still occludes fire behind it);
//   * a quarter/eighth resolution bloom chain is blurred from that fire target;
//   * CompositePS adds scene + fire + bloom and applies exposure, ACES-like
//     tone mapping, gamma and vignette into the BGRA8 target the HUD is drawn on;
//   * PSMain lights the PBR logs from every live flame particle (warm,
//     flickering, distance-attenuated) instead of one uniform per-body glow;
//   * BgPS lights the hearth wall/floor with the same particle emitters.
//
// legacy-flame revision 2:
//   * crisp density ridges + a much wider temperature field: deep orange bodies,
//     narrow golden crests, height-dependent taper -> sharper, varied tongue tips;
//   * bright-passed, much weaker bloom (only hot emission above 0.30 blooms);
//   * per-frame young-fire normalisation of the fuel field (gFireB.x);
//   * thinner depth profile of the fuel columns so fire sits inside the pile
//     silhouette instead of veiling the logs from the front.
//
// legacy-flame revision 3:
//   * phase-stable warm base body (gFireC.x density floor / gFireC.y base temperature)
//     so sparse turbulence phases keep a golden-orange body instead of thin ribbons;
//   * crest boost on the hot end of the temperature distribution (keeps p99 ~235+);
//   * finer vertical turbulence (more cells over the fire height) -> steadier
//     coverage over time; CPU fuel volume gains a bed pedestal + two flank tongues.
//
// One constant buffer (b0) carries the *live* burning::World state as GPU arrays:
//   gBodyPose[i]    = (center.x, center.y, angle, halfSegment)     physics metres/rad
//   gBodyDims[i]    = (radius, totalLength, burnProgress, baseContact)
//   gBodyThermal[i] = (heat, glow, fire, char)
//   gBodyContact[i*3+k] = (log-local x, y, z, weight)  world contact points mapped
//                         into the nominal log-local frame used by log_burn.hlsl
//   gFlamePos/Data  = the contact-rooted flame particles (roots, widths, heights,
//                     seeds, intensities, ages) from final_session.cpp.
//
// char pass: the log pass now includes the
// LOCAL variant src/log_burn_char.hlsl (a copy of an earlier local variant):
// asset assets/log_model/log_burn.hlsl, which stays untouched).  Only the log
// burn response changes; fire / bloom / composite / HUD are untouched.
// =============================================================================
#ifndef FLB_ENABLE_RELIEF
#define FLB_ENABLE_RELIEF 1
#endif
#include "log_burn_char.hlsl"

#define MAX_BODIES 16
#define CONTACTS_PER_BODY 3
#define MAX_FLAMES 64
#define FIRE_STEPS 64
#define NOMINAL_LEN 0.42
#define NOMINAL_RAD 0.075

cbuffer FrameCB : register(b0) {
    row_major float4x4 gViewProj;
    row_major float4x4 gInvViewProj;
    float4 gCamPos;      // xyz = eye, w = time
    float4 gParams;      // x = time, y = seed, z = exposure, w = emberGain
    float4 gRes;         // x = width, y = height, z = bodyCount, w = relief
    float4 gMisc;        // x = floorY, y = zBack, z = drawKind (0 bark,1 endgrain,2 barewood), w = bgFire
    float4 gBodyPose[MAX_BODIES];    // 3D: world xyz of shape origin (mid-length), w = held flag
    float4 gBodyDims[MAX_BODIES];    // butt radius (m), total length (m), burn, baseContact
    float4 gBodyThermal[MAX_BODIES]; // heat, glow, fire, species
    float4 gBodyContact[MAX_BODIES * CONTACTS_PER_BODY]; // raw render-mesh-local xyz + weight
    float4 gBodyQuat[MAX_BODIES];    // 3D: quaternion xyzw, physics body frame -> world
    float4 gBodyXform[MAX_BODIES];   // 3D: x=tipRadius/buttRadius, y=hearth flag, z,w reserved
    // [gameplay] per-log combustion state from the burn session
    // (FinalFrameCB::bodyFuel / bodyFuelInfo, inserted before the flame arrays).
    //   gBodyFuel[i]     = (burn 0..1, age s, fireStrength 0..1, emberHeat 0..1)
    //       burn is the CORE per-log progress (per-log burnClock), never burnTime/600.
    //       emberHeat is the residual heat of a CONSUMED (terminal ash) log: it decays
    //       as exp(-t/180) after the last log burns out; 0 for an active member.
    //       fireStrength == gBodyThermal[i].z (fast flame signal, 0 for ash).
    //   gBodyFuelInfo[i] = (burnClock s, bornAt clock, ashAge s, flags)
    //       flags: bit0 active burning member, bit1 consumed (terminal ash),
    //              bit2 everIgnited, bit3 in hearth fuel zone, bit4 held.
    float4 gBodyFuel[MAX_BODIES];
    float4 gBodyFuelInfo[MAX_BODIES];
    float4 gFlamePos[MAX_FLAMES];    // xyz = base (world metres), w = half width
    float4 gFlameData[MAX_FLAMES];   // x = height, y = seed, z = intensity, w = age 0..1
    // [char] per-contact heat from the Jolt contact cache (FinalFrameCB::
    // bodyContactHeat, float4 #300..347 -- layout-pinned after the 64-slot flame
    // arrays that precede it in this cbuffer).  x = hot 0..1, y = kind
    // (0 burning wood-wood, 1 ember bed / floor / ash partner, 2 cold), z = raw
    // thermal weight, w = partner body id.  Same slot k as gBodyContact[bid*3+k].
    float4 gBodyContactHeat[MAX_BODIES * CONTACTS_PER_BODY];
};

// Auxiliary constants of the legacy flame passes (renderer-owned, b1).
cbuffer FlameCB : register(b1) {
    float4 gFireBoxMin;   // xyz = world-space min of the fuel volume
    float4 gFireBoxMax;   // xyz = world-space max of the fuel volume
    float4 gFireA;        // x = time, y = emission gain, z = raymarch steps, w = young-fire emission boost
    float4 gFireB;        // x = (reserved), y = bloom tight weight, z = bloom wide weight, w = absorption sigma
    float4 gPostA;        // x = 1/targetW, y = 1/targetH, z = mode (0 down, 1 blur), w = gain
    float4 gPostB;        // xy = blur direction (bloom) / zw = 1/fireW, 1/fireH (FirePS)
    float4 gLightPos[8];  // xyz = fire light position (metres), w = 0 (reserved)
    float4 gLightCol[8];  // rgb = particle-aggregated warm flux (already flickered), w = 0
    float4 gFireC;        // round 3: x = base density floor, y = base temperature, z = distance to particle cloud (m), w = reserved
    // [legacy-fire] final-v13 fire bridge (see legacy_fire.hlsl):
    float4 gLegacyMap0;   // xyz = offset in legacy world units, w = legacy units per LEGACY metre
    float4 gLegacyMap1;   // x = fireSample gain, y = extinction scale, z = fixed composite trim, w = mode (0 current FirePS, 1 legacy deepFolds, 2 legacy non-deepFolds)
    // [contact fire] contact-rooted flame tongues (see contact_fire.hlsl):
    float4 gRootPos[36];    // xyz = contact root (world m), w = half-width W (m)
float4 gRootData[36];   // x = height H (m), y = phase, z = intensity 0..1, w = 1/max(H,0.01) [perf; GPU copy only]
    float4 gRootShape[36];  // x = leanX, y = leanZ, z = speed, w = sway amplitude
    float4 gRootParams;     // x = active root count, yzw reserved
    // [fire] procedural smoke plume (see contact_fire.hlsl gSmoke):
    float4 gSmoke;          // x = plume base Y (top of flame support), y = plume top Y, z = smoke extinction scale (0 = off), w = 1 when the contact shader writes smoke coverage in alpha
    // [hi-res adaptive rendering] scale-composite constants (FinalRenderer::renderInternal):
    float4 gCompA;          // xy = native output size (composite viewport), zw = internal 3D target size
    float4 gCompB;          // x = upscale mode (0 passthrough at native size, 1 bilinear, 2 bilinear + light sharpen), y = sharpen strength
};
#include "legacy_fire.hlsl"
#include "contact_fire.hlsl"

Texture2D<float4> gAlbedo : register(t0);   // sRGB-encoded base colour
Texture2D<float4> gNormal : register(t1);   // DirectX tangent-space normal map
Texture2D<float4> gRough  : register(t2);   // roughness in .r
Texture2D<float4> gAO     : register(t3);   // AO in .r (white if absent)
Texture2D<float4> gChar   : register(t4);   // charred_wood diffuse (char palette)
Texture2D<float4> gAsh    : register(t5);   // burned_ground_01 diffuse (ash palette)
Texture3D<float>  gFuelVol : register(t6);  // per-frame fire fuel field (contact-rooted particles)
Texture2D<float4> gPost0  : register(t7);   // bloom source / composite: scene HDR
Texture2D<float4> gPost1  : register(t8);   // composite: fire HDR
Texture2D<float4> gPost2  : register(t9);   // composite: tight bloom
Texture2D<float4> gPost3  : register(t10);  // composite: wide bloom
Texture2D<float>  gSceneDepth : register(t11); // scene depth (R32_FLOAT), read by FirePS
Texture2D<float>  gPost4 : register(t12);      // [hi-res] 1x1 composite emission trim (R32_FLOAT), only read by CompositeScalePS
// [splitwood] VS-only per-draw body slot (one tiny immutable CB per body).
cbuffer DrawCB : register(b2) {
    uint gDrawBody;
};
SamplerState gSamp : register(s0);
SamplerState gSampClamp : register(s1);

// [lighting] Contact-rooted fire bounce lights (b3).  Filled each frame by
// FinalRenderer::renderInternal from the live Jolt contact roots (point clusters
// on the tongue curve) and the hot top surfaces of burning logs (short lines).
#define FB_MAX_LIGHTS 16
cbuffer BounceCB : register(b3) {
    float4 gBLPos[FB_MAX_LIGHTS];   // xyz = emitter (point, or segment centre), w = core radius (m)
    float4 gBLCol[FB_MAX_LIGHTS];   // rgb = flickered warm flux * colour, w reserved
    float4 gBLAxis[FB_MAX_LIGHTS];  // xyz = half-vector of a short line light (0 for points)
    float4 gBLParams;               // x = light count (EnvPS), y = light count (logs pass), z = diffuse gain, w = specular gain
    float4 gBLParams2;              // x = sheen gain, y = warm bounce gain, z = ember rim gain, w = legacy particle-light gain
};

// -----------------------------------------------------------------------------
// Per-body transform helpers (identical logic in every group / pass)
// -----------------------------------------------------------------------------
float3 rotateZ(float3 v, float a) {
    float c = cos(a), s = sin(a);
    return float3(c * v.x - s * v.y, s * v.x + c * v.y, v.z);
}

float3 rotateX(float3 v, float a) {
    float c = cos(a), s = sin(a);
    return float3(v.x, c * v.y - s * v.z, s * v.y + c * v.z);
}

float3 rotateY(float3 v, float a) {
    float c = cos(a), s = sin(a);
    return float3(c * v.x + s * v.z, v.y, -s * v.x + c * v.z);
}

// -----------------------------------------------------------------------------
// 3D: 3D rigid-body transforms.
//   rotation by unit quaternion q=(x,y,z,w), body frame -> world frame:
//     v' = v + 2*w*cross(q.xyz,v) + 2*cross(q.xyz, cross(q.xyz,v))
//   The render mesh long axis is +X (raw -0.22..+0.242, centre +0.011, mean
//   radius ~0.080); the physics body long axis is +Y (butt at -Y, tip at +Y).
//   The proper rotation Rz(+90 deg) maps mesh -> body: (mx,my,mz)->(-my,mx,mz).
// -----------------------------------------------------------------------------
#define MESH_CENTRE_X 0.011
#define MESH_HALF_LEN 0.231
#define MESH_SCALE_R  0.080

// [splitwood] nominal asset dimensions from splitwood_manifest.json.
// Variant ids: 0 quarter oak, 1 quarter ash, 2 half birch, 3 kindling birch.
float splitMeshLength(uint m) {
    if (m == 0u) return 0.40;
    if (m == 1u) return 0.36;
    if (m == 2u) return 0.42;
    return 0.30;
}
float splitMeshR0(uint m) {
    if (m == 0u) return 0.118;
    if (m == 1u) return 0.132;
    if (m == 2u) return 0.108;
    return 0.128;
}
uint splitMeshId(uint bid) {
    return (uint)clamp(floor(gBodyXform[bid].w + 0.5), 0.0, 3.0);
}
void splitMeshScale(uint bid, out float kx, out float kr) {
    float4 dims = gBodyDims[bid];
    uint m = splitMeshId(bid);
    kx = dims.y / splitMeshLength(m);
    kr = dims.x / splitMeshR0(m);
}

float3 rotateQuat(float3 v, float4 q) {
    float3 t = 2.0 * cross(q.xyz, v);
    return v + q.w * t + cross(q.xyz, t);
}

float3 bodyAxis(uint i) { return rotateQuat(float3(0.0, 1.0, 0.0), gBodyQuat[i]); }

// normal in the raw render-mesh frame -> unit world normal
float3 meshNormalToWorld(uint i, float3 nm) {
    float kx, kr;
    splitMeshScale(i, kx, kr);
    // inverse-transpose for sp=(x*kx,y*kr,z*kr), body=(-sp.y,sp.x,sp.z)
    float3 ns = float3(-nm.y / kr, nm.x / kx, nm.z / kr);
    return normalize(rotateQuat(ns, gBodyQuat[i]));
}

// -----------------------------------------------------------------------------
// Log pass: instanced log.obj
// -----------------------------------------------------------------------------
struct VSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv  : TEXCOORD0;
    float3 tan : TANGENT;
    float3 bit : BINORMAL;
    // [visual] split-mesh axial chunk id baked into the chunked vertex
    // buffer by FinalRenderer::init (one duplicated vertex per chunk it belongs to).
    uint chunk : TEXCOORD1;
};

struct VSOut {
    float4 pos : SV_Position;
    float3 wp  : TEXCOORD0;    // world-space position
    float3 lp  : TEXCOORD1;    // nominal log-local position (what log_burn.hlsl wants)
    float3 nl  : TEXCOORD2;    // nominal log-local normal
    float3 tl  : TEXCOORD3;    // nominal log-local tangent
    float3 bl  : TEXCOORD4;    // nominal log-local bitangent
    float2 uv  : TEXCOORD5;
    nointerpolation uint bid : TEXCOORD6;
    nointerpolation uint chunk : TEXCOORD7;      // [visual] 0..V7_CHUNKS-1
};

// =============================================================================
// [burn geometry] Burn deformation shared with the Jolt collider.
//
// gBodyDims[bid].x/.y are the EFFECTIVE radius / length that 3D::World
// built the current convex hull with:
//     World::burnDeformFor(t) -> LogPose::axialScale,radialScale
//     -> GameSession::BuildRenderState -> bodyDims.x = buttRadius*radialScale,
//        bodyDims.y = 2*halfLength*axialScale
// splitMeshScale() below applies them, so VSMain draws the exact body-local
// affine map the collider uses:
//     raw mesh (x,y,z) -> (x*kx, y*kr, z*kr) -> body (-y*kr, x*kx, z*kr)
//     world = pose.position + rotateQuat(body, gBodyQuat[bid])
// with kx = bodyDims.y / splitMeshLength(m), kr = bodyDims.x / splitMeshR0(m).
// There is no hidden drop and no independent visual shrink.
//
// The earlier [visual] presentation-only morph (shrink .12...72, detach
// 12 chunks to a ground heap at .25...67) was removed: it had no collider, so
// thrown logs rested on invisible full-size hulls.  Now the mesh and the Jolt
// hull shrink together about the same body-local origin; the body pose is the
// physical pose and gravity settles it.  Crumble is material/normal detail
// (cinder skin + ember fissures in PSMain below), never geometry outside the
// hull: every vertex stays inside the collider envelope.
// =============================================================================
#define V7_CHUNKS 12

uint v7HashU(uint x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}
float v7R(uint key, uint salt) {
    uint x = v7HashU(key ^ (salt * 0x9E3779B9u) ^ (salt << 13));
    return float(x & 0x00ffffffu) * (1.0 / 16777216.0);
}

VSOut VSMain(VSIn v, uint iid : SV_InstanceID) {
    VSOut o;
    uint bid = gDrawBody;
    float4 pose = gBodyPose[bid];
    // Effective dimensions of the live Jolt hull.  Unburned logs have scale
    // 1.0, so the cold path is byte-identical to earlier revisions.
    float kx, kr;
    splitMeshScale(bid, kx, kr);
    float3 sp = float3(v.pos.x * kx, v.pos.y * kr, v.pos.z * kr);
    float3 bl = float3(-sp.y, sp.x, sp.z);
    float3 wp = pose.xyz + rotateQuat(bl, gBodyQuat[bid]);
    o.pos = mul(float4(wp, 1.0), gViewProj);
    o.wp = wp;
    o.lp = v.pos;
    o.nl = v.nrm;
    o.tl = v.tan;
    o.bl = v.bit;
    o.uv = v.uv;
    o.bid = bid;
    o.chunk = min(v.chunk, (uint)(V7_CHUNKS - 1));
    return o;
}

float3 flSrgbToLinear(float3 c) {
    return lerp(c / 12.92, pow((c + 0.055) / 1.055, 2.4), step(0.04045, c));
}

// GGX specular + Lambert diffuse, same constants as the standalone legacy-render prototype.
float3 flShadeLight(float3 N, float3 V, float3 L, float3 lc, float inten, float3 alb, float rough) {
    float3 Hh = normalize(L + V);
    float ndl = saturate(dot(N, L));
    float ndv = max(saturate(dot(N, V)), 1.0e-4);
    float ndh = saturate(dot(N, Hh));
    float vdh = saturate(dot(V, Hh));
    float a = max(rough * rough, 0.03);
    float a2 = a * a;
    float den = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / (FLB_PI * den * den + 1.0e-7);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float Gv = ndv / (ndv * (1.0 - k) + k);
    float Gl = ndl / (ndl * (1.0 - k) + k);
    float F = 0.04 + 0.96 * pow(1.0 - vdh, 5.0);
    float spec = min(D * F * Gl * Gv / max(4.0 * ndv, 1.0e-4), 40.0);
    float3 direct = alb * (ndl * (1.0 / FLB_PI) * 2.2) + spec * ((ndl > 0.0) ? 0.24 : 0.0);
    return direct * lc * inten;
}

// =============================================================================
// [lighting] RTX-like fire bounce: GGX specular + warm diffuse from the
// contact-rooted lights, a tighter wet-soot / char-glaze lobe, a soft warm
// hemisphere bounce that reaches vaults and undersides, and a back-lit ember rim.
// Bounded raster approximation (no ray tracing): every term is a closed-form
// response to the CPU-sampled emitters, so the fire lights stay visible in the
// brick/ash/hearth and on the logs without touching exposure or tone mapping.
// =============================================================================
// sheen: 0 = dry matte surface, 1 = wet/tarry soot or glassy char window.
// Performance note: the wet/sheen lobe is NOT a second GGX evaluation.  The effective
// roughness is blended toward 0.36 by sheen*gain and one GGX lobe per light is evaluated
// (SFM/NDF terms hoisted where possible), so the whole loop stays cheap on a 3060.
void fbBounceShade(float3 N, float3 V, float3 P, float3 alb, float rough, float ao, float sheen, int maxLights,
                   out float3 diffOut, out float3 specOut, out float3 bounceOut, out float3 rimOut) {
    diffOut = float3(0.0, 0.0, 0.0);
    specOut = float3(0.0, 0.0, 0.0);
    bounceOut = float3(0.0, 0.0, 0.0);
    rimOut = float3(0.0, 0.0, 0.0);
    int n = min((int)gBLParams.x, maxLights);
    if (n <= 0) return;
    float3 eDiff = 0.0, eSpec = 0.0, eRim = 0.0, eBounce = 0.0;
    float ndv = max(saturate(dot(N, V)), 1.0e-4);
    float wSheen = saturate(sheen * gBLParams2.x);
    // [round64-tune / r2] sheen lobe broadened/tamed: target roughness 0.52 (was 0.36) so damp soot
    // reads as a soft sheen instead of glazed ceramic; the caller may also raise the base roughness.
    float rEff = lerp(max(rough, 0.30), 0.52, wSheen);
    float a = max(rEff * rEff, 0.02);
    float a2 = a * a;
    float k = (rEff + 1.0) * (rEff + 1.0) / 8.0;
    float Gv = ndv / (ndv * (1.0 - k) + k);
    float f0 = lerp(0.040, 0.045, wSheen);
    float omV = 1.0 - ndv;
    float graze = omV * sqrt(max(omV, 0.0));
    [loop] for (int i = 0; i < FB_MAX_LIGHTS; ++i) {
        if (i >= n) break;
        float4 lp = gBLPos[i];
        float4 lc = gBLCol[i];
        float3 ax = gBLAxis[i].xyz;
        float a2l = dot(ax, ax);
        // closest point on a short line light (points have ax = 0 -> t = 0)
        float t = (a2l > 1.0e-8) ? clamp(dot(lp.xyz - P, ax) / a2l, -1.0, 1.0) : 0.0;
        float3 dl = lp.xyz + ax * t - P;
        float r2 = dot(dl, dl);
        float soft = max(lp.w, 0.004);
        float d2s = r2 + soft * soft;                 // inverse-square with a small luminous core radius
        float invr = rsqrt(max(r2, 1.0e-8));
        float3 L = dl * invr;
        float3 E = lc.rgb / d2s;
        float ndl = saturate(dot(N, L));
        eDiff += E * ndl;
        if (ndl > 0.0) {
            float3 Hh = L + V;
            float ih = rsqrt(max(dot(Hh, Hh), 1.0e-8));
            float ndh = saturate(dot(N, Hh) * ih);
            float vdh = saturate(dot(V, Hh) * ih);
            float den = ndh * ndh * (a2 - 1.0) + 1.0;
            float D = a2 / (FLB_PI * den * den + 1.0e-7);
            float Gl = ndl / (ndl * (1.0 - k) + k);
            float om = 1.0 - vdh;
            float om2 = om * om;
            float F = f0 + (1.0 - f0) * om2 * om2 * om;
            // lc.w = per-light specular weight (1 for root clusters, FB_TOP_SPEC for top short lines)
            eSpec += E * lc.w * min(D * F * Gv * Gl / (4.0 * ndv), 80.0);
        }
        // back-lit transmission through the silhouette (flame behind the surface)
        float back = saturate(dot(-L, V));
        eRim += E * back * back * (0.35 + 0.65 * saturate(1.0 - abs(dot(N, L)))) * graze;
        // broad soft warm bounce field (hearth/embers -> vault / undersides); no 1/r^2 spike
        eBounce += lc.rgb / (r2 + 0.16);
    }
    float down = saturate(0.5 - 0.5 * N.y);
    float up = saturate(0.5 + 0.5 * N.y);
    diffOut = alb * eDiff * gBLParams.z;
    specOut = eSpec * gBLParams.w;
    bounceOut = alb * eBounce * (gBLParams2.y * (0.28 + 0.72 * down + 0.22 * up) * ao);
    rimOut = eRim * gBLParams2.z * lerp(alb * 4.0 + 0.02, float3(1.0, 0.34, 0.09), 0.55);
}

// -----------------------------------------------------------------------------
// 3D: right-hand firewood rack boards (RackVS / RackPS).
// Plain world-space boxes at the exact Jolt static colliders 1010..1014:
// POSITION + NORMAL + TEXCOORD0 + COLOR(tint).  Lit by the same neutral
// key/fill rig as the logs plus the live fire lights, into the linear HDR
// scene target (so CompositePS tonemaps them together with logs + fire).
// -----------------------------------------------------------------------------
struct RackVSIn {
    float3 pos : POSITION;
    float3 nrm : NORMAL;
    float2 uv  : TEXCOORD0;
    float4 tint : COLOR0;
    float4 attr : TEXCOORD1;     // [facade] x=edge wear, y=grain mode, z=board random, w=AO
};
struct RackVSOut {
    float4 pos : SV_Position;
    float3 wp  : TEXCOORD0;
    float3 nrm : TEXCOORD1;
    float2 uv  : TEXCOORD2;
    float4 tint : TEXCOORD3;
    float4 attr : TEXCOORD4;
};
RackVSOut RackVS(RackVSIn v) {
    RackVSOut o;
    o.wp = v.pos;
    o.pos = mul(float4(v.pos, 1.0), gViewProj);
    o.nrm = v.nrm;
    o.uv = v.uv;
    o.tint = v.tint;
    o.attr = v.attr;
    return o;
}
// -----------------------------------------------------------------------------
// [facade] Joinery-aware timber shader for the firewood rack.
// Each board is a chamfered solid (see buildRackVertices in final_renderer.cpp):
//   attr.x = 1 on chamfer strips / corner triangles (worn arrises, lighter, glossier)
//   attr.y = grain mode 0..3 (long X, long Y, end grain, long Z)
//   attr.z = per-board random;  tint.rgb = aged walnut/oak tone;  tint.a = kind
// The barewood maps supply the real grain; a procedural pass adds streaks,
// pores, end-grain rings on the pegs, finish variation and contact occlusion.
// -----------------------------------------------------------------------------
float4 RackPS(RackVSOut i) : SV_Target {
    float3 N = normalize(i.nrm);
    float3 P = i.wp;
    float kind = i.tint.a;
    float edge = saturate(i.attr.x);
    int gmode = (int)(i.attr.y + 0.5);
    float seed = i.attr.z;
    float2 uv = i.uv;

    // ---- wood albedo: dark oiled walnut / aged oak from the barewood grain maps ----
    float3 raw = flSrgbToLinear(gAlbedo.Sample(gSamp, uv).rgb);
    // pull some of the fresh-wood chroma out so the timber reads smoke-brown, not orange
    float rawL = dot(raw, float3(0.2126, 0.7152, 0.0722));
    raw = lerp(raw, float3(rawL, rawL, rawL), 0.30);
    float3 alb = pow(max(raw, 0.0), 1.18) * i.tint.rgb * 1.30;
    // long weathering streaks following the fibre direction, plus broad patina blotches
    float streaks = flbFbm3(float3(uv.x * 26.0, uv.y * 1.6, seed * 7.0) + 3.1, 911u, 3);
    float blotch  = flbFbm3(P * 8.5 + seed * 5.0, 913u, 3);
    float pores   = flbFbm3(float3(uv.x * 190.0, uv.y * 16.0, seed * 11.0) + 2.7, 917u, 2);
    alb *= 0.62 + 0.74 * streaks;
    alb *= 0.66 + 0.62 * blotch;
    alb *= 0.78 + 0.40 * pores;
    // [wood niche] slow weathered flow lines and fine drying checks
    // following the fibres: the thick shelf boards read as old rough-sawn oak,
    // not a flat oiled board.  Deterministic hash noise only.
    float fibre = flbFbm3(float3(uv.x * 58.0, uv.y * 2.4, seed * 13.0) + 1.7, 929u, 3);
    alb *= 0.86 + 0.28 * fibre;
    // end grain: concentric growth rings (pegs and the ends of boards)
    if (gmode == 2) {
        float rr = length((uv - float2(0.5, 0.5)) * float2(1.0, 0.92));
        float warp = flbFbm3(P * 140.0 + seed * 3.0, 919u, 2);
        float rings = 0.5 + 0.5 * sin(rr * 760.0 + 6.0 * warp + seed * 31.0);
        rings = smoothstep(0.20, 0.90, rings);
        alb *= 0.70 + 0.52 * rings;
        alb *= 1.06 + 0.20 * seed;
    }
    // worn, handled arrises: finish rubbed back lighter, and slightly oilier
    alb = lerp(alb, alb * 1.26 + float3(0.009, 0.006, 0.003), edge * 0.55);

    // ---- micro relief + roughness --------------------------------------------------
    float3 nm = gNormal.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    nm.xy *= 1.55;
    float3 B;
    if (gmode == 1)      B = float3(0.0, 1.0, 0.0);
    else if (gmode == 3) B = float3(0.0, 0.0, 1.0);
    else if (gmode == 2) {
        B = (abs(N.y) > 0.6) ? float3(0.0, 0.0, 1.0) : float3(0.0, 1.0, 0.0);
    } else               B = float3(1.0, 0.0, 0.0);          // long X
    B = B - N * dot(B, N);
    float bl = length(B);
    B = (bl > 1.0e-4) ? B / bl : normalize(cross(N, float3(0.31, 0.77, 0.55)));
    float3 T = normalize(cross(B, N));
    float3 Nw = normalize(N * max(nm.z, 0.15) + T * nm.x + B * nm.y);
    float roughMap = gRough.Sample(gSamp, uv).r;
    // weathered matte shelf timber (softer, drier) with slightly smoother worn arrises
    float rough = saturate(0.54 + 0.36 * roughMap + 0.08 * blotch - 0.10 * edge);
    float sheen = 0.12 + 0.18 * edge;                        // dry rough-sawn finish, not lacquer

    // ---- [wood niche] analytic recess occlusion -----------------------------
    // The rack is no longer a cabinet: all timber boards are thick shelves built
    // into the arched wall niche (env_render.hlsl: opening x 0.630..1.590,
    // y 0..0.580, back wall z -0.520, facade plane z +0.035).  Shelf slabs span
    // x 0.710..1.510, z -0.520..-0.020; tops 0.190 / 0.3355 / 0.4805.  Depth 0
    // = against the back brick, 1 = the facade plane at the mouth of the recess.
    float nicheDepth = saturate((P.z + 0.520) / 0.555);
    float ao = i.attr.w;
    float topF = saturate(N.y);
    float frontF = saturate(N.z);
    float underF = saturate(-N.y);
    float backF = saturate(-N.z);
    // near the back brickwork the timber is trapped in the corner
    ao *= 1.0 - 0.38 * (1.0 - smoothstep(-0.50, -0.08, P.z)) * saturate(0.55 + 0.45 * N.z);
    // shelf ends sit 11 cm short of the jamb; that corner is sheltered as well
    ao *= lerp(0.74, 1.0, smoothstep(0.0, 0.085, min(P.x - 0.71, 1.51 - P.x)));
    // undersides face the dark floor: almost no skylight reaches them
    ao *= lerp(1.0, 0.46 + 0.22 * nicheDepth, underF);
    // exposed board tops in a narrow shelf gap: the shelf above/arch blocks
    // most of the sky toward the back, the front lip catches the room light
    ao *= lerp(1.0, 0.68 + 0.32 * smoothstep(0.20, 0.96, nicheDepth), topF);
    // rear faces and the narrow joints between boards sit in contact shadow
    ao *= 1.0 - 0.34 * backF;
    // deeper boards are grimy, front arrises are handled by edge wear above
    ao = saturate(ao);
    alb *= lerp(0.78, 1.0, ao);

    // ---- lighting: dim room fill reaching a recessed niche + live fire -------------
    float3 V = normalize(gCamPos.xyz - P);
    float firePresence = saturate(gMisc.w * 0.9);
    float3 skyAmb = float3(0.30, 0.35, 0.45) * 0.26;
    float3 gndAmb = float3(0.26, 0.18, 0.12) * 0.22;
    float3 hemi = lerp(gndAmb, skyAmb, saturate(0.5 + 0.5 * Nw.y));
    // how much of the exterior room rig actually reaches this point: the facade
    // and the mantel overhang block the key from the deep half of the recess
    float mouth = smoothstep(0.30, 0.96, nicheDepth);
    float keyVis  = 0.15 + 0.55 * mouth;
    float fillVis = 0.34 + 0.42 * mouth;
    float ambVis  = 0.62 + 0.55 * mouth;
    float3 col = alb * hemi * ao * ambVis * lerp(1.0, 0.86, firePresence);
    // warm ground bounce from the flagstones / hearth reaching the lower shelf
    col += alb * gndAmb * 0.26 * ao * lerp(1.0, 0.55, firePresence);
    // room key from upper-left-front, heavily attenuated by the recess and
    // weakened further once the fire is the dominant light in the room
    col += flShadeLight(Nw, V, normalize(float3(-0.42, 0.78, 0.55)), float3(1.0, 0.88, 0.74),
                        1.80 * keyVis * lerp(1.0, 0.62, firePresence), alb, rough);
    // cool room fill sliding in through the opening
    col += flShadeLight(Nw, V, normalize(float3(0.70, 0.15, 0.55)), float3(0.50, 0.62, 0.90),
                        0.24 * fillVis * lerp(1.0, 0.66, firePresence), alb, rough);
    // low warm bounce from the hearth masonry: lifts undersides just enough to
    // read the carved corbel shadows and the edges of each board
    col += flShadeLight(Nw, V, normalize(float3(-0.55, -0.20, 0.81)), float3(1.0, 0.60, 0.34),
                        0.20 * (0.35 + 0.65 * mouth) * lerp(1.0, 0.70, firePresence), alb, rough);

    // live fire lights (hearth): the open mouth of the niche lets warm light in
    float3 fireDiff = float3(0.0, 0.0, 0.0);
    [loop] for (int f = 0; f < 8; f++) {
        float3 dl = gLightPos[f].xyz - P;
        float d2 = dot(dl, dl);
        float3 L = dl * rsqrt(max(d2, 1.0e-5));
        // firebox jamb at x ~0.47: light from the left is blocked for deep shelf
        // points unless it enters through the arch mouth, so attenuate grazing
        // rays toward the back of the recess a little
        float enter = lerp(0.55, 1.0, mouth);
        float wrap = saturate(dot(Nw, L) * 0.70 + 0.30);
        float ndh = saturate(dot(Nw, normalize(L + V)));
        float spec = pow(ndh, 28.0) * (0.25 + 0.75 * edge) * 0.35;
        fireDiff += gLightCol[f].rgb * ((wrap * wrap + spec) * enter / (d2 + 0.045));
    }
    col += alb * fireDiff * 0.0250 * ao;
    // [lighting] live contact-rooted bounce lights warm the bevels when burning
    {
        float3 fbd, fbs, fbb, fbr;
        fbBounceShade(Nw, V, P, alb, min(rough + 0.05, 0.995), ao, sheen * 0.5, FB_MAX_LIGHTS, fbd, fbs, fbb, fbr);
        col += (fbd + fbs + fbb + fbr) * 0.70 * saturate(0.35 + ao);
    }
    return float4(max(col, 0.0), 1.0);
}

float4 PSMain(VSOut i) : SV_Target {
    uint bid = i.bid;
    float4 pose = gBodyPose[bid];
    float4 dims = gBodyDims[bid];
    float4 therm = gBodyThermal[bid];
    float4 xf = gBodyXform[bid];
    // [gameplay] CORE per-log combustion channels: fuel.x = per-log burn,
    // fuel.z = fireStrength (== therm.z), fuel.w = residual ember heat of a
    // CONSUMED log; fuelFlags bit1 = terminal ash.  Ember emission follows heat:
    // active logs keep the earlier contact-heat/glow coupling, while consumed logs
    // cool with fuel.w instead of glowing from burn == 1 alone.
    float4 fuel = gBodyFuel[bid];
    uint fuelFlags = (uint)max(round(gBodyFuelInfo[bid].w), 0.0);
    bool fuelAsh = (fuelFlags & 2u) != 0u;
    float heldK = saturate(pose.w);

    // --- model-space tangent frame + PBR maps ------------------------------------
    float3 N = normalize(i.nl);
    float3 T = normalize(i.tl - N * dot(i.tl, N));
    float3 Bt = i.bl - N * dot(i.bl, N);
    float3 B = normalize(Bt - T * dot(Bt, T));
    float3 albedo = flSrgbToLinear(gAlbedo.Sample(gSamp, i.uv).rgb);
    // [polish] duller, slightly warm-brown cut ends (kind 1 = end-grain material
    // group): the fresh cream discs no longer glow like clean coins against the dark
    // stained rack.  Burned ends still go through the same char/ash path below.
    if ((int)(gMisc.z + 0.5) == 1) albedo *= float3(0.800, 0.755, 0.685);
    // [facade] Rack-stored split logs are seasoned firewood, not freshly planed
    // pale boards: pull the cream barewood toward aged grey-brown timber (only for
    // unignited rack spares, so hearth logs / burning logs / ash keep their response).
    if (gBodyXform[bid].y < 0.5 && ((fuelFlags & 3u) == 0u)) {
        float3 grey = float3(dot(albedo, float3(0.30, 0.52, 0.18)), dot(albedo, float3(0.27, 0.55, 0.18)), dot(albedo, float3(0.24, 0.50, 0.26)));
        albedo = lerp(albedo * float3(0.42, 0.36, 0.28), grey * float3(0.48, 0.44, 0.38), 0.62);
        // a little vertical grime gradient: stored ends and shadowed undersides darker
        albedo *= 0.86 + 0.14 * saturate(i.uv.y * 1.3 + 0.35);
    }
    float3 nm = gNormal.Sample(gSamp, i.uv).xyz * 2.0 - 1.0;
    float roughBase = gRough.Sample(gSamp, i.uv).r;
    float ao = gAO.Sample(gSamp, i.uv).r;
    float3 Nb = normalize(N * nm.z + T * nm.x + B * nm.y);

    // --- texture-driven char / ash palette in nominal log-local UVs ---------------
    uint seed = (uint)max(gParams.y, 0.0);
    float th = atan2(i.lp.z, i.lp.y);
    float2 uvChar = float2(i.lp.x * 2.2 + 0.13, th / (2.0 * FLB_PI) * 1.4 + 0.37 + i.lp.x * 0.8);
    float3 charCol = flSrgbToLinear(gChar.Sample(gSamp, uvChar).rgb) * 1.60;
    charCol *= 0.78 + 0.5 * flbFbm3(i.lp * float3(42.0, 186.0, 186.0) + 3.7, seed + 59u, 4);
    float2 uvAsh = float2(i.lp.x * 2.4 + 0.21, th / (2.0 * FLB_PI) * 1.1 + 0.31);
    float3 ashT = flSrgbToLinear(gAsh.Sample(gSamp, uvAsh).rgb);
    float ashL = dot(ashT, float3(0.2126, 0.7152, 0.0722));
    // char: compress the palette contrast and pull the tint toward neutral /
    // slightly cool so late-burn ash reads grey-white under the warm fire light.
    // round2: compress further (0.34 luminance / 0.24 chroma / 0.06 mottle) -- the
    // "sandstone" fine grain was coming from the busy 2K palette, not from the plates.
    float ashLc = 0.112 + 0.34 * (ashL - 0.112);
    float3 ashCol = (ashLc + (ashT - ashL) * 0.24) * 2.30 + 0.012;
    ashCol *= float3(0.93, 0.95, 0.99);
    ashCol *= 0.97 + 0.06 * (flbFbm3(i.lp * float3(120.0, 132.0, 120.0) + 6.1, seed + 43u, 4) - 0.5);

    // --- distributed contact heat field (char) -------------------------------
    // gBodyContact[bid*3+k] holds the contact point projected onto the camera-facing
    // side of the nominal cylinder (log-local metres) plus the contact weight.
    // Instead of an isotropic 3D Gaussian "blob", the heat kernel now lives on the
    // bark surface: it creeps along the grain (log axis, sigma ~78 mm) and wraps
    // around the circumference from the contact's angle (sigma ~52 mm arc).  This
    // produces elongated, connected scorch bands rooted at the real physics
    // contacts rather than isolated circular patches.
    // [splitwood] Heat contacts are real split-mesh-local points (built
    // by GameSession::BuildContacts).  Evaluate an anisotropic 3D kernel in
    // physical metres: 78 mm along the grain, 52 mm across the wedge surface.
    float skx, skr;
    splitMeshScale(bid, skx, skr);
    float heatMask = 0.0;
    [loop] for (int k = 0; k < CONTACTS_PER_BODY; k++) {
        float4 cc = gBodyContact[bid * CONTACTS_PER_BODY + k];
        if (cc.w > 0.001) {
            float4 chk = gBodyContactHeat[bid * CONTACTS_PER_BODY + k];
            float dxs = (i.lp.x - cc.x) * skx;
            float dTrans = length(i.lp.yz - cc.yz) * skr;
            float kAx = dxs / 0.078;
            float kArc = dTrans / 0.052;
            // [char] only a HOT contact heats the wood: a cold wall / rack
            // touch or a faded partner no longer bakes a scorch halo.  At the
            // established-fire hot == 1 this is exactly the burn-geometry kernel.
            heatMask += cc.w * (0.25 + 0.75 * saturate(chk.x)) * exp(-0.5 * (kAx * kAx + kArc * kArc));
        }
    }
    // break the kernel into organic, grain-following scorch lobes (soft breakup)
    float wisp = flbFbm3(i.lp * float3(34.0, 52.0, 34.0) + 2.3, seed + 211u, 3);
    float wisp2 = flbFbm3(i.lp * float3(14.0, 20.0, 14.0) + 8.1, seed + 227u, 2);
    heatMask *= saturate(0.60 + 0.80 * wisp + 0.45 * (wisp2 - 0.5));
    float contact = saturate(dims.w + heatMask);

    // --- [char] hot-contact exposure for the char-spread front ----------------
    // Replaces the old uniform "veil" (which charred every pixel of every log by
    // bt ~60 s).  The exposure is built ONLY from the real Jolt contact patches
    // (gBodyContact) weighted by their live thermal hotness (gBodyContactHeat),
    // with two length scales: a tight seam seed creeping along the grain, and a
    // broader warm halo that reaches the flat faces around the seam.  It is a
    // pure function of the frame constants + the log-local position (no history).
    float charHeat = 0.0;
    [loop] for (int ck = 0; ck < CONTACTS_PER_BODY; ck++) {
        float4 cc = gBodyContact[bid * CONTACTS_PER_BODY + ck];
        float4 chk = gBodyContactHeat[bid * CONTACTS_PER_BODY + ck];
        if (cc.w > 0.001 && chk.x > 0.001) {
            float dxs = (i.lp.x - cc.x) * skx;
            float dTrans = length(i.lp.yz - cc.yz) * skr;
            // physical log radius is ~5.5 cm / length ~37 cm (split-mesh raw units
            // are scaled by kr ~0.46, kx ~0.93): the halo must stay well inside
            // the cross-section, otherwise every pixel gets the same exposure.
            float seedK = exp(-0.5 * (dxs * dxs / (0.050 * 0.050) + dTrans * dTrans / (0.028 * 0.028)));
            float haloK = exp(-0.5 * (dxs * dxs / (0.130 * 0.130) + dTrans * dTrans / (0.052 * 0.052)));
            charHeat += cc.w * saturate(chk.x) * (0.80 * seedK + 0.48 * haloK);
        }
    }
    // ragged hot-spot breakup: the halo is never a clean ellipse around the contact
    float chWisp = flbFbm3(i.lp * float3(13.0, 58.0, 58.0) + 3.7, seed + 239u, 3);
    float chWisp2 = flbFbm3(i.lp * float3(31.0, 120.0, 120.0) + 7.1, seed + 241u, 2);
    charHeat *= saturate(0.62 + 0.72 * chWisp + 0.42 * (chWisp2 - 0.5));

    // --- world-space "underside" of this pixel (char) -------------------------
    // hN: height relative to the body centre in units of its radius (-1 bottom .. +1 top);
    // downW: world-down-facing normal factor.  Passed to the burn variant so the
    // heat-affected gradient is tied to gravity/contacts, not to the nominal frame.
    float hN = (i.wp.y - pose.y) / max(dims.x, 1.0e-4);
    float underW = 1.0 - smoothstep(-0.70, 0.40, hN);
    float3 Nw0 = meshNormalToWorld(bid, Nb);
    float downW = saturate(0.5 - 0.5 * Nw0.y);

    // --- shared pyrolysis include (assets/log_model/log_burn.hlsl) ----------------
    FLBInput bi;
    bi.position = i.lp;
    // [coals r3] let the grain normal map fade out as the cinder finish takes over:
    // at late burn the streaked oak relief read as a wooden plank with gold flecks.
    // The cinder crust below then supplies its own lumpy directional relief.
    float grainFade = smoothstep(0.56, 0.92, saturate(dims.z));
    bi.normal = normalize(lerp(Nb, N, 0.85 * grainFade));
    bi.albedo = albedo;
    bi.roughness = roughBase;
    bi.contact = contact;
    bi.kind = gMisc.z;
    bi.charTexel = charCol;
    bi.ashTexel = ashCol;
    bi.heat = therm.x;
    bi.under = underW;
    bi.downN = downW;
    bi.species = therm.w;      // host now packs the species index here (was: burn)
    bi.charHeat = saturate(charHeat);   // [char] hot-contact exposure 0..1
    FLBParams bp;
    // [coals] ember seat: a fresh log that really touches hot TERMINAL
    // embers (contact slots of kind 1 with hotness) while the bed still holds
    // residual emberHeat picks up a char blush / smoulder at those seams.  A log
    // dropped on actively burning wood (refuel) has kind-0 wood contacts and
    // keeps the lighter raw-wood read.  Pure shading from existing contact data.
    float seatW = 0.0;
    [loop] for (int ck2 = 0; ck2 < CONTACTS_PER_BODY; ck2++) {
        float4 cc2 = gBodyContact[bid * CONTACTS_PER_BODY + ck2];
        float4 ch2 = gBodyContactHeat[bid * CONTACTS_PER_BODY + ck2];
        if (cc2.w > 0.001 && ch2.y > 0.5 && ch2.y < 1.5) seatW += cc2.w * saturate(ch2.x);
    }
    float bedEmber = 0.0;
    [loop] for (int jj = 0; jj < (int)gRes.z; jj++) {
        uint fj2 = (uint)max(round(gBodyFuelInfo[jj].w), 0.0);
        if ((fj2 & 2u) != 0u) bedEmber = max(bedEmber, saturate(gBodyFuel[jj].w));
    }
    float emberSeat = saturate(seatW) * smoothstep(0.35, 0.80, bedEmber);
    // only a JUST-LANDED log (low own progress) shows the ember-kiss; logs already
    // well into their own burn keep the accepted char front unchanged.
    float freshSeat = 1.0 - smoothstep(0.02, 0.18, saturate(dims.z));
    bp.progress = saturate(dims.z + 0.22 * emberSeat * freshSeat);
    bp.time = gParams.x;
    bp.seed = gParams.y;
    float emberDrive = fuelAsh ? saturate(fuel.w) : saturate(therm.y);
    bp.emberIntensity = gParams.w * emberDrive;
    // [coals r4] the shared char-crack relief is laid out along the wood fibres; at
    // late burn it made the cinder read as a grained plank.  Fade it as the cinder
    // finish takes over (the crust bump above then carries the relief).
    bp.relief = gRes.w * (1.0 - 0.80 * grainFade);
    FLBResult br = flbEvaluate(bi, bp);

    // ---- [burn geometry] charcoal / ember finish for the collapsing log ----------
    // The material cross-fades from the pyrolysis finish to dark cinder skin as
    // the SAME shrinking mesh collapses (no detached pieces any more).
    // [coals] The cinder is no longer a scaled copy of the wood grain:
    // coarse crust plates (bump-driven, matte) carry pale fly-ash powder that
    // settles mostly on COOLED surface, while still-hot crust windows part along
    // contraction cracks and show the orange ember core.  Everything here is
    // shading only (albedo / normal / emission); the silhouette stays the exact
    // burn-deformed hull built by the world's applied burn curve.
    float pieceMix = smoothstep(0.56, 0.96, saturate(dims.z));
    if (pieceMix > 0.001) {
        uint pc = i.chunk;
        uint pkey = v7HashU(seed * 0x45d9f3bu + bid * 0x9E3779B1u + pc * 0x85EBCA77u + 0x51ED270Bu);
        float pr1 = v7R(pkey, 21u), pr2 = v7R(pkey, 22u), pr3 = v7R(pkey, 23u), pr4 = v7R(pkey, 24u);
        float3 P0 = i.lp;
        // [coals] isotropic-ish lump fields: the old (29,105,105) streaks read as wood grain
        float3 coalN1 = flbFbm3(P0 * float3(50.0, 72.0, 72.0) + float3(pr1 * 9.0, pr2 * 7.0, pr3 * 5.0), seed + 701u + pc * 13u, 3);
        float3 coalN2 = flbFbm3(P0 * float3(132.0, 176.0, 176.0) + float3(pr2 * 11.0, pr3 * 4.0, pr1 * 6.0), seed + 733u + pc * 17u, 2);
        // [gameplay] ember glow uses HEAT: detached live pieces follow the
        // contact heat (therm.x), consumed coals follow the residual emberHeat
        // (fuel.w) which decays after the last log is gone -> cold coals go dark.
        float coalHeat = fuelAsh ? saturate(fuel.w) : saturate(therm.x);
        float chill = saturate(1.0 - coalHeat);

        // ---- cinder crust: chunky 2-octave plate field + analytic bump gradient
        float3 clP = P0 * float3(58.0, 70.0, 70.0) + float3(pr1 * 3.1, pr2 * 2.3, pr3 * 4.7);
        uint clSeed = seed + 853u + pc * 29u;
        float cl0 = flbFbm3(clP, clSeed, 2);
        float clx = flbFbm3(clP + float3(0.32, 0.0, 0.0), clSeed, 2);
        float cly = flbFbm3(clP + float3(0.0, 0.32, 0.0), clSeed, 2);
        float clz = flbFbm3(clP + float3(0.0, 0.0, 0.32), clSeed, 2);
        float3 clGrad = float3(clx - cl0, cly - cl0, clz - cl0);
        float crust = smoothstep(0.36, 0.70, cl0);

        // dark porous cinder: keep only a trace of the wood-grain char palette
        float3 cinder = float3(0.026, 0.024, 0.022) * (0.50 + 0.92 * coalN1);
        cinder = lerp(cinder, charCol * 0.11, 0.34);            // trace of the old char palette
        cinder *= 0.62 + 0.55 * (0.35 + 0.65 * coalN2);         // porous flecks
        cinder *= 0.72 + 0.42 * crust;

        // ---- fly-ash coating: powder settles on raised crust, thickest when the
        // lump is no longer hot; mineral speckles stay visible while it is warm.
        float dustN = flbFbm3(P0 * float3(23.0, 88.0, 88.0) + float3(pr3 * 8.0, pr1 * 5.0, pr2 * 7.0), seed + 769u + pc * 7u, 3);
        float dust = smoothstep(0.46, 0.74, dustN);
        float speckN = flbFbm3(P0 * float3(260.0, 420.0, 420.0) + float3(pr2 * 17.0, pr3 * 13.0, pr1 * 11.0), seed + 907u + pc * 31u, 2);
        float speck = smoothstep(0.62, 0.80, speckN);
        float ashCoat = saturate(dust * crust * (0.16 + 0.72 * chill) + speck * (0.10 + 0.62 * chill));
        float3 powder = ashCol * (0.40 + 0.12 * speck) * (0.80 + 0.30 * crust);
        cinder = lerp(cinder, powder, ashCoat);
        br.albedo = lerp(br.albedo, cinder, pieceMix);
        br.roughness = lerp(br.roughness, 0.84 + 0.10 * coalN2 + 0.08 * ashCoat, pieceMix);
        // crust relief: raise/lower the shading normal from the same plate field
        // (nominal-local gradient, radial weights larger than axial because the raw
        // mesh x axis is the long axis).  Relief is strongest where ash is thin,
        // so the glowing windows read as dark crust parting over embers.
        float bumpGain = (1.10 + 0.45 * crust) * (1.0 - 0.45 * ashCoat);
        br.normal = normalize(br.normal - clGrad * bumpGain * float3(1.00, 1.30, 1.30) * pieceMix);

        float ridgeA = 1.0 - abs(2.0 * flbFbm3(P0 * float3(72.0, 86.0, 86.0) + float3(pr1 * 7.0, pr2 * 5.0, pr3 * 9.0), seed + 797u + pc * 19u, 3) - 1.0);
        float ridgeB = flbFbm3(P0 * float3(34.0, 50.0, 50.0) + float3(pr4 * 6.0, pr1 * 8.0, pr2 * 2.0), seed + 829u + pc * 11u, 3);
        float vein = smoothstep(0.86, 0.97, ridgeA + 0.06 * (ridgeB - 0.5));
        float hot = smoothstep(0.47, 0.69, ridgeB + 0.12 * (coalN2 - 0.5));
        float breath = 0.80 + 0.20 * sin(gParams.x * (1.35 + 1.70 * pr1) + pr2 * 6.2831853)
                     * sin(gParams.x * (0.61 + 0.50 * pr3) + pr4 * 5.1);
        breath = saturate(breath);
        // Only some lumps are still properly hot; others are dark, dusty charcoal.
        float pieceHot = 0.26 + 0.74 * pr4;
        float emberCore = hot * hot * smoothstep(0.44, 0.85, pr4);
        // glowing windows: hot cells open where the dark crust is thin
        float win = smoothstep(0.42, 0.74, ridgeB + 0.26 * (0.5 - crust) + 0.10 * (coalN2 - 0.5));
        float eRaw = (0.040 * hot + 1.05 * vein * hot + 0.50 * win * hot + 0.15 * emberCore) * breath * pieceHot * 1.30;
        // ash chokes the glow: a sparsely coated hot crust still breathes orange,
        // while a cooled, powder-covered lump keeps only a few deep-red pinpoints.
        float eGlow = saturate(eRaw * (1.0 - 0.70 * ashCoat));
        float3 eCol = lerp(float3(0.50, 0.035, 0.004), float3(1.0, 0.20, 0.018), smoothstep(0.03, 0.42, eGlow));
        eCol = lerp(eCol, float3(1.0, 0.38, 0.065), smoothstep(0.42, 0.90, eGlow));
        float3 coalEmission = eCol * (pow(max(eGlow, 0.0), 1.35) * 0.80 + eGlow * 0.10)
                            * gParams.w * coalHeat;
        // Heat fades at burn-out while the coals stay warm: blend from the log's
        // heat-coupled crack emission to a self-contained ember budget.
        br.emission = lerp(br.emission, coalEmission, pieceMix);
    }

    // --- local -> world normals (inverse-transpose of the non-uniform scale) -------
    float3 Nw = meshNormalToWorld(bid, br.normal);
    float3 a = br.albedo;
    float rr = br.roughness;

    // --- lighting ----------------------------------------------------------------
    float time = gParams.x;
    float burn = saturate(dims.z);
    float3 V = normalize(gCamPos.xyz - i.wp);
    // 0 in the cold/ready states, rises with the burning bodies (same scalar the
    // backdrop uses: gMisc.w = bgFire).  When the fire takes over, the neutral
    // key/fill rig is dimmed so the warm particle light dominates the logs.
    float firePresence = saturate(gMisc.w * 0.9);
    float keyK = lerp(1.0, 0.60, firePresence);
    float fillK = lerp(1.0, 0.66, firePresence);
    float ambK = lerp(1.0, 0.76, firePresence);
    // [wood niche] Rack spares now rest on thick timber shelves INSIDE
    // the recessed arched niche (env_render.hlsl: x 0.630..1.590, crown 0.580,
    // back wall z -0.520, facade z +0.035).  The facade, the stone arch and the
    // shelf above block most of the exterior room rig from that stored wood.
    // Attenuate key / fill / rim / ambient by depth in the recess for rack
    // spares physically inside it ONLY: held logs (already out of the recess),
    // hearth logs and burning / ash bodies keep their original lighting.
    float nicheStore = 0.0;
    if (gBodyXform[bid].y < 0.5 && ((fuelFlags & 3u) == 0u) && pose.w < 0.5) {
        float nx = saturate((i.wp.x - 0.630) / 0.030) * saturate((1.590 - i.wp.x) / 0.030);
        float nz = saturate((0.050 - i.wp.z) / 0.030);
        float ny = saturate((0.580 - i.wp.y) / 0.030);
        nicheStore = nx * nz * ny;
    }
    float nicheDepth = saturate((i.wp.z + 0.520) / 0.555);
    float nicheMouth = smoothstep(0.20, 0.97, nicheDepth);
    float rimK = lerp(1.0, 0.14 + 0.28 * nicheMouth, nicheStore);
    keyK *= lerp(1.0, 0.30 + 0.50 * nicheMouth, nicheStore);
    fillK *= lerp(1.0, 0.54 + 0.30 * nicheMouth, nicheStore);
    ambK *= lerp(1.0, 0.64 + 0.26 * nicheMouth, nicheStore);
    float3 skyAmb = float3(0.30, 0.35, 0.45) * 0.26;
    float3 gndAmb = float3(0.26, 0.18, 0.12) * 0.22;
    float3 hemi = lerp(gndAmb, skyAmb, saturate(0.5 + 0.5 * Nw.y));
    float3 col = a * (hemi + gndAmb * 0.30) * ao * ambK;

    // cheap pile occlusion (3D): 3D distance from this pixel to every other
    // placed log's simulated axis segment (a true 3D capsule test, not a 2D
    // projection).  Held logs are excluded: they are outside the solver.
    float occ = 1.0;
    int nb = (int)gRes.z;
    [loop] for (int j = 0; j < nb; j++) {
        if (j == (int)bid) continue;
        float4 pj = gBodyPose[j];
        if (pj.w > 0.5) continue;
        float3 aj = bodyAxis(j);
        float hj = gBodyDims[j].y * 0.5;
        float rj = gBodyDims[j].x;
        float3 dj = i.wp - pj.xyz;
        float tj = clamp(dot(dj, aj), -hj, hj);
        float distj = length(dj - aj * tj);
        float inside = 1.0 - smoothstep(rj * 1.00, rj * 1.80, distj);
        occ = min(occ, 1.0 - 0.46 * inside);
    }

    float3 keyDir = normalize(float3(-0.42, 0.78, 0.55));
    float3 fillDir = normalize(float3(0.70, 0.15, 0.55));
    float3 rimDir = normalize(float3(0.20, 0.50, -0.85));
    float3 key = flShadeLight(Nw, V, keyDir, float3(1.0, 0.88, 0.74), 2.15 * keyK, a, rr);
    float3 fill = flShadeLight(Nw, V, fillDir, float3(0.50, 0.62, 0.90), 0.26 * fillK, a, rr);
    float3 rim = flShadeLight(Nw, V, rimDir, float3(1.0, 0.55, 0.28), 0.85 * lerp(1.0, 0.45, firePresence) * rimK, a, rr);

    // --- [lighting] contact-rooted fire bounce lights (b3) ---------------------
    // 12 point clusters on the flame roots + 4 short-line lights on burning log tops.
    // Inverse-square, flickering, with GGX highlights (dry + wet-soot/char-glaze lobe),
    // a warm downward bounce that reaches undersides, and a back-lit ember rim.
    float3 fbDiff = float3(0.0, 0.0, 0.0), fbSpec = float3(0.0, 0.0, 0.0);
    float3 fbBounce = float3(0.0, 0.0, 0.0), fbRim = float3(0.0, 0.0, 0.0);
    // [round64-tune / r2] narrower sheen mask + rougher fire-lit log lobe: bright beige wood keeps
    // its diffuse warmth without a lacquered look; only coal/char windows get a soft sheen.
    float logSheen = saturate((0.74 - rr) * 1.8);
    float rrLight = min(rr + 0.08, 0.985);
    // Logs shade the first gBLParams.y lights (all top-surface short lines + strongest root
    // clusters); the firebox/hearth (EnvPS) shades all gBLParams.x lights.
    fbBounceShade(Nw, V, i.wp, a, rrLight, ao, logSheen, (int)gBLParams.y, fbDiff, fbSpec, fbBounce, fbRim);

    // Legacy 8-column particle lights: kept only behind the FB_OLD gain (default 0).
    float3 fireLit = float3(0.0, 0.0, 0.0);
    float fbLegacy = gBLParams2.w;
    if (firePresence > 0.001 && fbLegacy > 0.001) {
        float3 fireDiff = float3(0.0, 0.0, 0.0);
        [loop] for (int f = 0; f < 8; f++) {
            float3 fp = gLightPos[f].xyz;
            float3 fc = gLightCol[f].rgb;
            float3 dl = fp - i.wp;
            float d2 = dot(dl, dl);
            float3 L = dl * rsqrt(max(d2, 1.0e-5));
            float wrap = saturate(dot(Nw, L) * 0.70 + 0.30);
            wrap *= wrap;
            fireDiff += fc * (wrap / (d2 + 0.045));
        }
        fireLit = a * fireDiff * 0.0200 * fbLegacy;
    }
    // a soft grazing-angle sheen from the fire body (cheap wide specular, no loop)
    float graze = pow(saturate(1.0 - saturate(dot(Nw, V))), 3.0);
    float3 fireSheen = float3(1.0, 0.40, 0.10) * (graze * 0.10 * smoothstep(0.05, 0.4, firePresence));

    col = (col + key + fill + rim) * occ
        + (fireLit + fbDiff + fbSpec + fbBounce + fbRim + fireSheen) * lerp(1.0, occ, 0.30);
    col += br.emission;   // hot char cracks / embers from the shared include
    // held log: warm rim/emissive so the player can see which body is in hand
    col += float3(1.0, 0.56, 0.22) * (0.045 + 0.30 * graze) * heldK;

    // Linear HDR out: exposure, ACES-like tone map, gamma and vignette are applied
    // once in CompositePS, together with the tone-mapped fire emission.
    return float4(max(col, 0.0), 1.0);
}

// -----------------------------------------------------------------------------
// Backdrop pass: fullscreen triangle, analytic hearth interior (floor + soot wall)
// shaded procedurally from the same fire budget.  No geometry buffers needed.
// -----------------------------------------------------------------------------
struct BgOut {
    float4 pos : SV_Position;
};

BgOut BgVS(uint vid : SV_VertexID) {
    BgOut o;
    float2 uv = float2((vid << 1) & 2, vid & 2);   // (0,0) (2,0) (0,2)
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

// warm fire spill around the pile foot on the hearth floor (legacy scalar fallback)
float bgFireGlowFloor(float3 p, float bgFire) {
    float2 d = p.xz - float2(0.0, 0.06);
    return bgFire * (0.06 + 0.94 / (1.0 + dot(d, d) * 10.0));
}

// Soft floor shadow (3D): project each 3D log axis segment along the
// key-light direction onto the floor plane and take a smooth max of the
// capsule footprints (approximation, not a shadow map; only the analytic BgPS
// floor uses it - the live frame draws EnvPS).
float floorShadow(float3 p, int nb, float floorY) {
    float3 L = normalize(float3(-0.42, 0.78, 0.55));
    float kx = L.x / L.y, kz = L.z / L.y;
    float occ = 0.0;
    [loop] for (int j = 0; j < nb; j++) {
        float4 pj = gBodyPose[j];
        if (pj.w > 0.5) continue;
        float rj = gBodyDims[j].x;
        float3 cj = pj.xyz;
        float3 aj = bodyAxis(j);
        float hj = gBodyDims[j].y * 0.5;
        float3 A3 = cj - aj * hj;
        float3 B3 = cj + aj * hj;
        float2 A = float2(A3.x - kx * (A3.y - floorY), A3.z - kz * (A3.y - floorY));
        float2 B = float2(B3.x - kx * (B3.y - floorY), B3.z - kz * (B3.y - floorY));
        float2 ab = B - A;
        float tt = saturate(dot(p.xz - A, ab) / max(dot(ab, ab), 1.0e-8));
        float dist = length(p.xz - (A + ab * tt));
        float reff = rj * 1.75;
        float sh = 1.0 - smoothstep(reff * 0.45, reff * 1.60, dist);
        occ = max(occ, sh);
    }
    return occ;
}

// Incident warm radiance at a hearth surface point from the 8 particle-aggregated
// fire lights (same emitters that light the logs, see PSMain).
float3 bgFireIrradiance(float3 p, float3 N) {
    float3 E = float3(0.0, 0.0, 0.0);
    [loop] for (int f = 0; f < 8; f++) {
        float3 dl = gLightPos[f].xyz - p;
        float d2 = dot(dl, dl);
        float ndl = saturate(dot(N, dl * rsqrt(max(d2, 1.0e-5))) * 0.82 + 0.18);
        E += gLightCol[f].rgb * (ndl / (d2 + 0.07));
    }
    return E;
}

float4 BgPS(BgOut i) : SV_Target {
    float2 ndc = float2(2.0, -2.0) * (i.pos.xy / gRes.xy) + float2(-1.0, 1.0);
    float4 h = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 farP = h.xyz / h.w;
    float3 ro = gCamPos.xyz;
    float3 rd = normalize(farP - ro);
    float floorY = gMisc.x, zBack = gMisc.y;
    float bgFire = gMisc.w;
    float time = gParams.x;
    float3 col = float3(0.010, 0.010, 0.011);
    bool hit = false;

    float3 lc = float3(1.0, 0.36, 0.10);

    if (rd.y < -1.0e-5) {
        float tF = (floorY - ro.y) / rd.y;
        if (tF > 0.0) {
            float3 p = ro + rd * tF;
            if (p.z > zBack) {
                float2 fq = p.xz;
                float n1 = flbFbm3(float3(fq.x * 21.0, 3.1, fq.y * 21.0), 11u, 4);
                float n2 = flbFbm3(float3(fq.x * 88.0, 7.7, fq.y * 88.0), 23u, 4);
                float g1 = flbFbm3(float3(fq.x * 6.0, 1.3, fq.y * 8.5), 31u, 3);
                float3 ash = lerp(float3(0.009, 0.008, 0.007), float3(0.052, 0.043, 0.036), saturate(n1 * 1.35 - 0.14));
                ash *= 0.66 + 0.58 * n2;
                ash = lerp(ash, float3(0.005, 0.0045, 0.0045), smoothstep(0.52, 0.78, g1) * 0.66);
                float glow = bgFireGlowFloor(p, bgFire);
                float sh = floorShadow(p, (int)gRes.z, floorY);
                float3 E = bgFireIrradiance(p, float3(0.0, 1.0, 0.0));
                col = ash * (0.42 + 0.34 * saturate(n1)) * (1.0 - 0.62 * sh)
                    + (lc * glow * (0.010 + 0.016 * n2) + E * (0.00062 + 0.00034 * n2)) * (1.0 - 0.35 * sh);
                // softer falloff into the distance
                col *= lerp(1.0, 0.55, saturate((0.10 - p.z) * 2.2));
                hit = true;
            }
        }
    }
    if (!hit && rd.z < -1.0e-5) {
        float tW = (zBack - ro.z) / rd.z;
        float3 pw = ro + rd * tW;
        if (pw.y >= floorY) {
            float2 wq = float2(pw.x, pw.y - floorY);
            float bh = 0.078, bw = 0.215;
            float row = floor(wq.y / bh);
            float2 cc = float2(wq.x / bw + 0.5 * frac(row * 0.5), wq.y / bh);
            float2 cell = floor(cc);
            float2 ff = frac(cc);
            float2 edgePx = min(ff, 1.0 - ff) * float2(bw, bh);
            float edge = min(edgePx.x, edgePx.y);
            float mortar = smoothstep(0.0015, 0.0075, edge);
            float hsh = flbHash31(int3((int)cell.x, (int)cell.y, 3), 71u);
            float3 brick = lerp(float3(0.042, 0.022, 0.0155), float3(0.086, 0.045, 0.030), hsh);
            brick *= 0.58 + 0.64 * flbFbm3(float3(wq * float2(17.0, 17.0), 1.7), 5u, 3);
            float3 wall = lerp(float3(0.014, 0.0125, 0.0115), brick, mortar);
            // soot: heavy right above the fire bed, reaching up the firebox in streaks
            float soot = saturate(1.0 - smoothstep(0.04, 0.52, wq.y) * 0.93);
            wall *= lerp(0.34, 1.0, 1.0 - 0.86 * soot);
            float streak = flbFbm3(float3(wq.x * 5.0, wq.y * 9.0, 3.3), 13u, 4);
            wall *= lerp(0.52, 1.12, smoothstep(0.30, 0.72, streak + 0.25 * (1.0 - soot)));
            wall *= lerp(0.55, 1.0, saturate(1.12 - wq.y * 1.15));
            // warm glow on the lower wall above the pile: legacy soft scalar term for
            // the general fire budget + particle-driven flickering spill from every
            // live flame (so the wall is lit where the fire actually is).
            float gw = bgFire * (0.04 + 0.96 / (1.0 + (wq.x * wq.x) * 5.0 + wq.y * wq.y * 22.0));
            float3 Ew = bgFireIrradiance(pw, float3(0.0, 0.0, 1.0));
            wall += lc * gw * (0.006 + 0.020 * mortar) + Ew * (0.00042 + 0.00145 * mortar);
            col = wall;
        }
    }

    // Linear HDR out; CompositePS applies exposure, tone map, gamma, vignette.
    return float4(max(col, 0.0), 1.0);
}

// -----------------------------------------------------------------------------
// Fire pass: volumetric raymarch of the per-frame contact-rooted fuel field.
// FirePS is drawn as one fullscreen triangle (BgVS) into an R16G16B16A16_FLOAT
// target (no depth test).  It reads the scene depth written by the log pass and
// clamps every ray at the log surface, so fire behind the pile is occluded
// smoothly (continuous in depth, no per-step depth popping / sawtooth edges) and
// fire in front of or between the logs integrates normally.
// -----------------------------------------------------------------------------
struct FireOut {
    float4 col : SV_Target0;
};

FireOut FirePS(BgOut i) {
    FireOut o;
    o.col = float4(0.0, 0.0, 0.0, 0.0);

    // gPostB.zw = 1/fireTargetSize; the fire target is full-resolution by default
    float2 ndc = float2(2.0, -2.0) * (i.pos.xy * gPostB.zw) + float2(-1.0, 1.0);
    float4 h = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 farP = h.xyz / h.w;
    float3 ro = gCamPos.xyz;
    float3 rd = normalize(farP - ro);
    // opaque scene surface distance along this ray (logs wrote depth; backdrop did not)
    int2 fp = (int2)(i.pos.xy * gRes.xy * gPostB.zw);
    float sd = gSceneDepth.Load(int3(fp, 0));
    float tScene = 1.0e9;
    if (sd < 0.999999) {
        float4 sw = mul(float4(ndc, sd, 1.0), gInvViewProj);
        tScene = length(sw.xyz / sw.w - ro);
    }

    float3 bmin = gFireBoxMin.xyz, bmax = gFireBoxMax.xyz;
    float3 inv = 1.0 / rd;
    float3 ta = (bmin - ro) * inv, tb = (bmax - ro) * inv;
    float3 tsm = min(ta, tb), tbg = max(ta, tb);
    float tn = max(max(tsm.x, tsm.y), max(tsm.z, 0.0));
    float tf = min(min(min(tbg.x, tbg.y), tbg.z), tScene);
    if (tf <= tn) return o;

    int steps = clamp((int)gFireA.z, 4, FIRE_STEPS);
    float dt = (tf - tn) / (float)steps;
    float3 invSize = 1.0 / max(bmax - bmin, float3(1.0e-4, 1.0e-4, 1.0e-4));
    float tt = gFireA.x;
    float gain = gFireA.y;
    float sigma = max(gFireB.w, 0.5);
    float trans = 1.0;
    float3 acc = float3(0.0, 0.0, 0.0);

    [loop] for (int s = 0; s < FIRE_STEPS; s++) {
        if (s >= steps) break;
        float ts = tn + ((float)s + 0.5) * dt;
        float3 p = ro + rd * ts;
        float3 uvw = (p - bmin) * invSize;
        float fuel = gFuelVol.SampleLevel(gSampClamp, uvw, 0) * gFireB.x;   // gFireB.x = young-fire normalisation
        // soft window over the outer 3.5 cm of the fuel box: lets the box hug the
        // particle cloud tightly (shorter ray -> finer steps) without a hard cut
        float3 eM = min(uvw * (bmax - bmin), (1.0 - uvw) * (bmax - bmin));
        float win = saturate(min(eM.x, min(eM.y, eM.z)) / 0.035);
        fuel *= win * win * (3.0 - 2.0 * win);
        if (fuel > 0.03) {
            // Two-scale rising turbulence, stretched vertically so cells become licking
            // tongues; the finer scale is warped by the coarse one and carries more
            // weight than in round 1, which gives sharper, more varied flame fingers.
            // lateral sway that grows and changes with height: tongues curl and
            // fork instead of rising as straight brushed streaks
            float swayX = 0.040 * sin(p.y * 6.3 - tt * 1.15 + p.z * 4.0);
            float swayZ = 0.026 * sin(p.y * 5.1 - tt * 0.90 + p.x * 3.0 + 1.7);
            float3 q1 = float3((p.x + swayX) * 10.5, p.y * 5.00 - tt * 6.00, (p.z + swayZ) * 10.5 + 5.7);
            float n1 = flbFbm3(q1 + float3(2.3, 7.1, 4.9), 173u, 3);
            float3 q2 = float3(p.x * 20.0 + 2.10 * (n1 - 0.5), p.y * 10.0 - tt * 12.0, p.z * 20.0 - 1.80 * (n1 - 0.5));
            float n2 = flbFbm3(q2 + float3(11.7, 3.3, 8.1), 251u, 3);
            float turb = n1 * 0.58 + n2 * 0.42;
            // The fuel envelope says how much flame a point can carry; the rising
            // turbulence decides how much of it is actually burning there.  A crisp
            // ridge threshold separates hot, optically dense tongues from tenuous,
            // cool folds (deep orange, see-through gaps).
            float env = 1.0 - exp(-1.55 * fuel);
            float hc = saturate((p.y - 0.05) * 0.85);
            // density ridge saturates at turb ~0.505 (crisp tongue body) ...
            float ridge = saturate((turb - 0.42) / 0.085);
            // ... while temperature keeps rising across a much wider turbulence band and
            // only reaches white-hot at the rare peaks (turb >= ~0.66).  A saturated
            // ridge field made every tongue core equally white/yellow (milky); the wider
            // temperature field gives deep orange bodies with narrow golden crests.
            float tg = saturate((turb - 0.42) / 0.20);
            // exponent grows with height: only the very hottest noise peaks survive near
            // the top, so every tongue tapers to its own thin tip instead of ending in a
            // rounded cloud lobe
            float taper = lerp(1.25, 2.80, smoothstep(0.0, 0.75, hc));
            float ridgeHot = pow(ridge, taper);                // optical density ridges
            float ridgeT = pow(tg, taper * 1.00);              // temperature field
            // Round 3: phase-stable base body.  The crests of the ridges are optically
            // dense (bright hot tongues); underneath them a low-density, medium-
            // temperature "lick" (gFireC.x) follows the coarse turbulence field so the
            // flame keeps a warm orange-gold body and base even in the troughs of the
            // noise (the live/bt4/bt5.5 frames of round 2 were too thin).  It is
            // modulated by n1/n2, so gaps stay darker than the ridges.
            float lick = saturate(0.55 + 0.65 * n1);
            float dens = env * saturate(smoothstep(0.26, 0.80, ridgeHot) + gFireC.x * lick) * (0.88 + 0.24 * n2);
            if (dens > 0.004) {
                float a = 1.0 - exp(-dens * sigma * dt);
                // temperature: only the narrow crest of each ridge gets hot/golden; the
                // body of the tongue stays deep orange and the folds dark red-brown
                float tempR = 0.02 + 1.08 * (0.30 + 0.70 * env) * (0.05 + 1.00 * ridgeT) - 0.44 * hc + 0.26 * (n2 - 0.5);
                // crest boost: only the already-hot top of the temperature distribution
                // climbs further (raises p99 / hot crests without lifting the orange body)
                tempR += 0.06 * smoothstep(0.50, 0.70, tempR);
                float tempB = gFireC.y * (0.72 + 0.28 * lick) * (1.0 - 0.42 * hc) * smoothstep(0.02, 0.50, env);
                float temp = saturate(max(tempR, tempB));
                temp *= smoothstep(0.02, 0.22, dens);
                float3 c = lerp(float3(0.42, 0.020, 0.002), float3(1.00, 0.14, 0.010), smoothstep(0.02, 0.24, temp));
                c = lerp(c, float3(1.00, 0.40, 0.055), smoothstep(0.22, 0.52, temp));
                c = lerp(c, float3(1.00, 0.66, 0.200), smoothstep(0.54, 0.90, temp));
                // gFireA.w = young-fire emission boost (1.0 for mature fires, up to 1.45
                // for the first seconds after ignition when the live particle flux is low)
                float emit = pow(temp, 2.45) * gain * gFireA.w;
                acc += trans * a * c * emit;
                trans *= 1.0 - a;
                if (trans < 0.015) break;
            }
        }
    }
    o.col = float4(acc, 1.0 - trans);
    return o;
}

// -----------------------------------------------------------------------------
// [legacy-fire] final-v13 fire overlay (selected by LF_MODE>0; default 1).
// Same fullscreen triangle, same LEGACY camera/depth inputs as FirePS, but
// the fire body is the old procedural 12-tongue volume evaluated in legacy
// world space through gLegacyMap0/1 (see legacy_fire.hlsl).
// -----------------------------------------------------------------------------
FireOut LegacyFirePS(BgOut i) {
    FireOut o;
    o.col = float4(0.0, 0.0, 0.0, 0.0);
    float2 ndc = float2(2.0, -2.0) * (i.pos.xy * gPostB.zw) + float2(-1.0, 1.0);
    float4 h = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 farP = h.xyz / h.w;
    float3 ro = gCamPos.xyz;
    float3 rd = normalize(farP - ro);
    int2 fp = (int2)(i.pos.xy * gRes.xy * gPostB.zw);
    float sd = gSceneDepth.Load(int3(fp, 0));
    float tScene = 1.0e9;
    if (sd < 0.999999) {
        float4 sw = mul(float4(ndc, sd, 1.0), gInvViewProj);
        tScene = length(sw.xyz / sw.w - ro);
    }
    // Static per-ray jitter, the legacy integrateFire formula on the LEGACY ray.
    float jitter = frac(sin(dot(rd.xy * 541.37 + rd.z * 1151.3, float2(12.9898, 78.233))) * 43758.5453);
    int steps = clamp((int)gFireA.z, 8, 160);
    o.col = lfLegacyFireLayer(ro, rd, tScene, gFireA.x, steps, jitter);
    return o;
}

// -----------------------------------------------------------------------------
// [contact fire] Contact-rooted fire (CF_MODE=1, default in this
// prototype): same fullscreen triangle, camera rays and depth clamp as
// FirePS/LegacyFirePS, but the flame tongues are evaluated from the real Jolt
// contact roots in gRootPos/gRootData/gRootShape (see contact_fire.hlsl).
// -----------------------------------------------------------------------------
FireOut ContactFirePS(BgOut i) {
    FireOut o;
    o.col = float4(0.0, 0.0, 0.0, 0.0);
    float2 ndc = float2(2.0, -2.0) * (i.pos.xy * gPostB.zw) + float2(-1.0, 1.0);
    float4 h = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 farP = h.xyz / h.w;
    float3 ro = gCamPos.xyz;
    float3 rd = normalize(farP - ro);
    int2 fp = (int2)(i.pos.xy * gRes.xy * gPostB.zw);
    float sd = gSceneDepth.Load(int3(fp, 0));
    float tScene = 1.0e9;
    if (sd < 0.999999) {
        float4 sw = mul(float4(ndc, sd, 1.0), gInvViewProj);
        tScene = length(sw.xyz / sw.w - ro);
    }
    // Static per-ray jitter (same hash as the legacy march) hides banding.
    float jitter = frac(sin(dot(rd.xy * 541.37 + rd.z * 1151.3, float2(12.9898, 78.233))) * 43758.5453);
    int steps = clamp((int)gFireA.z, 8, 160);
    o.col = cfContactFireLayer(ro, rd, tScene, gFireA.x, steps, jitter);
    return o;
}

// -----------------------------------------------------------------------------
// Post passes: bloom downsample/blur and the final composite tone map.
// -----------------------------------------------------------------------------
float4 BloomPS(BgOut i) : SV_Target {
    float2 uv = i.pos.xy * gPostA.xy;
    float mode = gPostA.z;
    float3 c = float3(0.0, 0.0, 0.0);
    if (mode < 0.5) {
        // 4-tap box downsample of gPost0 (bilinear taps at half a target texel)
        float2 hs = gPostA.xy * 0.5;
        c  = gPost0.SampleLevel(gSampClamp, uv + float2(-hs.x, -hs.y), 0).rgb;
        c += gPost0.SampleLevel(gSampClamp, uv + float2( hs.x, -hs.y), 0).rgb;
        c += gPost0.SampleLevel(gSampClamp, uv + float2(-hs.x,  hs.y), 0).rgb;
        c += gPost0.SampleLevel(gSampClamp, uv + float2( hs.x,  hs.y), 0).rgb;
        c *= 0.25 * gPostA.w;
        // bright-pass: only emission above gPostB.z (the hot ridges / tongue bodies)
        // feeds the bloom halo, so dim folds and fringes no longer add a pale veil
        float br = max(c.r, max(c.g, c.b));
        c *= saturate((br - gPostB.z) / max(br, 1.0e-4));
    } else {
        // separable 9-tap Gaussian, direction = gPostB.xy, step = one target texel
        float2 d = gPostA.xy * gPostB.xy;
        c  = gPost0.SampleLevel(gSampClamp, uv, 0).rgb * 0.2270270;
        c += (gPost0.SampleLevel(gSampClamp, uv + d * 1.0, 0).rgb + gPost0.SampleLevel(gSampClamp, uv - d * 1.0, 0).rgb) * 0.1945946;
        c += (gPost0.SampleLevel(gSampClamp, uv + d * 2.0, 0).rgb + gPost0.SampleLevel(gSampClamp, uv - d * 2.0, 0).rgb) * 0.1216216;
        c += (gPost0.SampleLevel(gSampClamp, uv + d * 3.0, 0).rgb + gPost0.SampleLevel(gSampClamp, uv - d * 3.0, 0).rgb) * 0.0540540;
        c += (gPost0.SampleLevel(gSampClamp, uv + d * 4.0, 0).rgb + gPost0.SampleLevel(gSampClamp, uv - d * 4.0, 0).rgb) * 0.0162162;
        c *= gPostA.w;
    }
    return float4(max(c, 0.0), 1.0);
}

float4 CompositePS(BgOut i) : SV_Target {
    float2 uv = i.pos.xy / max(gRes.xy, float2(1.0, 1.0));
    float3 scene = gPost0.SampleLevel(gSampClamp, uv, 0).rgb;
    float4 fireRGBA = gPost1.SampleLevel(gSampClamp, uv, 0);
    float3 fire = fireRGBA.rgb;
    float3 bT = gPost2.SampleLevel(gSampClamp, uv, 0).rgb;
    float3 bW = gPost3.SampleLevel(gSampClamp, uv, 0).rgb;
    // [fire] Smoke veil.  The contact-fire shader writes the smoke coverage
    // in the alpha channel of the fire target (rgb already contains the fire plus
    // the fire-lit smoke in-scatter).  The backdrop behind the plume is therefore
    // attenuated by the same optical depth; other fire paths keep the legacy
    // alpha = 1 - transmittance and are left untouched (gSmoke.w == 0).
    float smokeOcc = (gSmoke.w > 0.5) ? saturate(fireRGBA.a) : 0.0;

    // Round 6: per-frame adaptive emission trim from the live fire coverage.  The HDR
    // fire buffer is sampled on a fixed 20x11 grid (deterministic, no history), its
    // average linear luminance over the whole frame measures how much fire is on
    // screen: thin seeds/phases (seed 11, bt4.0) get a gentle lift, dense hot phases
    // (bt4.5) a gentle cut, bt5.0/live stay ~1.  Applied before exposure/rolloff, so
    // the round-5 highlight cap (Y'>=240 = 0) still bounds the top end.
    float sumE = 0.0;
    const int AGX = 20;
    const int AGY = 11;
    for (int gy = 0; gy < AGY; ++gy) {
        for (int gx = 0; gx < AGX; ++gx) {
            float2 guv = (float2(gx, gy) + 0.5) / float2((float)AGX, (float)AGY);
            float3 e = gPost1.SampleLevel(gSampClamp, guv, 0).rgb;
            sumE += dot(e, float3(0.2126, 0.7152, 0.0722));
        }
    }
    float avgE = sumE / (float)(AGX * AGY);
    // Round 7: stronger, wider deterministic normalisation (no frame history): the
    // thin moments (seed 11 gaps, dense-phase dips) get more lift, the dense moments
    // a deeper cut, so the on-screen amount of fire pumps less from frame to frame.
    float trim = clamp(pow(0.0186 / (avgE + 1e-4), 1.15), 0.62, 2.10);
    // [legacy-fire] the adaptive LEGACY trim was tuned for the LEGACY fuel
    // body; in legacy mode use the fixed trim from gLegacyMap1.z so the old fire
    // keeps its authored energy without frame-to-frame pumping.
    if (gLegacyMap1.w > 0.5) trim = gLegacyMap1.z;
    fire *= trim;
    bT *= trim;
    bW *= trim;

    float3 c = scene * (1.0 - smokeOcc) + fire + bT * gFireB.y + bW * gFireB.z;
    c = max(c, 0.0) * max(gParams.z, 0.01);

    // Round 5: controlled highlight rolloff.  Scene+fire values above 1.30 (display
    // > ~237) are softly compressed toward an asymptote of 1.50 (~240.2 display),
    // which no physically reached value crosses, so the firebox cannot accumulate
    // Y'>=240 pixels (true inside-box metric) while mid-tones (mean / p95 / p99)
    // stay essentially untouched.  Verified: max Y' 235.5-236.5 in all round5 captures.
    float3 over = max(c - 1.30, 0.0);
    c = min(c, 1.30) + over / (1.0 + over * (1.0 / 0.20));

    // ACES-like filmic tone map: fire emission is tone-mapped TOGETHER with the
    // scene, so hot cores roll off smoothly instead of adding white on top.
    c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    c = pow(saturate(c), 1.0 / 2.2);

    float2 q = (uv - 0.5) * 2.0;
    float vig = 1.0 - 0.24 * saturate((q.x * q.x + q.y * q.y) * 0.55);
    c *= vig;
    return float4(c, 1.0);
}

// -----------------------------------------------------------------------------
// [hi-res adaptive rendering] Cheap composite for a reduced internal 3D target.
//
// Native captures / native live keep using CompositePS above (byte-exact).  When
// the interactive default runs at a high-resolution surface (or a test passes
// --render-scale fixed:F to a capture) the 3D scene is rendered into a smaller
// HDR target, and these two entry points finish the frame at native output size:
//
//   CompositeTrimPS  : evaluates the 20x11 fire-coverage emission trim ONCE
//                      into a 1x1 R32_FLOAT target. CompositePS re-evaluates
//                      the same 220 bilinear taps for every output pixel, which
//                      is the dominant cost of a native 4K composite.
//   CompositeScalePS : full native-resolution pass. It samples the reduced
//                      scene/fire with the hardware bilinear filter (1 tap),
//                      optionally adds a light 5-tap unsharp mask at one SOURCE
//                      texel radius on the scene only, and reads the trim as a
//                      single 1x1 sample. Same tone map / highlight rolloff /
//                      vignette as CompositePS, so the look is unchanged.
// -----------------------------------------------------------------------------
float4 CompositeTrimPS(BgOut i) : SV_Target {
    // Same 20x11 grid, summation order and constants as CompositePS.
    float sumE = 0.0;
    const int AGX = 20;
    const int AGY = 11;
    for (int gy = 0; gy < AGY; ++gy) {
        for (int gx = 0; gx < AGX; ++gx) {
            float2 guv = (float2(gx, gy) + 0.5) / float2((float)AGX, (float)AGY);
            float3 e = gPost1.SampleLevel(gSampClamp, guv, 0).rgb;
            sumE += dot(e, float3(0.2126, 0.7152, 0.0722));
        }
    }
    float avgE = sumE / (float)(AGX * AGY);
    float trim = clamp(pow(0.0186 / (avgE + 1e-4), 1.15), 0.62, 2.10);
    return float4(trim, 0.0, 0.0, 1.0);
}

float4 CompositeScalePS(BgOut i) : SV_Target {
    // Composite always writes the native output resolution.
    float2 uv = i.pos.xy / max(gCompA.xy, float2(1.0, 1.0));
    float3 scene;
    if (gCompB.x > 1.5) {
        // Bilinear resample (hardware filter) + light unsharp mask measured in
        // SOURCE texels, so the sharpening strength does not depend on the scale.
        float2 ts = 1.0 / max(gCompA.zw, float2(1.0, 1.0));
        float3 c = gPost0.SampleLevel(gSampClamp, uv, 0).rgb;
        float3 n = gPost0.SampleLevel(gSampClamp, uv + float2(0.0, -ts.y), 0).rgb;
        float3 s = gPost0.SampleLevel(gSampClamp, uv + float2(0.0,  ts.y), 0).rgb;
        float3 w = gPost0.SampleLevel(gSampClamp, uv + float2(-ts.x, 0.0), 0).rgb;
        float3 e = gPost0.SampleLevel(gSampClamp, uv + float2( ts.x, 0.0), 0).rgb;
        float3 detail = c - 0.25 * (n + s + w + e);
        // Bound the correction to half of the local midpoint so hot fire-lit
        // edges cannot ring or overshoot into clipping.
        float3 lim = 0.5 * (c + 0.25 * (n + s + w + e)) + 1.0e-4;
        detail = clamp(detail, -lim, lim);
        scene = max(c + gCompB.y * detail, 0.0);
    } else {
        // Hardware bilinear (also exact texel passthrough when target == source).
        scene = gPost0.SampleLevel(gSampClamp, uv, 0).rgb;
    }
    float4 fireRGBA = gPost1.SampleLevel(gSampClamp, uv, 0);
    float3 fire = fireRGBA.rgb;
    float3 bT = gPost2.SampleLevel(gSampClamp, uv, 0).rgb;
    float3 bW = gPost3.SampleLevel(gSampClamp, uv, 0).rgb;
    float smokeOcc = (gSmoke.w > 0.5) ? saturate(fireRGBA.a) : 0.0;
    float trim = gPost4.SampleLevel(gSampClamp, float2(0.5, 0.5), 0);
    if (gLegacyMap1.w > 0.5) trim = gLegacyMap1.z;
    fire *= trim;
    bT *= trim;
    bW *= trim;

    float3 c = scene * (1.0 - smokeOcc) + fire + bT * gFireB.y + bW * gFireB.z;
    c = max(c, 0.0) * max(gParams.z, 0.01);

    // Highlight rolloff + ACES-like filmic tone map + gamma + vignette:
    // identical to CompositePS.
    float3 over = max(c - 1.30, 0.0);
    c = min(c, 1.30) + over / (1.0 + over * (1.0 / 0.20));
    c = (c * (2.51 * c + 0.03)) / (c * (2.43 * c + 0.59) + 0.14);
    c = pow(saturate(c), 1.0 / 2.2);
    float2 q = (uv - 0.5) * 2.0;
    float vig = 1.0 - 0.24 * saturate((q.x * q.x + q.y * q.y) * 0.55);
    c *= vig;
    return float4(c, 1.0);
}

// ==== [environment] fireplace environment background ====================
// EnvPS (env_render.hlsl, carried over from the legacy environment renderer)
// replaces the analytic BgPS as the pass-1 backdrop.  It returns LINEAR HDR
// radiance into hdrScene (hdrSceneRtv_); CompositePS applies exposure, the
// ACES-like tone map, gamma and vignette once for scene + fire + bloom.
// ENV_LIVE_FLAMES lights the firebox from the live gFlamePos/gFlameData arrays.
#define ENV_EXTERNAL_SAMPLER 1
#define ENV_HDR_OUTPUT 1
#define ENV_LIVE_FLAMES 1
#define ENV_CONTACT_BOUNCE 1
#include "env_render.hlsl"

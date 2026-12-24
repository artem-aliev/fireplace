// =============================================================================
// Firelight LEGACY — environment prototype: fireplace architecture shader
// experiments/legacy-env/shaders/env_render.hlsl
//
// Drop-in replacement for the analytic BgPS backdrop of
// experiments/legacy/firelight_render.hlsl.  It needs, from the includer:
//   * cbuffer FrameCB (b0): row_major gViewProj / gInvViewProj, gCamPos,
//     gParams (x time, z exposure), gRes (xy target size), gMisc (w = fire budget);
//   * struct BgOut { float4 pos : SV_Position; };
//   * SamplerState gSamp : register(s0);  (define ENV_EXTERNAL_SAMPLER when the
//     includer already declares it, as legacy does).
// It declares its own CC0 material maps on t6..t23 (t0..t5 of legacy stay
// free for the log pass).
//
// What is rendered (all ray-marched in the fragment shader, one fullscreen pass):
//   * a brick fireplace facade with a segmental-arched opening, a protruding
//     stone mantel shelf, keystone and two corbels;
//   * the firebox cavity behind it: splayed side reveals, a segmental barrel
//     vault, a deep back wall — all brick with real tileable PBR maps
//     (brick_fired_clay: diffuse/normal/rough/height/AO) in perspective;
//   * a volumetric ash bed: height-field ray march of a lumpy, cratered mound
//     built from overlapping lobes, shaded with burned-ground + sand maps
//     (dark char ash / pale fly ash patches / charcoal lumps), fire-lit;
//   * a stone hearth in front of the fireplace with slab joints and ash drift;
//   * fire lighting driven by gMisc.w (0 = cold empty firebox), with warm
//     point lights at the bed and flicker from gParams.x — deterministic.
//
// No physical simulation is done here.  Everything is a function of camera,
// time and fire budget, so the LEGACY renderer can call it exactly like the
// old BgPS (same output contract: display-referred BGRA8-ish float4).
// =============================================================================
#ifndef ENV_RENDER_HLSL
#define ENV_RENDER_HLSL

#ifndef ENV_PS_NAME
#define ENV_PS_NAME EnvPS
#endif
// ---- integration switches (legacy, HDR/flame pipeline as of 19.12 13:24) ----
//   ENV_EXTERNAL_SAMPLER : includer already declares SamplerState gSamp (legacy)
//   ENV_HDR_OUTPUT       : return LINEAR HDR (no exposure/tonemap/gamma/vignette);
//                          CompositePS then applies them once for scene+fire+bloom.
//                          Off = standalone display-referred output (like old BgPS).
//   ENV_LIVE_FLAMES      : light the interior with the live gFlamePos/gFlameData
//                          particle array of FrameCB instead of the three fixed
//                          fire-budget lights (needs those cbuffer fields).
#ifndef ENV_MAX_FLAMES
#define ENV_MAX_FLAMES 64
#endif
#ifndef ENV_FLAME_LIGHT_GAIN
#define ENV_FLAME_LIGHT_GAIN 0.028
#endif

// ---- CC0 maps (real files in assets/log_model/textures; see env_main.cpp) ----
Texture2D<float4> gEnvBrickD  : register(t6);
Texture2D<float4> gEnvBrickN  : register(t7);
Texture2D<float4> gEnvBrickR  : register(t8);
Texture2D<float4> gEnvBrickH  : register(t9);
Texture2D<float4> gEnvBrickAO : register(t10);
Texture2D<float4> gEnvRockD   : register(t11);
Texture2D<float4> gEnvRockN   : register(t12);
Texture2D<float4> gEnvRockR   : register(t13);
Texture2D<float4> gEnvRockH   : register(t14);
Texture2D<float4> gEnvRockAO  : register(t15);
Texture2D<float4> gEnvAshD    : register(t16);
Texture2D<float4> gEnvAshN    : register(t17);
Texture2D<float4> gEnvAshR    : register(t18);
Texture2D<float4> gEnvAshH    : register(t19);
Texture2D<float4> gEnvSandD   : register(t20);
Texture2D<float4> gEnvSandN   : register(t21);
Texture2D<float4> gEnvSandR   : register(t22);
Texture2D<float4> gEnvSandH   : register(t23);
#ifndef ENV_EXTERNAL_SAMPLER
SamplerState gSamp : register(s0);
#endif

#define ENV_PI 3.14159265359

// ---- architecture, metres, y up, camera at +z looking toward -z --------------
#define E_W       0.470       // firebox half width at the jamb
#define E_ZB     -0.460       // back wall plane
#define E_ZF      0.035       // facade front plane
#define E_SPRING  0.430       // arch springline
#define E_RISE    0.150       // arch rise (sagitta)
#define E_RARCH   0.81133333  // (W^2 + rise^2) / (2 rise)
#define E_YC     -0.23133333  // spring + rise - R
#define E_HMAX    0.125       // upper bound of the ash height field
#define E_TILEU   1.880       // brick tile width in metres  (2048 px = ~8.36 bricks)
#define E_TILEV   2.160       // brick tile height in metres (2048 px = 30 courses)
// [wood niche] WOOD NICHE — the right-hand wing of the brick facade is
// opened as a wide, deep, segmental-arched firewood recess instead of carrying
// the old freestanding display cabinet.  Everything is derived from the
// fireplace opening so the two read as one architectural composition:
//   * sill  y = 0.000 = firebox floor (the same room flagstones run into it)
//   * springline y = E_NICHE_SPRING = firebox springline E_SPRING = 0.430
//   * rise 0.150 -> crown y = 0.580 = firebox arch crown = mantel underside
//   * the semicircular-segment radius is recomputed from the wider opening,
//     so the niche is a shallower cousin of the firebox arch (same crown,
//     same springline, same keystone level).
//   * back wall z = E_NICHE_ZB -0.520, facade plane z = E_ZF +0.035: 0.555 m
//     of clear recess depth.  The three thick timber shelves (static slabs in
//     GameSession::MakeConfig, drawn as rough boards by RackPS) and the twelve
//     split-log spares sit entirely inside.  A dressed-stone archivolt of
//     E_NICHE_RING width frames the opening; carved stone corbels carry the
//     shelves (envPropsSDF).  There are no cabinet feet/posts on the floor.
#define E_NICHE_X0   0.630
#define E_NICHE_X1   1.590
#define E_NICHE_CX   1.110
#define E_NICHE_HW   0.480
#define E_NICHE_ZB  -0.520
#define E_NICHE_SPRING 0.430
#define E_NICHE_RISE   0.150
#define E_NICHE_R  0.843
#define E_NICHE_YC -0.263
#define E_NICHE_RING 0.080
// Shelf slabs / stone corbels (mirror WorldConfig in the physics header and
// GameSession::MakeConfig() + the RackBoxDraw planks built in final_session.cpp):
//   shelves x 0.710..1.510, z -0.520..-0.020, tops 0.190 / 0.3255 / 0.4605,
//   thickness 0.042 / 0.035 / 0.035 (undersides 0.148 / 0.2905 / 0.4255).
#define E_SHELF_X0   0.710
#define E_SHELF_X1   1.510
// Corbel centres sit near the shelf ENDS (x 0.746..0.834 and 1.422..1.510),
// outside the stored logs (x 0.818..1.428), so every shelf visibly rests on
// two carved brackets from the wide camera instead of hiding them behind wood.
#define E_CORBEL_X0  0.790
#define E_CORBEL_X1  1.466
#define E_CORBEL_HW  0.044

// surface kinds
#define K_NONE   0
#define K_FACADE 1
#define K_BACK   2
#define K_SIDE   3
#define K_VAULT  4
#define K_ASH    5
#define K_HEARTH 6
#define K_STONE  7
#define K_NICHE  8

float envArchY(float x) {
    return E_YC + sqrt(max(E_RARCH * E_RARCH - x * x, 0.0));
}
// [wood niche] crown line of the right-hand arched firewood niche:
// a segmental arch springing at E_NICHE_SPRING and crowning at y = 0.580.
float envNicheArchY(float x) {
    float dx = x - E_NICHE_CX;
    return E_NICHE_YC + sqrt(max(E_NICHE_R * E_NICHE_R - dx * dx, 0.0));
}
// distance (in the facade plane) from a point to the niche opening silhouette
float envNicheDist(float x, float y) {
    float dxc = clamp(x, E_NICHE_X0, E_NICHE_X1) - E_NICHE_CX;
    float ay = E_NICHE_YC + sqrt(max(E_NICHE_R * E_NICHE_R - dxc * dxc, 0.0));
    float ox = max(max(E_NICHE_X0 - x, x - E_NICHE_X1), 0.0);
    float oy = max(y - ay, 0.0);
    return length(float2(ox, oy));
}

// -----------------------------------------------------------------------------
// small deterministic procedural helpers (no time, no random())
// -----------------------------------------------------------------------------
float eh21(float2 p) {
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}
float evn(float2 p) {
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = eh21(i), b = eh21(i + float2(1.0, 0.0)), c = eh21(i + float2(0.0, 1.0)), d = eh21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
float efbm(float2 p) {
    float s = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { s += a * evn(p); p = p * 2.03 + float2(17.3, 9.1); a *= 0.5; }
    return s;   // [0, ~0.94]
}
float3 envSrgbToLinear(float3 c) { return pow(max(c, 0.0), 2.2); }

// -----------------------------------------------------------------------------
// analytic light: GGX + Lambert, same response as flShadeLight() of legacy
// so the environment and the log pass live in the same photometric world.
// -----------------------------------------------------------------------------
float3 envLight(float3 N, float3 V, float3 L, float3 radiance, float3 alb, float rough) {
    float3 Hh = normalize(L + V);
    float ndl = saturate(dot(N, L));
    float ndv = max(saturate(dot(N, V)), 1.0e-4);
    float ndh = saturate(dot(N, Hh));
    float vdh = saturate(dot(V, Hh));
    float a = max(rough * rough, 0.03);
    float a2 = a * a;
    float den = ndh * ndh * (a2 - 1.0) + 1.0;
    float D = a2 / (ENV_PI * den * den + 1.0e-7);
    float k = (rough + 1.0) * (rough + 1.0) / 8.0;
    float Gv = ndv / (ndv * (1.0 - k) + k);
    float Gl = ndl / (ndl * (1.0 - k) + k);
    float F = 0.04 + 0.96 * pow(1.0 - vdh, 5.0);
    float spec = min(D * F * Gv * Gl / max(4.0 * ndv, 1.0e-4), 40.0);
    float3 direct = alb * (ndl * (1.0 / ENV_PI) * 2.2) + spec * ((ndl > 0.0) ? 0.24 : 0.0);
    return direct * radiance;
}

// -----------------------------------------------------------------------------
// Architecture: SDF of the protruding dressed-stone parts (mantel, keystone,
// corbels).  Everything else is plane/cylinder/height-field analytic.
// -----------------------------------------------------------------------------
float sdRoundBox(float3 p, float3 b, float r) {
    float3 q = abs(p) - b + r;
    return length(max(q, 0.0)) + min(max(q.x, max(q.y, q.z)), 0.0) - r;
}
float envPropsSDF(float3 p) {
    // [facade] dressed-stone mantel: an articulated cornice instead of one
    // flat beam.  Four stacked rounded mouldings (shelf slab, ovolo, fascia, fillet)
    // give lit top arrises and dark recessed shadow lines; the block joints, tooling
    // and soot are added in the K_STONE material below.  The envelope stays low so
    // the HUD title row remains on dark bricks.
    float d = sdRoundBox(p - float3(0.0, 0.651, E_ZF + 0.060), float3(2.0, 0.015, 0.071), 0.009);   // top slab, top 0.666, front 0.166
    d = min(d, sdRoundBox(p - float3(0.0, 0.625, E_ZF + 0.050), float3(2.0, 0.011, 0.062), 0.010)); // ovolo bed mould
    d = min(d, sdRoundBox(p - float3(0.0, 0.602, E_ZF + 0.041), float3(2.0, 0.013, 0.048), 0.006)); // recessed fascia band
    d = min(d, sdRoundBox(p - float3(0.0, 0.586, E_ZF + 0.035), float3(2.0, 0.006, 0.042), 0.004)); // lower fillet, bottom 0.580
    // keystone over the arch crown (merges into the shelf): tall dressed block
    d = min(d, sdRoundBox(p - float3(0.0, 0.617, E_ZF + 0.030), float3(0.060, 0.039, 0.048), 0.008));
    // two corbels bracketing the opening: stepped, rounded blocks (upper capital + lower bracket)
    for (int ci = 0; ci < 2; ci++) {
        float cx = (ci == 0) ? -0.526 : 0.526;
        d = min(d, sdRoundBox(p - float3(cx, 0.571, E_ZF + 0.035), float3(0.040, 0.019, 0.040), 0.008));
        d = min(d, sdRoundBox(p - float3(cx, 0.543, E_ZF + 0.026), float3(0.029, 0.018, 0.032), 0.009));
    }
    // [wood niche] carved dressed-stone corbels carrying the three
    // thick timber shelves inside the arched niche.  Each is a stepped bracket
    // clearly readable from the room: a long upper block running from the back
    // wall to the shelf front (top = shelf underside 0.1480 / 0.2905 / 0.4255 =
    // shelf top - slab thickness) and a shorter, narrower lower step set back
    // 7.5 cm behind the shelf front.  The lower step ends 8.8 cm below the
    // underside, clearing the log row on the next shelf down by ~2 cm.  Only
    // evaluated for points inside the niche volume, so fireplace/mantel rays
    // pay nothing extra for them.
    if (p.z < 0.02 && p.x > E_NICHE_X0 && p.x < E_NICHE_X1 && p.y < 0.55) {
        for (int si = 0; si < 3; si++) {
            float u = (si == 0) ? 0.1480 : ((si == 1) ? 0.2905 : 0.4255);
            for (int ci = 0; ci < 2; ci++) {
                float cxx = (ci == 0) ? E_CORBEL_X0 : E_CORBEL_X1;
                // upper capital block: y [u-0.042, u], z [-0.520, -0.030], x cxx +-0.044
                d = min(d, sdRoundBox(p - float3(cxx, u - 0.021, -0.275), float3(E_CORBEL_HW, 0.021, 0.245), 0.007));
                // lower step: y [u-0.088, u-0.040], z [-0.520, -0.105], x cxx +-0.034
                d = min(d, sdRoundBox(p - float3(cxx, u - 0.064, -0.3125), float3(0.034, 0.024, 0.2075), 0.008));
            }
        }
    }
    return d;
}
float envMarchProps(float3 ro, float3 rd, float tMax) {
    float t = 0.05;
    [loop] for (int i = 0; i < 64; i++) {
        float d = envPropsSDF(ro + rd * t);
        if (d < 0.00035) return t;
        t += d;
        if (t > tMax) break;
    }
    return -1.0;
}
float3 envPropsNormal(float3 p) {
    const float2 e = float2(0.0012, 0.0);
    float dx = envPropsSDF(p + e.xyy) - envPropsSDF(p - e.xyy);
    float dy = envPropsSDF(p + e.yxy) - envPropsSDF(p - e.yxy);
    float dz = envPropsSDF(p + e.yyx) - envPropsSDF(p - e.yyx);
    return normalize(float3(dx, dy, dz));
}

// distance (in the facade plane) from a point to the arched opening silhouette
float envOpeningDist(float x, float y) {
    float cx = clamp(x, -E_W, E_W);
    float ay = envArchY(cx);
    float dx = max(abs(x) - E_W, 0.0);
    float dy = max(y - ay, 0.0);
    return length(float2(dx, dy));
}

// -----------------------------------------------------------------------------
// Volumetric ash bed: height field h(x,z) = overlapping lobes x mask + lumps,
// craters and granular noise.  Zero outside its support so the hearth plane is
// continuous with the bed edge.
// -----------------------------------------------------------------------------
float envAshMask(float2 q) {
    // ragged organic edge: low-frequency lobes + a finer scalloped fringe, so
    // the powder never stops on a ruler-straight rectangle (stays inside the
    // support window probed by envTrace: |x| < 0.50, z < E_ZF + 0.32).
    float edgeN = evn(q * float2(13.0, 9.0) + float2(4.1, 7.7)) - 0.5;
    float edgeN2 = evn(q * float2(37.0, 31.0) + float2(1.3, 5.9)) - 0.5;
    float side  = 1.0 - smoothstep(0.292, 0.452, abs(q.x) + 0.055 * edgeN + 0.022 * edgeN2);
    float front = 1.0 - smoothstep(E_ZF + 0.005, E_ZF + 0.215, q.y + 0.050 * edgeN - 0.020 * edgeN2);
    // no fade toward the back wall: the bed runs INTO the wall and is cut by it,
    // which gives a natural ash/wall contact line instead of a saw-tooth cliff.
    float back  = smoothstep(E_ZB - 0.22, E_ZB - 0.10, q.y);          // 1 for z > ZB-0.10, 0 behind ZB-0.22
    return saturate(side * front * back);
}
float envAshBase(float2 q) {
    float2 c1 = (q - float2(0.0, -0.085)) * float2(1.0, 1.12);
    float main = 0.066 * exp(-dot(c1, c1) / (0.265 * 0.265));
    float2 c2 = q - float2(-0.205, -0.150);
    float l2 = 0.026 * exp(-dot(c2, c2) / (0.132 * 0.132));
    float2 c3 = q - float2( 0.212, -0.030);
    float l3 = 0.022 * exp(-dot(c3, c3) / (0.125 * 0.125));
    float2 c4 = q - float2( 0.020, -0.335);
    float l4 = 0.034 * exp(-dot(c4, c4) / (0.210 * 0.150));
    return main + l2 + l3 + l4;
}
float envLumps(float2 q) {
    // small, ragged charcoal clusters: three octaves so the outline is never an ellipse
    float a = evn(q * 54.0 + float2(31.7, 5.9));
    float b = evn(q * 26.0 + float2(4.2, 8.8));
    float c = evn(q * 121.0 + float2(13.1, 22.7));
    return smoothstep(0.590, 0.735, a * 0.46 + b * 0.26 + c * 0.28);
}
float envCrumbs(float2 q) {
    return smoothstep(0.615, 0.790, evn(q * 108.0 + float2(7.9, 19.3))) * 0.7
         + smoothstep(0.640, 0.810, evn(q * 232.0 + float2(1.1, 6.6))) * 0.3;
}
float fine01(float2 q) {
    return evn(q * 137.0 + float2(5.3, 2.9)) * 0.60 + evn(q * 311.0 + float2(9.7, 4.1)) * 0.40;
}
float envAshHeight(float2 q) {
    float m = envAshMask(q);
    if (m <= 0.0) return 0.0;
    float b = envAshBase(q);
    float n1 = evn(q * 8.5 + float2(3.1, 7.7));
    float n2 = evn(q * 29.0 + float2(11.2, 4.4));
    float n3 = evn(q * 61.0 + float2(2.3, 9.5));
    float lumps = envLumps(q);
    float crumbs = envCrumbs(q);
    float pits  = smoothstep(0.610, 0.800, evn(q * 14.5 + float2(41.3, 17.9)));
    float h = b + m * ((n1 - 0.5) * 0.026 + (n2 - 0.5) * 0.010 + (n3 - 0.5) * 0.0038
                       + lumps * 0.0085 + crumbs * 0.0020 - pits * 0.0095);
    return max(h * m, 0.0);
}
// returns hit t or -1
float envMarchAsh(float3 ro, float3 rd, float tStart, float tEnd) {
    float t = tStart;
    [loop] for (int i = 0; i < 80; i++) {
        float3 p = ro + rd * t;
        float d = p.y - envAshHeight(p.xz);
        if (d < 0.00055) return t;
        t += max(d * 0.60, 0.0009);
        if (t > tEnd) break;
    }
    return -1.0;
}

// -----------------------------------------------------------------------------
// Hit record + the single scene traversal
// -----------------------------------------------------------------------------
struct EnvHit {
    float t;
    int kind;
    float3 p;
    float3 n;        // geometric normal
};

EnvHit envTrace(float3 ro, float3 rd) {
    EnvHit h;
    h.t = 1.0e9; h.kind = K_NONE; h.p = float3(0.0, 0.0, 0.0); h.n = float3(0.0, 1.0, 0.0);
    if (rd.z >= -1.0e-5) {
        // looking away from the fireplace: nothing modelled (camera never does)
        return h;
    }
    // ---- 1. protruding stone props (mantel, keystone, corbels) ----------------
    float tP = envMarchProps(ro, rd, 4.0);
    if (tP > 0.0 && tP < h.t) {
        h.t = tP; h.kind = K_STONE; h.p = ro + rd * tP; h.n = envPropsNormal(h.p);
    }

    // ---- 2. floor: ash height field (its support runs into the back wall and
    //         spills onto the stone hearth in front of the facade) --------------
    if (rd.y < -1.0e-5) {
        float t0 = (0.0 - ro.y) / rd.y;                      // where the ray reaches y = 0
        if (t0 > 0.02) {
            float3 p0 = ro + rd * t0;
            // height-field march over a generous window; the bed may be hit even when
            // the y=0 plane hit itself lies behind the back wall plane.
            if (p0.z > E_ZB - 0.24 && p0.z < E_ZF + 0.32 && abs(p0.x) < 0.50) {
                if (envAshMask(p0.xz) > 0.0) {
                    float tStart = max((E_HMAX - ro.y) / rd.y, 0.02);
                    float tA = envMarchAsh(ro, rd, tStart, t0 + 0.004);
                    if (tA > 0.0 && tA < h.t) { h.t = tA; h.kind = K_ASH; h.p = ro + rd * tA; h.n = float3(0.0, 1.0, 0.0); }
                }
            }
            // flat floor at y = 0: room flagstones in front, firebox hearth inside
            // the opening, and the same room floor continuing into the firewood bay
            bool inNicheFloor = (p0.x > E_NICHE_X0 && p0.x < E_NICHE_X1 && p0.z > E_NICHE_ZB - 0.001 && p0.z < E_ZF);
            bool flatValid = (p0.z >= E_ZF - 0.0005)
                          || (p0.z > E_ZB + 0.002 && p0.z < E_ZF && abs(p0.x) < E_W)
                          || inNicheFloor;
            if (flatValid && t0 < h.t) { h.t = t0; h.kind = K_HEARTH; h.p = p0; h.n = float3(0.0, 1.0, 0.0); }
        }
    }

    // ---- 3. facade plane z = E_ZF --------------------------------------------
    float tF = (E_ZF - ro.z) / rd.z;
    float3 pF = ro + rd * tF;
    bool inOpening = (abs(pF.x) < E_W) && (pF.y > 0.0) && (pF.y < envArchY(pF.x));
    // [wood niche] the opening is a segmental arch: same sill (0) and
    // crown (0.580) as the firebox, x 0.640..1.660
    bool inNiche = (pF.x > E_NICHE_X0) && (pF.x < E_NICHE_X1) && (pF.y > 0.0) && (pF.y < envNicheArchY(pF.x));

    if (tF > 0.02 && !inOpening && !inNiche && pF.y >= 0.0 && tF < h.t) {
        h.t = tF; h.kind = K_FACADE; h.p = pF; h.n = float3(0.0, 0.0, 1.0);
    }

    // ---- 4. firebox cavity: back wall, splayed side reveals, barrel vault ------
    if (inOpening) {
        float tInt = 1.0e9; int kInt = K_NONE; float3 nInt = float3(0.0, 0.0, 1.0);
        // back wall
        float tB = (E_ZB - ro.z) / rd.z;
        if (tB > tF && tB < tInt) { tInt = tB; kInt = K_BACK; nInt = float3(0.0, 0.0, 1.0); }
        // side reveal
        if (abs(rd.x) > 1.0e-6) {
            float xs = (rd.x > 0.0) ? E_W : -E_W;
            float tS = (xs - ro.x) / rd.x;
            if (tS > tF && tS < tInt) { tInt = tS; kInt = K_SIDE; nInt = float3(-sign(rd.x), 0.0, 0.0); }
        }
        // barrel vault: inside of circle (x, y-E_YC) radius E_RARCH, take exit root
        float a = rd.x * rd.x + rd.y * rd.y;
        if (a > 1.0e-8) {
            float b = 2.0 * (ro.x * rd.x + (ro.y - E_YC) * rd.y);
            float c = ro.x * ro.x + (ro.y - E_YC) * (ro.y - E_YC) - E_RARCH * E_RARCH;
            float disc = b * b - 4.0 * a * c;
            if (disc > 0.0) {
                float tV = (-b + sqrt(disc)) / (2.0 * a);
                if (tV > tF && tV < tInt) {
                    float3 pv = ro + rd * tV;
                    if (abs(pv.x) <= E_W + 0.004) {
                        tInt = tV; kInt = K_VAULT;
                        nInt = normalize(float3(-pv.x, -(pv.y - E_YC), 0.0));
                    }
                }
            }
        }
        if (tInt < h.t) { h.t = tInt; h.kind = kInt; h.p = ro + rd * tInt; h.n = nInt; }
    }
    // ---- 5. [wood niche] arched firewood niche behind the right wing ---
    if (inNiche) {
        float tInt = 1.0e9; int kInt = K_NONE; float3 nInt = float3(0.0, 0.0, 1.0);
        // back wall at z = E_NICHE_ZB, clipped to the arched opening silhouette
        float tB = (E_NICHE_ZB - ro.z) / rd.z;
        if (tB > tF && tB < tInt) {
            float3 pb = ro + rd * tB;
            if (pb.x >= E_NICHE_X0 && pb.x <= E_NICHE_X1 && pb.y >= 0.0 && pb.y <= envNicheArchY(pb.x)) {
                tInt = tB; kInt = K_NICHE; nInt = float3(0.0, 0.0, 1.0);
            }
        }
        // brick jamb reveals at x = E_NICHE_X0 / E_NICHE_X1: from the sill up to
        // the springline, where the segmental barrel soffit takes over
        if (abs(rd.x) > 1.0e-6) {
            float xs = (rd.x > 0.0) ? E_NICHE_X1 : E_NICHE_X0;   // wall on the side the ray travels toward
            float tS = (xs - ro.x) / rd.x;
            if (tS > tF && tS < tInt) {
                float3 ps = ro + rd * tS;
                if (ps.y >= 0.0 && ps.y <= E_NICHE_SPRING + 0.003 && ps.z >= E_NICHE_ZB && ps.z <= E_ZF) {
                    tInt = tS; kInt = K_NICHE; nInt = float3(-sign(rd.x), 0.0, 0.0);
                }
            }
        }
        // segmental barrel soffit: the inside of the cylinder (centre E_NICHE_CX,
        // E_NICHE_YC; radius E_NICHE_R) extruded along z from the back wall to
        // the facade.  Exit root, same formulation as the firebox vault.
        float aV = rd.x * rd.x + rd.y * rd.y;
        if (aV > 1.0e-8) {
            float rx = ro.x - E_NICHE_CX;
            float ry = ro.y - E_NICHE_YC;
            float bV = 2.0 * (rx * rd.x + ry * rd.y);
            float cV = rx * rx + ry * ry - E_NICHE_R * E_NICHE_R;
            float disc = bV * bV - 4.0 * aV * cV;
            if (disc > 0.0) {
                float tV = (-bV + sqrt(disc)) / (2.0 * aV);
                if (tV > tF && tV < tInt) {
                    float3 pv = ro + rd * tV;
                    if (pv.x >= E_NICHE_X0 - 0.004 && pv.x <= E_NICHE_X1 + 0.004 &&
                        pv.y >= E_NICHE_SPRING - 0.004 && pv.z >= E_NICHE_ZB && pv.z <= E_ZF) {
                        tInt = tV; kInt = K_NICHE;
                        nInt = normalize(float3(-(pv.x - E_NICHE_CX), -(pv.y - E_NICHE_YC), 0.0));
                    }
                }
            }
        }
        if (tInt < h.t) { h.t = tInt; h.kind = kInt; h.p = ro + rd * tInt; h.n = nInt; }
    }
    return h;
}

// -----------------------------------------------------------------------------
// Material evaluation
// -----------------------------------------------------------------------------
struct EnvSurf {
    float3 albedo;
    float3 N;         // shading normal (world)
    float rough;
    float ao;
    float3 emission;
    int region;       // 0 = interior (fire-lit), 1 = exterior (room-lit + spill)
    float sheen;      // [lighting] 0 = dry matte, 1 = wet / tarry soot or glassy char
    float occDirect;  // direct-light occlusion (contact shadows): 1 = open, 0 = fully occluded
};

// brick sample: uv in world-derived tile coordinates, Ng geometric normal,
// T/B tangents matching +U/+V, soot 0..1, dust 0..1, extra AO.
// [facade] Mortar / rounded-masonry pass: the bound displacement map
// (gEnvBrickH) is differentiated into bevel normals and compared with its local
// mean for cavity AO inside the mortar joints.  relief scales the bevel lighting
// (1 = full on exterior walls, softer inside soot-darkened firebox); edgeWear
// lightens the exposed cut clay along the opening arris.
EnvSurf envBrick(float2 uv, float3 Ng, float3 T, float3 B, float soot, float dust, float extraAO,
                 float relief, float edgeWear) {
    EnvSurf s;
    float3 diff = envSrgbToLinear(gEnvBrickD.Sample(gSamp, uv).rgb);
    float3 c = diff * float3(0.94, 0.88, 0.84);
    float lum = dot(c, float3(0.2126, 0.7152, 0.0722));
    // [coals] calm the fired-clay chroma a little: under the warm spill
    // lights the saturated red albedo went neon orange.  15 % toward its own
    // luminance keeps palettes/soot but lowers the saturation ceiling.
    c = lerp(c, float3(lum, lum, lum) * float3(1.02, 0.985, 0.95), 0.15);
    // soot: dense black-brown deposit, keeps a hint of the brick grain
    float3 sootCol = lerp(c * 0.085, float3(lum, lum, lum) * float3(0.060, 0.056, 0.052), 0.55);
    c = lerp(c, sootCol, soot);
    // pale fly-ash dust on ledges/vault
    float3 dustCol = lerp(float3(lum, lum, lum), float3(0.150, 0.146, 0.138), 0.65);
    c = lerp(c, dustCol, dust);
    // ---- displacement-driven bevel normals + mortar cavity occlusion -----------
    const float2 texel = float2(1.0 / 2048.0, 1.0 / 2048.0);
    float hC = gEnvBrickH.Sample(gSamp, uv).r;
    float2 gs = texel * 1.6;
    float hx = gEnvBrickH.Sample(gSamp, uv + float2(gs.x, 0.0)).r - gEnvBrickH.Sample(gSamp, uv - float2(gs.x, 0.0)).r;
    float hy = gEnvBrickH.Sample(gSamp, uv + float2(0.0, gs.y)).r - gEnvBrickH.Sample(gSamp, uv - float2(0.0, gs.y)).r;
    float2 as = texel * 6.0;
    float hAvg = 0.25 * (gEnvBrickH.Sample(gSamp, uv + float2(as.x, 0.0)).r
                       + gEnvBrickH.Sample(gSamp, uv - float2(as.x, 0.0)).r
                       + gEnvBrickH.Sample(gSamp, uv + float2(0.0, as.y)).r
                       + gEnvBrickH.Sample(gSamp, uv - float2(0.0, as.y)).r);
    float cavity = saturate((hAvg - hC) * 6.5);      // recessed mortar joint / chipped pit
    float crown  = saturate((hC - hAvg) * 3.0);      // proud, rounded brick face
    // fresh clay exposed on the worn arris of the opening (lighter than the fired face)
    c = lerp(c, c * 1.17 + float3(0.010, 0.006, 0.003), edgeWear * 0.55);
    c *= 1.0 + 0.045 * crown - 0.040 * cavity;
    s.albedo = c;
    float3 nm = gEnvBrickN.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    nm.xy *= 0.98 * (1.0 - 0.45 * dust);
    float bump = 2.35 * relief * (1.0 - 0.32 * dust) * (1.0 - 0.50 * saturate(soot));
    float3 Nt = normalize(float3(nm.x - bump * hx, nm.y - bump * hy, max(nm.z, 0.05)));
    s.N = normalize(Ng * Nt.z + T * Nt.x + B * Nt.y);
    float rr = gEnvBrickR.Sample(gSamp, uv).r;
    s.rough = saturate(0.70 + 0.20 * rr + 0.08 * soot - 0.06 * dust + 0.08 * cavity - 0.05 * crown * relief);
    float aoT = gEnvBrickAO.Sample(gSamp, uv).r;
    s.ao = saturate((0.52 + 0.48 * aoT) * extraAO * (1.0 - 0.46 * cavity) * (1.0 + 0.075 * crown));
    s.emission = float3(0.0, 0.0, 0.0);
    s.region = 0;
    s.occDirect = 1.0;
    // [lighting] damp / tarry soot glaze patches (the base brick stays matte).
    float damp = smoothstep(0.38, 0.72, efbm(uv * float2(9.0, 6.0) + float2(4.3, 1.7)));
    s.sheen = saturate(soot * 1.15) * (0.35 + 0.65 * damp);
    return s;
}

// triplanar dressed stone (mantel, keystone, corbels, hearth slabs)
EnvSurf envStone(float3 p, float3 Ng, float tile, float3 tint, float soot, float extraAO, int region) {
    EnvSurf s;
    float3 w = pow(abs(Ng), 4.0); w /= max(w.x + w.y + w.z, 1.0e-5);
    float3 T, B;
    float2 uv; float3 nm; float3 col; float rough; float aoT;
    // X projection
    uv = p.yz / tile; col = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv).rgb); nm = gEnvRockN.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    T = float3(0.0, 1.0, 0.0); B = float3(0.0, 0.0, 1.0); rough = gEnvRockR.Sample(gSamp, uv).r; aoT = gEnvRockAO.Sample(gSamp, uv).r;
    float3 accC = col * w.x; float3 accN = (T * nm.x + B * nm.y + Ng * nm.z) * w.x; float accR = rough * w.x; float accAO = aoT * w.x;
    // Y projection
    uv = p.xz / tile; col = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv).rgb); nm = gEnvRockN.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    T = float3(1.0, 0.0, 0.0); B = float3(0.0, 0.0, 1.0); rough = gEnvRockR.Sample(gSamp, uv).r; aoT = gEnvRockAO.Sample(gSamp, uv).r;
    accC += col * w.y; accN += (T * nm.x + B * nm.y + Ng * nm.z) * w.y; accR += rough * w.y; accAO += aoT * w.y;
    // Z projection
    uv = p.xy / tile; col = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv).rgb); nm = gEnvRockN.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    T = float3(1.0, 0.0, 0.0); B = float3(0.0, 1.0, 0.0); rough = gEnvRockR.Sample(gSamp, uv).r; aoT = gEnvRockAO.Sample(gSamp, uv).r;
    accC += col * w.z; accN += (T * nm.x + B * nm.y + Ng * nm.z) * w.z; accR += rough * w.z; accAO += aoT * w.z;

    float3 c = accC * tint;
    // weathering: large patchy darkening + faint warm/cool mottle
    float mot = efbm(p.xz * 7.0 + p.y * 5.0 + float2(3.1, 8.2));
    c *= 0.72 + 0.55 * mot;
    c = lerp(c, c * 0.14 + float3(0.008, 0.007, 0.006), soot);
    s.albedo = c;
    s.N = normalize(accN);
    s.rough = saturate(lerp(accR, 0.55, 0.25) + 0.10 * soot);
    s.ao = saturate((0.50 + 0.50 * accAO) * extraAO);
    s.emission = float3(0.0, 0.0, 0.0);
    s.region = region;
    s.sheen = 0.10 * (1.0 - soot);
    s.occDirect = 1.0;
    return s;
}

// [wood niche] dressed-stone archivolt framing the arched wood niche on
// the facade plane.  A flat architectural surround (it never occludes the logs
// or shelves; it is material + joint + arris shading on the wall face) made of
// radial voussoirs over the arch and two-course bed-jointed jamb stones below
// the springline.  p is the facade hit point, dN = envNicheDist(p.xy).
EnvSurf envNicheSurround(float3 p, float dN) {
    float3 Ng = float3(0.0, 0.0, 1.0);
    float dxr = p.x - E_NICHE_CX;
    float dyr = p.y - E_NICHE_YC;
    float rad = sqrt(dxr * dxr + dyr * dyr);
    const float NV = 13.0;
    float blockTint = 1.0, joint = 0.0, jside = 0.0;
    float3 Tj = float3(1.0, 0.0, 0.0);
    bool archPart = (p.y > E_NICHE_SPRING - 0.002);
    if (archPart) {
        // radial voussoirs: 13 wedge stones from spring to spring, crown wedge on top
        float ang = atan2(dyr, dxr);
        float a0 = atan2(E_NICHE_SPRING - E_NICHE_YC, E_NICHE_HW);
        float a1 = ENV_PI - a0;
        float t01 = saturate((ang - a0) / (a1 - a0));
        float v = t01 * NV;
        float vi = floor(v);
        float vf = frac(v);
        float wedgeArc = rad * (a1 - a0) / NV;
        float jd = min(vf, 1.0 - vf) * wedgeArc;
        joint = 1.0 - smoothstep(0.0012, 0.0048, jd);
        blockTint = 0.86 + 0.26 * eh21(float2(vi, 11.7));
        // the central crown wedge is the keystone: a little paler and more tooled
        if (abs(vi - floor(NV * 0.5)) < 0.5) blockTint *= 1.07;
        jside = sign(vf - 0.5);
        // tangential direction around the arch: joints are radial -> face tilts sideways
        Tj = normalize(float3(-dyr, dxr, 0.0));
    } else {
        // jamb stones below the springline: bed joints every second brick course
        // (E_TILEV/30 per course), so they line up with the facade brickwork
        float c2 = (p.y / E_TILEV + 0.61) * 15.0;          // 30 courses / 2
        float cf = frac(c2);
        float jd = min(cf, 1.0 - cf) * (2.0 * E_TILEV / 30.0);
        joint = 1.0 - smoothstep(0.0012, 0.0046, jd);
        blockTint = 0.87 + 0.24 * eh21(float2(floor(c2), p.x < E_NICHE_CX ? 3.1 : 7.3));
        jside = sign(cf - 0.5);
        Tj = float3(0.0, 1.0, 0.0);
    }
    // aged, dust-darkened limestone: slightly greyer than the mantel above,
    // darker toward the mantel overhang and the springline.
    float soot = saturate(0.08 + 0.15 * smoothstep(0.485, 0.585, p.y) + 0.07 * efbm(p.xy * 9.0 + 2.4));
    float ao = 1.0 - 0.20 * (1.0 - smoothstep(0.0, 0.018, E_NICHE_RING - dN));   // dirt line at the outer edge
    ao *= 0.86 + 0.14 * smoothstep(0.0, 0.09, p.y);
    float3 tint = float3(1.34, 1.25, 1.10);
    EnvSurf s = envStone(p, Ng, 0.46, tint, soot, ao, 1);
    // chisel tooling, per-block tone, lime bloom and worn arrises
    float tool = evn(float2(p.x * 74.0, p.y * 235.0) + float2(2.1, 5.3)) * 0.62
               + evn(float2(p.x * 175.0, p.y * 92.0) + 7.1) * 0.38;
    s.albedo *= blockTint * (0.86 + 0.26 * tool);
    float wear = smoothstep(0.42, 0.74, efbm(p.xy * 21.0 + 2.7));
    s.albedo *= 0.87 + 0.24 * wear;
    s.albedo *= 1.0 - 0.68 * joint;
    s.rough = saturate(s.rough + 0.12 * joint - 0.05 * wear + 0.06 * soot);
    // joint sidewalls tilt the shading normal across each bed/radial joint
    s.N = normalize(s.N + Tj * (jside * 0.60 * joint));
    // arris where the dressed stone turns down into the brick lining: wear the
    // pale limestone and bend the normal into the opening over ~12 mm
    float inner = 1.0 - smoothstep(0.0, 0.013, dN);
    const float ge = 0.0015;
    float2 gd = float2(envNicheDist(p.x + ge, p.y) - envNicheDist(p.x - ge, p.y),
                       envNicheDist(p.x, p.y + ge) - envNicheDist(p.x, p.y - ge));
    float gl = length(gd);
    if (gl > 1.0e-5) {
        float2 inw = -gd / gl;
        s.N = normalize(s.N + float3(inw.x, inw.y, 0.0) * (0.78 * pow(inner, 1.5)));
    }
    float wearEdge = inner * (0.38 + 0.40 * smoothstep(0.30, 0.72, evn(p.xy * 105.0 + 3.3)));
    s.albedo = lerp(s.albedo, s.albedo * 1.16 + float3(0.012, 0.010, 0.007), wearEdge * 0.55);
    s.region = 1;
    s.occDirect = 1.0;
    return s;
}

// =============================================================================
// Floor / hearth / ash materials.  Everything below is evaluated at the world
// space hit point (metres) on the y = 0 plane, so the pattern lives in the scene
// rather than on the screen and stays in correct perspective for every camera.
// =============================================================================

// Worn natural flagstone floor of the room.  Two differently oriented read-
// ings of the rock maps (large slabs + fine mineral grain) break the visible
// repeat of the 1K tile; a hand-cut running bond of three variable slab widths
// per course, per-slab firing tone, rounded arrises, recessed dirt-filled
// joints and analytic contact occlusion under the firewood rack and at the
// wall base replace the old flat grey grid.
EnvSurf envRoomFloor(float3 p) {
    EnvSurf s;
    float2 q = p.xz;

    // slightly wavering hand-laid joints (a few millimetres, never a ruled grid)
    float2 qw = q + float2(0.0045 * sin(q.y * 11.3 + 0.7) + 0.0022 * sin(q.y * 27.1 + 2.1),
                           0.0038 * sin(q.x * 9.1 + 1.9) + 0.0020 * sin(q.x * 23.7 + 0.4));

    // courses run along X: 0.46 m high, three variable-width flags per bond
    const float rowPitch = 0.46;
    float fz = qw.y / rowPitch + 0.371;
    float row = floor(fz);
    float rz = frac(fz);
    float r0 = eh21(float2(row, 1.7));
    float wA = lerp(0.64, 1.04, r0);
    float wB = lerp(0.44, 0.72, frac(r0 * 7.31 + 0.23));
    float wC = lerp(0.56, 0.90, frac(r0 * 13.7 + 0.61));
    float period = wA + wB + wC;
    float shift = frac(r0 * 5.73 + 0.17) * period;
    float u = frac((qw.x + shift) / period) * period;
    int colId = (u < wA) ? 0 : ((u < wA + wB) ? 1 : 2);
    float lx = (colId == 0) ? u : ((colId == 1) ? u - wA : u - wA - wB);
    float wCell = (colId == 0) ? wA : ((colId == 1) ? wB : wC);
    float dx = min(lx, wCell - lx);
    float dz = min(rz, 1.0 - rz) * rowPitch;
    float dJoint = min(dx, dz);
    float2 cell = float2((float)colId + 1.0 + 3.0 * frac(row * 0.713), row);

    float groove = 1.0 - smoothstep(0.0022, 0.0062, dJoint);       // 0 on the slab face, 1 in the dirt joint
    float arris  = (1.0 - groove) * (1.0 - smoothstep(0.0060, 0.0260, dJoint)); // rounded, worn slab edge

    // ---- stone colour: two rock samples + per-slab firing tone ----------------
    float2 uv1 = q / 1.06 + float2(0.21, 0.37);
    float2 uv2 = float2(0.79 * q.x - 0.61 * q.y, 0.61 * q.x + 0.79 * q.y) / 0.43 + float2(0.63, 0.11);
    float3 tex1 = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv1).rgb);
    float3 tex2 = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv2).rgb);
    float l1 = dot(tex1, float3(0.2126, 0.7152, 0.0722));
    float l2 = dot(tex2, float3(0.2126, 0.7152, 0.0722));
    float3 rock = lerp(tex1, float3(l1, l1, l1) * float3(1.07, 1.02, 0.94), 0.30);
    rock *= 0.74 + 0.40 * saturate(l2 / 0.125);
    rock *= 1.17;

    // per-slab mineral tone: warm buff limestone, cooler blue-grey slate, an
    // occasional iron-brown flag.  Neighbours differ clearly but stay one family.
    float sr1 = eh21(cell + float2(11.3, 2.9));
    float sr2 = eh21(cell * 1.71 + float2(4.1, 9.2));
    float3 tintWarm  = float3(1.070, 0.990, 0.885);
    float3 tintCool  = float3(0.905, 0.935, 0.960);
    float3 tintBrown = float3(1.080, 0.950, 0.840);
    float3 slabTint = lerp(tintWarm, tintCool, smoothstep(0.42, 0.92, sr2));
    slabTint = lerp(slabTint, tintBrown, 0.40 * smoothstep(0.55, 0.95, sr1));
    slabTint *= lerp(0.78, 1.15, sr1);
    float3 alb = rock * slabTint;

    // weathering: broad smoke / damp mottling, faint pale mineral veins, pits
    float mot = efbm(q * 2.9 + float2(4.7, 9.1));
    alb *= 0.78 + 0.44 * mot;
    float veinN = evn(float2(q.x * 3.1 + q.y * 2.3, q.y * 8.4 - q.x * 2.7) + float2(4.2, 7.7));
    float vein = smoothstep(0.86, 0.995, 1.0 - abs(2.0 * veinN - 1.0));
    alb = lerp(alb, alb * 1.24 + float3(0.016, 0.015, 0.013), vein * 0.42);
    float pits = smoothstep(0.74, 0.90, evn(q * 73.0 + float2(3.3, 7.1)))
               + smoothstep(0.82, 0.93, evn(q * 127.0 + float2(1.7, 4.4))) * 0.6;
    alb *= 1.0 - 0.24 * saturate(pits);
    alb *= 0.90 + 0.18 * evn(q * 211.0 + float2(5.1, 2.2));

    // ---- joints: packed dark dirt, chipped and worn arrises ------------------
    float chipN = evn(q * 43.0 + float2(2.1, 8.3)) * 0.6 + evn(q * 97.0 + float2(7.9, 1.1)) * 0.4;
    float worn = arris * smoothstep(0.42, 0.72, chipN);           // fresh lighter stone on chipped edges
    float3 grout = float3(0.100, 0.085, 0.069) * (0.72 + 0.56 * evn(q * 170.0 + 3.7));
    alb = lerp(alb, alb * 1.16 + float3(0.013, 0.011, 0.008), worn * 0.72);
    alb = lerp(alb, alb * 0.80, arris * (1.0 - worn) * 0.40);     // dirt gathers just before the joint
    alb = lerp(alb, grout, groove * 0.94);

    // ---- shading normal: rock relief + rounded slab arrises -------------------
    float3 nm = gEnvRockN.Sample(gSamp, uv1).xyz * 2.0 - 1.0;
    nm.xy *= 0.90;
    float sxDir = (lx < 0.5 * wCell) ? -1.0 : 1.0;
    float szDir = (rz < 0.5) ? -1.0 : 1.0;
    float bxBevel = (1.0 - groove) * (1.0 - smoothstep(0.006, 0.024, dx));
    float bzBevel = (1.0 - groove) * (1.0 - smoothstep(0.006, 0.024, dz));
    float3 N = normalize(float3(sxDir * bxBevel * 0.80 + nm.x * 0.62,
                                1.0,
                                szDir * bzBevel * 0.72 + nm.y * 0.62));

    float rr = gEnvRockR.Sample(gSamp, uv1).r;
    float rough = 0.70 + 0.20 * rr + 0.04 * arris - 0.10 * worn;
    rough = lerp(rough, 0.96, groove);
    float aoT = gEnvRockAO.Sample(gSamp, uv1).r;
    float ao = (0.55 + 0.45 * aoT) * lerp(0.44, 1.0, smoothstep(0.003, 0.042, dJoint));
    ao *= 1.0 - 0.22 * saturate(pits);

    // ---- contact / soot occlusion ---------------------------------------------
    // wall base: the floor is never equally bright right up against the facade
    // the wall plane is E_ZF everywhere except inside the firewood bay, where
    // the floor runs back to the niche wall at E_NICHE_ZB
    float inBay = smoothstep(E_NICHE_X0 - 0.006, E_NICHE_X0 + 0.006, q.x)
                * (1.0 - smoothstep(E_NICHE_X1 - 0.006, E_NICHE_X1 + 0.006, q.x));
    float wallPlaneZ = lerp(E_ZF, E_NICHE_ZB, inBay);
    float wallD = max(q.y - wallPlaneZ, 0.0);
    float wallOcc = 1.0 - smoothstep(0.0, 0.16, wallD + 0.035 * (efbm(q * 19.0 + 2.3) - 0.5));
    ao *= 1.0 - 0.36 * wallOcc;
    alb *= 1.0 - 0.12 * wallOcc;

    // hearth opening: warm soot-darkened apron in front of the firebox
    float openX = 1.0 - smoothstep(0.30, 0.60, abs(q.x));
    float stain = openX * exp(-max(q.y - E_ZF, 0.0) / 0.21);
    float sn = evn(q * 31.0 + float2(3.1, 8.7));
    alb = lerp(alb, alb * float3(0.62, 0.60, 0.60) + float3(0.008, 0.007, 0.006), saturate(stain * (0.45 + 0.35 * sn)));

    // [wood niche] The recessed floor of the arched wood niche.  No
    // cabinet stands here any more: no deck shadow, no foot-block contact
    // rings.  The same hand-cut flagstones simply continue into the recess,
    // where the brick jambs, the three thick shelf slabs and the arched soffit
    // trap the light.  Depth AO + a blocked-key factor darken the flags toward
    // the back wall and the two jambs; the mouth keeps the room-flagstone look.
    float bay = inBay * step(q.y, E_ZF);                               // 1 on the recessed floor only
    float bayDepth = saturate((q.y - E_NICHE_ZB) / (E_ZF - E_NICHE_ZB)); // 0 back .. 1 mouth
    float bayAO = lerp(0.38, 0.92, smoothstep(0.0, 0.64, bayDepth));
    bayAO *= lerp(0.60, 1.0, smoothstep(0.0, 0.090, min(q.x - E_NICHE_X0, E_NICHE_X1 - q.x)));
    // the first shelf hangs 14.5 cm above the floor: the strip of flags below
    // and just in front of its slab is in its soft shadow
    float shelfShade = bay * lerp(0.80, 1.0, smoothstep(0.0, 0.60, bayDepth));
    ao *= lerp(1.0, bayAO, bay);
    alb *= lerp(1.0, lerp(0.68, 1.0, smoothstep(0.0, 0.72, bayDepth)), bay);
    ao *= lerp(1.0, shelfShade, bay);

    // Contact occlusion must bite on the directional key light as well, not only
    // on ambient: the hearth wall base and the darkened recess floor.
    float directOcc = lerp(0.40, 1.0, smoothstep(0.002, 0.036, dJoint));
    directOcc *= 1.0 - 0.26 * wallOcc;
    directOcc *= lerp(1.0, lerp(0.24, 0.95, smoothstep(0.0, 0.70, bayDepth)), bay);

    s.albedo = max(alb, 0.0);
    s.N = N;
    s.rough = rough;
    s.ao = saturate(ao);
    s.emission = float3(0.0, 0.0, 0.0);
    s.region = 1;
    s.sheen = 0.10 * (1.0 - groove) * lerp(1.0, 0.72, bay);
    s.occDirect = saturate(directOcc);
    return s;
}

// Firebox hearth: soot-darkened refractory flags in a small running bond, pale
// ash dust settled into the joints and toward the back wall.  Only the strips
// not covered by the ash bed are visible, but they carry the natural transition
// at the ragged ash edge instead of the old glossy blue-dark plane.
EnvSurf envFireboxFloor(float3 p) {
    EnvSurf s;
    float2 q = p.xz;
    const float tileW = 0.236;
    const float tileH = 0.118;
    float fz = q.y / tileH + 0.29;
    float row = floor(fz);
    float rz = frac(fz);
    float u = q.x / tileW + 0.5 * frac(row * 0.5) + 7.31 * frac(row * 0.317);
    float col = floor(u);
    float rx = frac(u);
    float dx = min(rx, 1.0 - rx) * tileW;
    float dz = min(rz, 1.0 - rz) * tileH;
    float dj = min(dx, dz);
    float seam = 1.0 - smoothstep(0.0020, 0.0045, dj);
    float2 cell = float2(col, row);
    float r1 = eh21(cell + float2(3.7, 8.1));

    float2 uv = q / 0.55 + float2(0.19, 0.43);
    float3 rock = envSrgbToLinear(gEnvRockD.Sample(gSamp, uv).rgb);
    float rl = dot(rock, float3(0.2126, 0.7152, 0.0722));
    float3 alb = rock * float3(1.07, 0.96, 0.86) * lerp(0.68, 1.06, r1) * 0.95;
    // heavy soot veil toward the back and the side cheeks, thinning at the lip
    float soot = saturate(0.46 + 0.50 * smoothstep(0.10, -0.28, q.y)
                        + 0.30 * (efbm(q * 9.0 + float2(3.1, 7.3)) - 0.5)
                        + 0.35 * smoothstep(0.30, 0.45, abs(q.x)));
    alb = lerp(alb, float3(0.050, 0.042, 0.035) * (0.7 + 5.0 * rl), soot * 0.72);
    // ash dust settles in joints and on the back tiles, powdering them pale grey
    float dust = saturate(0.55 * seam + 0.72 * (1.0 - smoothstep(0.0, 0.20, q.y + 0.30))
                        * (0.45 + 0.55 * efbm(q * 15.0 + 4.1)));
    dust *= 0.75 + 0.25 * evn(q * 90.0 + 2.2);
    float3 dustCol = float3(0.30, 0.285, 0.26) * (0.72 + 0.34 * r1);
    alb = lerp(alb, dustCol, dust * 0.78);
    alb = lerp(alb, float3(0.030, 0.027, 0.024), seam * 0.80);

    float3 nm = gEnvRockN.Sample(gSamp, uv).xyz * 2.0 - 1.0;
    nm.xy *= 0.8;
    float sxDir = (rx < 0.5) ? -1.0 : 1.0;
    float szDir = (rz < 0.5) ? -1.0 : 1.0;
    float bxB = (1.0 - seam) * (1.0 - smoothstep(0.003, 0.015, dx));
    float bzB = (1.0 - seam) * (1.0 - smoothstep(0.003, 0.015, dz));
    s.N = normalize(float3(sxDir * bxB * 0.70 + nm.x * 0.55, 1.0, szDir * bzB * 0.65 + nm.y * 0.55));
    float rr = gEnvRockR.Sample(gSamp, uv).r;
    s.rough = lerp(0.72 + 0.20 * rr, 0.95, saturate(max(seam, dust * 0.7)));
    float aoT = gEnvRockAO.Sample(gSamp, uv).r;
    float ao = (0.58 + 0.42 * aoT) * lerp(0.42, 1.0, smoothstep(0.002, 0.030, dj));
    ao *= lerp(0.70, 1.0, smoothstep(0.0, 0.12, min(abs(q.x), 0.465 - abs(q.x))));
    s.albedo = alb;
    s.ao = saturate(ao);
    s.emission = float3(0.0, 0.0, 0.0);
    s.region = 0;
    s.sheen = 0.10 * (1.0 - seam) * (1.0 - dust);
    s.occDirect = 1.0;
    return s;
}

// Granular charcoal fragments: three scales of jittered, elongated rounded
// cells give crisp 2-30 mm char crumbs / clinker flakes instead of blurred
// noise blobs.  Returned 0..1 is the coverage mask.
float envCharChunks(float2 q) {
    float acc = 0.0;
    for (int k = 0; k < 3; k++) {
        float sc = (k == 0) ? 21.0 : ((k == 1) ? 43.0 : 86.0);
        float2 an = (k == 0) ? float2(1.00, 1.32) : ((k == 1) ? float2(1.20, 1.65) : float2(1.05, 1.25));
        float2 g = q * sc * an + float2(17.3 + 11.1 * (float)k, 5.9 - 3.7 * (float)k);
        float2 id = floor(g);
        float2 f = frac(g) - 0.5;
        float r1 = eh21(id + float2(3.1, 7.7));
        float r2 = eh21(id + float2(11.4, 1.3));
        float r3 = eh21(id + float2(5.8, 19.2));
        float2 off = (float2(r1, r2) - 0.5) * 0.52;
        float rad = lerp(0.10, 0.34, r3 * r3);
        float d = length((f - off) * float2(1.0, 1.15 + 0.55 * r1));
        float present = step((k == 0) ? 0.60 : ((k == 1) ? 0.66 : 0.78), r1 * 0.38 + r2 * 0.62);
        acc = max(acc, smoothstep(rad, rad * 0.52, d) * present);
    }
    return acc;
}

// fine-powder micro relief (0..1): three grain octaves with slightly different
// x/z frequencies so powder reads as irregular grains, not a checker pattern.
float envAshPowder(float2 q) {
    float a = evn(q * float2(83.0, 97.0) + float2(3.7, 8.1));
    float b = evn(q * float2(171.0, 149.0) + float2(9.2, 2.4));
    float c = evn(q * float2(333.0, 301.0) + float2(1.3, 6.6));
    return a * 0.42 + b * 0.34 + c * 0.24;
}

// -----------------------------------------------------------------------------
// Outer entry
// -----------------------------------------------------------------------------
float4 ENV_PS_NAME(BgOut i) : SV_Target {
    float2 ndc = float2(2.0, -2.0) * (i.pos.xy / gRes.xy) + float2(-1.0, 1.0);
    float4 hw = mul(float4(ndc, 1.0, 1.0), gInvViewProj);
    float3 farP = hw.xyz / hw.w;
    float3 ro = gCamPos.xyz;
    float3 rd = normalize(farP - ro);
    float time = gParams.x;
    float exposure = max(gParams.z, 0.01);
    float fire = max(gMisc.w, 0.0);
    float flick = 0.90 + 0.055 * sin(time * 9.7 + 1.3) + 0.035 * sin(time * 23.1 + 0.4) + 0.02 * sin(time * 3.3);

    EnvHit hit = envTrace(ro, rd);
    float3 V = -rd;
    float3 col = float3(0.004, 0.004, 0.005);

    if (hit.kind != K_NONE) {
        float3 p = hit.p;
        EnvSurf s;
        s.region = 0; s.emission = float3(0.0, 0.0, 0.0); s.albedo = float3(0.1, 0.1, 0.1); s.N = hit.n; s.rough = 0.8; s.ao = 1.0; s.sheen = 0.0; s.occDirect = 1.0;
        float bounceMask = 0.0;   // exterior surfaces that see the contact lights (hearth, soffit, lip)
        float ashLift = 0.0;      // 1 on the open ash bed / firebox hearth: extra soft aperture fill

        float3 skyAmb = float3(0.30, 0.35, 0.45) * 0.26;
        float3 gndAmb = float3(0.26, 0.18, 0.12) * 0.22;

        if (hit.kind == K_FACADE) {
            float2 uv = float2(p.x / E_TILEU + 0.37, p.y / E_TILEV + 0.61);
            float dOpen = envOpeningDist(p.x, p.y);
            // [wood niche] dressed-stone archivolt around the arched niche
            float dN = envNicheDist(p.x, p.y);
            if (dN < E_NICHE_RING) {
                s = envNicheSurround(p, dN);
                bounceMask = 0.20;                   // a soft warm lip from the fire
            } else {
                float n1 = efbm(float2(p.x * 7.0, p.y * 3.0) + float2(2.3, 5.1));
                float grimeEdge = exp(-dOpen / 0.085);
                // damp/dirt halo where the brick meets the stone surround
                float ringHalo = exp(-(dN - E_NICHE_RING) / 0.050);
                float soot = saturate(0.62 * grimeEdge + 0.40 * smoothstep(0.50, 0.82, n1) * smoothstep(0.45, 0.62, p.y) * (1.0 - smoothstep(0.0, 0.10, dOpen))
                                    + 0.20 * ringHalo * smoothstep(0.25, 0.72, n1 + 0.22));
                float dust = 0.20 * smoothstep(0.55, 0.8, efbm(p.xy * 11.0 + 7.3)) * smoothstep(0.662, 0.640, p.y);
                // contact AO: under the mantel overhang, beside the opening edge, under corbels
                float under = (p.y < 0.582) ? exp(-(0.582 - p.y) / 0.032) : 0.0;
                float ao = 1.0 - 0.60 * under - 0.38 * exp(-dOpen / 0.026);
                ao -= 0.30 * exp(-abs(abs(p.x) - 0.526) / 0.075) * smoothstep(0.612, 0.560, p.y) * step(p.y, 0.600);
                ao -= 0.24 * exp(-abs(p.x) / 0.085) * smoothstep(0.622, 0.560, p.y) * step(p.y, 0.612);
                // the proud stone trim casts a narrow contact shadow on the brick
                ao -= 0.26 * exp(-(dN - E_NICHE_RING) / 0.016);
                // [facade] rounded brick arris around the opening: expose fresh clay
                // and bend the shading normal toward the reveal inside a 24 mm band.
                float arris = 1.0 - smoothstep(0.0, 0.024, dOpen);
                float edgeWear = arris * (0.35 + 0.45 * smoothstep(0.30, 0.70, evn(p.xy * 85.0 + 3.7)));
                s = envBrick(uv, float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), soot, dust, saturate(ao), 1.0, edgeWear);
                if (arris > 0.001) {
                    float cxn = clamp(p.x, -E_W, E_W);
                    float ayn = envArchY(cxn);
                    float2 ed2 = float2(p.x - cxn, p.y - min(p.y, ayn));
                    float el = length(ed2);
                    if (el > 1.0e-5) {
                        float2 ed = ed2 / el;
                        s.N = normalize(s.N - (float3(1.0, 0.0, 0.0) * ed.x + float3(0.0, 1.0, 0.0) * ed.y) * (0.82 * pow(arris, 1.5)));
                    }
                }
                // large-scale smoke staining and damp/lichen mottle so the facade is not a clean grid
                float stain = efbm(p.xy * float2(3.6, 3.0) + float2(6.2, 1.4));
                s.albedo *= lerp(0.62, 1.04, smoothstep(0.28, 0.72, stain));
                s.region = 1;
                bounceMask = 0.30 * exp(-dOpen / 0.085) + 0.07 * arris + 0.10 * ringHalo;   // warm lip glow around the opening
            }
        } else if (hit.kind == K_BACK) {
            float2 uv = float2(p.x / E_TILEU + 0.37, p.y / E_TILEV + 0.61);
            float sx = abs(p.x) / E_W;
            float plume = exp(-(p.x * p.x) / (0.30 * 0.30));
            float n1 = efbm(float2(p.x * 7.5, p.y * 2.3) + float2(1.3, 2.1));
            float n2 = efbm(float2(p.x * 24.0, p.y * 11.0) + float2(5.4, 1.2));
            float hSoot = smoothstep(0.050, 0.40, p.y + (n1 - 0.5) * 0.30 + (n2 - 0.5) * 0.07);
            float soot = saturate(hSoot * (0.58 + 0.52 * plume) + 0.32 * smoothstep(0.42, 0.78, n1) * smoothstep(0.025, 0.20, p.y));
            float dust = 0.36 * smoothstep(0.52, 0.80, efbm(p.xy * 13.0 + float2(9.1, 3.7))) * smoothstep(0.36, 0.54, p.y);
            float dxs = E_W - abs(p.x);
            float dys = min(p.y, envArchY(p.x) - p.y);
            float ao = lerp(0.50, 1.0, smoothstep(0.0, 0.15, min(dxs, dys)));
            s = envBrick(uv, float3(0.0, 0.0, 1.0), float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), soot, dust, ao, 0.80, 0.0);
            s.sheen *= 0.30 + 0.70 * smoothstep(0.36, 0.70, efbm(p.xy * float2(9.0, 6.0) + float2(4.3, 1.7)));
        } else if (hit.kind == K_SIDE) {
            float side = (p.x > 0.0) ? 1.0 : 0.0;
            float along = E_ZF - p.z;                                   // metres back from the facade
            // [facade] continuous bond around the jamb: the facade's UV frame is
            // extended into the reveal along depth and the SAME V course origin is used,
            // so every horizontal mortar course meets the front wall exactly.
            float2 uv = float2((side > 0.5 ? E_W : -E_W) / E_TILEU + 0.37 + (side > 0.5 ? along : -along) / E_TILEU,
                               p.y / E_TILEV + 0.61);
            float depth = saturate((p.z - E_ZB) / (E_ZF - E_ZB));      // 0 back .. 1 front
            float n1 = efbm(float2(p.z * 8.5, p.y * 2.2) + float2(4.7 + 3.0 * side, 1.9));
            float n2 = efbm(float2(p.z * 25.0, p.y * 12.0) + float2(2.2, 7.1));
            float hSoot = smoothstep(0.075, 0.40, p.y + (n1 - 0.5) * 0.26 + (n2 - 0.5) * 0.06);
            float soot = saturate(hSoot * lerp(1.25, 0.58, depth) + 0.32 * smoothstep(0.44, 0.80, n1) * smoothstep(0.03, 0.20, p.y));
            soot = saturate(soot + 0.30 * smoothstep(0.32, 0.43, p.y));
            float dust = 0.20 * smoothstep(0.55, 0.82, efbm(p.zy * 15.0 + 3.9)) * smoothstep(0.30, 0.42, p.y);
            float ao = lerp(0.46, 1.0, smoothstep(0.0, 0.17, min(p.y, p.z - E_ZB)));
            ao *= lerp(0.62, 1.0, smoothstep(0.0, 0.10, E_SPRING - p.y + 0.05));
            float arrisF = 1.0 - smoothstep(0.0, 0.022, along);
            float sideWear = arrisF * (0.5 + 0.5 * smoothstep(0.30, 0.70, evn(p.zy * 90.0 + 1.9)));
            s = envBrick(uv, hit.n, float3(0.0, 0.0, 1.0), float3(0.0, 1.0, 0.0), soot, dust, ao, 0.82, sideWear);
            if (arrisF > 0.001) s.N = normalize(s.N + float3(0.0, 0.0, 1.0) * (1.0 * pow(arrisF, 1.5)));
            s.sheen *= 0.30 + 0.70 * smoothstep(0.36, 0.70, efbm(p.zy * float2(9.0, 6.0) + float2(1.9, 5.3)));
        } else if (hit.kind == K_VAULT) {
            float sn = clamp(p.x / E_RARCH, -0.999, 0.999);
            float ang = asin(sn);
            float arc = E_RARCH * ang;
            // barrel vault laid in courses around the arc: u runs along the firebox
            // depth (z), v follows the arc, so bricks read as rings, not stretched wood.
            float2 uv = float2(p.z / E_TILEU + 0.44, arc / E_TILEV + 0.18);
            float3 T = float3(0.0, 0.0, 1.0);
            float3 B = float3(cos(ang), -sin(ang), 0.0);
            float depth = saturate((p.z - E_ZB) / (E_ZF - E_ZB));
            float plume = exp(-(p.x * p.x) / (0.34 * 0.34));
            float n1 = efbm(float2(p.x * 8.0, p.z * 6.0) + float2(7.3, 1.1));
            float n2 = efbm(float2(p.x * 26.0, p.z * 20.0) + float2(2.4, 6.6));
            float soot = saturate(0.68 + 0.28 * plume + 0.28 * n1 - 0.22 * smoothstep(0.25, 0.50, p.z) + 0.10 * (n2 - 0.54));
            soot = lerp(soot, soot * 0.72, smoothstep(0.44, 0.50, p.y) * 0.6);
            float dust = 0.40 * smoothstep(0.48, 0.78, efbm(float2(p.x * 15.0, p.z * 12.0) + float2(5.5, 9.2))) * (0.35 + 0.65 * plume);
            float ao = lerp(0.38, 1.0, smoothstep(0.0, 0.22, min(p.z - E_ZB, p.y - E_SPRING + 0.10)));
            s = envBrick(uv, hit.n, T, B, soot, dust, ao, 0.70, 0.0);
            s.sheen *= 0.40 + 0.60 * smoothstep(0.36, 0.70, efbm(p.xz * float2(10.0, 8.0) + float2(3.3, 8.4)));
        } else if (hit.kind == K_ASH) {
            // ---- volumetric ash bed: varied mineral powder over charred ground ----
            float2 q = p.xz;
            const float3 T = float3(1.0, 0.0, 0.0), B = float3(0.0, 0.0, 1.0);
            const float eN = 0.0022;
            float hX = envAshHeight(q + float2(eN, 0.0)) - envAshHeight(q - float2(eN, 0.0));
            float hZ = envAshHeight(q + float2(0.0, eN)) - envAshHeight(q - float2(0.0, eN));
            float3 Nm = normalize(float3(-hX / (2.0 * eN), 1.0, -hZ / (2.0 * eN)));
            float m = envAshMask(q);
            float hVal = envAshHeight(q);
            float maturity = saturate(gFireC.w);       // 0 fresh .. 1 fully converted

            // ---- material masks ----------------------------------------------------
            float lumps = envLumps(q);
            float crumbs = envCrumbs(q);
            float chunks = envCharChunks(q);
            float powder = envAshPowder(q);
            float bigChar = smoothstep(0.36, 0.60, efbm(q * 12.0 + float2(3.3, 8.4)) + 0.12 * (hVal / 0.08));
            // broad fly-ash drifts + finer wind/heat ribbons dragged across them
            float driftA = efbm(q * 6.4 + float2(17.1, 4.8));
            float driftB = efbm(float2(q.x * 12.0 + q.y * 2.4, q.y * 6.4 - q.x * 0.64) + float2(3.3, 9.7));
            float ribbonN = evn(float2(q.x * 16.0 + 2.2 * evn(q * 5.3 + 1.7), q.y * 58.0 + 1.6 * evn(q * 7.9 + 4.3)) + 3.1);
            float ribbons = smoothstep(0.60, 0.84, ribbonN);
            float edgeBias = smoothstep(0.20, 0.56, length((q - float2(0.0, -0.07)) * float2(1.0, 1.1)));
            float paleCore = 0.66 * driftA + 0.34 * driftB + 0.10 * edgeBias + 0.06 * (1.0 - hVal / 0.08) + 0.10 * maturity;
            float paleLo = lerp(0.50, 0.40, maturity);
            float pale = saturate(smoothstep(paleLo, paleLo + 0.23, paleCore));
            pale = max(pale, 0.80 * ribbons * (1.0 - 0.55 * lumps));
            pale *= 1.0 - 0.70 * lumps * (1.0 - 0.30 * maturity);
            pale *= 1.0 - 0.58 * chunks;
            pale = saturate(pale);

            // ---- colour: mineral powder gradients over charred ground --------------
            float3 ashRaw = envSrgbToLinear(gEnvAshD.Sample(gSamp, q * float2(2.8, 2.5) + float2(0.11, 0.43)).rgb);
            float ashL = dot(ashRaw, float3(0.2126, 0.7152, 0.0722));
            float3 sandRaw = envSrgbToLinear(gEnvSandD.Sample(gSamp, q * float2(3.9, 3.2) + float2(0.57, 0.19)).rgb);
            float sandL = dot(sandRaw, float3(0.2126, 0.7152, 0.0722));
            float detAsh = saturate(ashL / 0.13);
            float detSand = saturate(sandL / 0.318);
            // warm neutral mineral greys (dry wood ash is pale); the maps modulate
            float3 powderPale = float3(0.435, 0.412, 0.372) * (0.72 + 0.30 * detSand + 0.15 * detAsh);
            float3 powderMid  = float3(0.275, 0.255, 0.222) * (0.74 + 0.28 * detAsh + 0.12 * detSand);
            float3 powderDark = float3(0.112, 0.103, 0.092) * (0.70 + 0.55 * detAsh);
            float damp = smoothstep(0.34, 0.70, efbm(q * 3.7 + float2(5.1, 9.2)));
            float3 alb = lerp(powderMid, powderPale, pale);
            alb = lerp(alb, powderDark, damp * (1.0 - 0.62 * pale) * 0.62);
            // soot streaks dragged through the powder
            float sootStreak = smoothstep(0.52, 0.82, evn(float2(q.x * 29.0 + q.y * 4.0, q.y * 7.0 - q.x * 2.0) + float2(6.1, 2.3)));
            alb = lerp(alb, powderDark * 0.62, sootStreak * (1.0 - pale) * 0.50);
            // dark porous char: coarse lumps, crisp cell fragments, fine crumbs
            float3 charCol = float3(0.040, 0.038, 0.036) * (0.62 + 0.75 * powder);
            alb = lerp(alb, charCol, saturate(chunks * 0.94));
            alb = lerp(alb, charCol * 1.10, lumps * (0.82 - 0.22 * maturity));
            float crumbFine = smoothstep(0.70, 0.86, powder);
            alb = lerp(alb, alb * 0.52, crumbFine * (1.0 - 0.35 * pale) * 0.65);
            alb = lerp(alb, alb * 0.50, bigChar * (1.0 - pale) * 0.55);
            // grain-to-grain tonal scatter and a few bright mineral flecks on top
            float grit = evn(q * float2(437.0, 471.0) + float2(5.7, 1.9)) * evn(q * float2(913.0, 887.0) + float2(2.3, 8.4));
            alb *= 0.82 + 0.24 * powder + 0.12 * evn(q * 510.0 + 8.1) + 0.24 * grit;
            alb = lerp(alb, powderPale * 1.04, smoothstep(0.80, 0.93, evn(q * 233.0 + float2(8.1, 2.3))) * 0.30);

            // ---- micro relief: powder grains + proud charcoal fragments -------------
            const float eP = 0.0016;
            float pX = envAshPowder(q + float2(eP, 0.0)) - envAshPowder(q - float2(eP, 0.0));
            float pZ = envAshPowder(q + float2(0.0, eP)) - envAshPowder(q - float2(0.0, eP));
            const float eC = 0.0012;
            float cX = envCharChunks(q + float2(eC, 0.0)) - envCharChunks(q - float2(eC, 0.0));
            float cZ = envCharChunks(q + float2(0.0, eC)) - envCharChunks(q - float2(0.0, eC));
            float chunkVis = min(chunks * 1.5, 1.0);
            float grainAmp = 0.55 * (1.0 - 0.55 * chunkVis - 0.35 * lumps);
            float3 nMicro = float3(-pX / (2.0 * eP) * 0.0072 * grainAmp, 1.0, -pZ / (2.0 * eP) * 0.0072 * grainAmp);
            float3 nChunk = float3(-cX / (2.0 * eC) * 0.0026, 0.0, -cZ / (2.0 * eC) * 0.0026);
            float3 Nfull = normalize(Nm + nMicro + nChunk);
            float3 nAsh = gEnvAshN.Sample(gSamp, q * float2(2.8, 2.5) + float2(0.11, 0.43)).xyz * 2.0 - 1.0;
            float3 nSand = gEnvSandN.Sample(gSamp, q * float2(3.9, 3.2) + float2(0.57, 0.19)).xyz * 2.0 - 1.0;
            float3 nd = lerp(nAsh, nSand, pale * 0.46) * 0.70 * (1.0 - 0.45 * chunkVis - 0.20 * lumps);
            Nfull = normalize(Nfull + T * nd.x + B * nd.y);

            float rough = lerp(0.925, 0.955, pale);
            rough = lerp(rough, 0.86, saturate(lumps + chunkVis) * 0.55);
            rough = saturate(rough + 0.05 * (gEnvAshR.Sample(gSamp, q * 2.8 + float2(0.11, 0.43)).r - 0.30));
            // glossy carbon flecks catch the fire; dry powder stays matte
            float sheen = saturate(lumps * 0.62 + chunkVis * 0.55 + crumbs * 0.18) * (0.40 + 0.60 * (1.0 - pale));
            // local cavity AO from height-field curvature + self-shadow of grains
            const float aoR = 0.012;
            float hAvg = 0.25 * (envAshHeight(q + float2(aoR, 0.0)) + envAshHeight(q - float2(aoR, 0.0))
                               + envAshHeight(q + float2(0.0, aoR)) + envAshHeight(q - float2(0.0, aoR)));
            float conc = max(hAvg - hVal, 0.0);
            float ao = saturate(1.0 - 14.0 * conc) * lerp(0.66, 1.0, smoothstep(0.0, 0.10, m));
            ao *= 0.80 + 0.20 * smoothstep(0.15, 0.55, powder);
            ao *= 1.0 - 0.30 * chunks * (1.0 - 0.40 * pale);
            ao *= 1.0 - 0.16 * crumbFine;

            // ---- blend into the hearth floor where the powder thins out -----------
            // (outside the facade line the spill lies on the room flagstones and is
            // lit by the room/key rig; inside it lies on the firebox hearth)
            float inRoom = (p.z >= E_ZF - 0.0005) ? 1.0 : 0.0;
            EnvSurf base;
            if (inRoom > 0.5) base = envRoomFloor(p); else base = envFireboxFloor(p);
            float eb = smoothstep(0.0, 0.34, m);
            alb *= lerp(1.0, 0.86, inRoom);          // thin dust film over the room flagstones
            s.albedo = lerp(base.albedo, alb, eb);
            s.N = normalize(lerp(base.N, Nfull, eb));
            s.rough = lerp(base.rough, rough, eb);
            s.ao = lerp(base.ao, saturate(ao), eb);
            s.sheen = lerp(base.sheen, sheen, eb);
            s.occDirect = base.occDirect;
            s.region = (inRoom > 0.5) ? 1 : 0;
            bounceMask = (inRoom > 0.5) ? 1.0 : 0.45;
            if (inRoom < 0.5) ashLift = 1.0;

            // embers: glowing fissures and hot cores (only with a fire budget);
            // late burn: embers sink under the growing pale ash and cool to deep red
            float fi = saturate(fire) * (0.80 + 0.20 * maturity) * (1.0 - 0.30 * smoothstep(0.82, 1.0, maturity));
            if (fi > 0.001) {
                float2 qc = (q - float2(0.0, -0.075)) * float2(1.0, 1.15);
                float core = exp(-dot(qc, qc) / (0.165 * 0.165));
                float ridgeA = 1.0 - abs(2.0 * evn(q * 34.0 + float2(4.3, 8.1)) - 1.0);
                float ridgeB = 1.0 - abs(2.0 * evn(q * 18.0 + float2(11.7, 2.9)) - 1.0);
                float fissure = smoothstep(0.80, 0.985, ridgeA) * smoothstep(0.42, 0.80, ridgeB);
                float hotN = smoothstep(0.40, 0.80, efbm(q * 26.0 + float2(3.1, 7.7)));
                float hot = core * (0.22 * hotN + 1.10 * fissure * (0.5 + 0.5 * hotN));
                hot *= (1.0 - 0.72 * pale) * (1.0 - 0.40 * lumps);
                float pulse = 0.80 + 0.20 * sin(time * 2.3 + q.x * 31.0 + q.y * 17.0) * sin(time * 1.1 + q.y * 41.0);
                float3 emberCol = lerp(float3(1.0, 0.13, 0.015), float3(1.0, 0.42, 0.10), saturate(hot * 1.2 * (1.0 - 0.55 * maturity)));
                s.emission = emberCol * hot * pulse * fi * 2.6 * eb;
            }
        } else if (hit.kind == K_HEARTH) {
            // ---- flat y = 0 floor: room flagstones everywhere except the firebox hearth ----
            bool fireboxFloor = (p.z < E_ZF - 0.0005)
                             && !(p.x > E_NICHE_X0 && p.x < E_NICHE_X1 && p.z > E_NICHE_ZB - 0.002);
            if (!fireboxFloor) {
                s = envRoomFloor(p);
                bounceMask = 1.0;
            } else {
                s = envFireboxFloor(p);
                bounceMask = 0.45;
                ashLift = 1.0;
            }
        } else if (hit.kind == K_NICHE) {
            // ---- [wood niche] brick lining of the arched firewood recess ----
            // Back wall: running bond in the facade's own UV frame (courses and
            // brick columns continue straight through the opening).  Jambs: the
            // same V course origin wraps around the corner.  The segmental soffit
            // is laid in radial rings around the arch, like a brick jack arch.
            float3 Ng = hit.n;
            float lat = efbm(float2(p.z * 9.0 + 2.1, p.y * 5.0 + 1.3));
            if (Ng.z > 0.5) {
                float2 uv = float2(p.x / E_TILEU + 0.37, p.y / E_TILEV + 0.61);
                // aged, smoky brick: soot gathers toward the arch and in the damp lower corners
                float soot = saturate(0.40 + 0.24 * (lat - 0.45) + 0.16 * efbm(p.xy * 17.0 + float2(3.1, 6.7))
                                      + 0.20 * smoothstep(0.34, 0.57, p.y));
                float dust = 0.17 * smoothstep(0.45, 0.80, efbm(p.xy * 12.0 + 5.3)) * (1.0 - smoothstep(0.06, 0.30, p.y));
                float ex = min(p.x - E_NICHE_X0, E_NICHE_X1 - p.x);
                float ay = envNicheArchY(clamp(p.x, E_NICHE_X0, E_NICHE_X1));
                float ey = max(ay - p.y, 0.0);
                // corner AO: dark where the back wall meets the jambs, the floor and the arch
                float ao = lerp(0.48, 1.0, smoothstep(0.0, 0.20, min(ex, ey + 0.03)));
                ao *= 0.76 + 0.24 * smoothstep(0.0, 0.30, p.y);
                s = envBrick(uv, Ng, float3(1.0, 0.0, 0.0), float3(0.0, 1.0, 0.0), soot, dust, ao, 0.85, 0.0);
            } else if (Ng.y < 0.0) {
                // segmental barrel soffit: bricks laid as radial rings around the arch
                float sn = clamp((p.x - E_NICHE_CX) / E_NICHE_R, -0.999, 0.999);
                float ang = asin(sn);
                float arc = E_NICHE_R * ang;
                float2 uv = float2(p.z / E_TILEU + 0.44, arc / E_TILEV + 0.18);
                float3 T = float3(0.0, 0.0, 1.0);
                float3 B = float3(cos(ang), -sin(ang), 0.0);
                float depth = saturate((p.z - E_NICHE_ZB) / (E_ZF - E_NICHE_ZB));
                float soot = saturate(0.34 + 0.22 * (lat - 0.45) + 0.16 * smoothstep(0.50, 0.10, depth));
                float dust = 0.18 * smoothstep(0.48, 0.80, efbm(float2(p.x * 15.0, p.z * 12.0) + float2(5.5, 9.2))) * depth;
                // dark in the springline corners and against the back wall; the mouth catches fill
                float ao = lerp(0.42, 1.0, smoothstep(0.0, 0.26, p.z - E_NICHE_ZB));
                ao *= lerp(0.64, 1.0, smoothstep(0.0, 0.075, p.y - E_NICHE_SPRING + 0.012));
                s = envBrick(uv, Ng, T, B, soot, dust, ao, 0.74, 0.0);
            } else {
                // brick jamb reveals: x = X0 (normal +x) or x = X1 (normal -x).
                // u continues the facade's U coordinate round the corner with depth:
                // right jamb (normal -x) runs toward smaller x, left jamb toward larger x.
                float xj = (Ng.x > 0.0) ? E_NICHE_X0 : E_NICHE_X1;
                float along = E_ZF - p.z;
                float2 uv = float2(xj / E_TILEU + 0.37 + ((Ng.x > 0.0) ? along : -along) / E_TILEU,
                                   p.y / E_TILEV + 0.61);
                float3 T = (Ng.x > 0.0) ? float3(0.0, 0.0, -1.0) : float3(0.0, 0.0, 1.0);
                float soot = saturate(0.30 + 0.22 * (lat - 0.45) + 0.14 * efbm(p.zy * 15.0 + 7.1)
                                      + 0.16 * smoothstep(0.34, 0.55, p.y));
                float dust = 0.14 * smoothstep(0.50, 0.80, efbm(p.zy * 13.0 + 1.9)) * (1.0 - smoothstep(0.05, 0.24, p.y));
                // dark at the floor, the back corner and under the springing of the arch
                float ao = lerp(0.46, 1.0, smoothstep(0.0, 0.11, p.y));
                ao *= lerp(0.55, 1.0, smoothstep(0.0, 0.30, p.z - E_NICHE_ZB));
                ao *= lerp(0.68, 1.0, smoothstep(0.0, 0.09, E_NICHE_SPRING - p.y + 0.05));
                // worn arris where the reveal brick turns out to the stone archivolt
                float arrisF = 1.0 - smoothstep(0.0, 0.022, along);
                float sideWear = arrisF * (0.5 + 0.5 * smoothstep(0.30, 0.70, evn(p.zy * 90.0 + 1.9)));
                s = envBrick(uv, Ng, T, float3(0.0, 1.0, 0.0), soot, dust, ao, 0.82, sideWear);
                if (arrisF > 0.001) s.N = normalize(s.N + float3(0.0, 0.0, 1.0) * (0.85 * pow(arrisF, 1.5)));
            }
            s.region = 0;       // interior shading: dim cool fill from the mouth + warm fire bounce
            s.occDirect = 1.0;
            bounceMask = 0.0;
        } else if (hit.kind == K_STONE) {
            // ---- mantel shelf, keystone, corbels: dressed limestone --------------
            float3 Ng = hit.n;
            if (p.z < -0.01) {
                // [wood niche] carved stone corbels carrying the timber shelves.
                // Dusty dressed limestone echoing the mantel, seen in half-shade: the
                // exterior rig is attenuated by occDirect (darker toward the back wall,
                // brighter at the shelf-front capital), and the fire spill still reaches
                // the bracket fronts.  Top faces are covered by the shelf above them.
                float underC = saturate(-Ng.y);
                float topC = saturate(Ng.y);
                float sootC = saturate(0.04 + 0.12 * underC + 0.08 * efbm(p.xz * 11.0 + p.y * 7.0));
                float dustC = 0.10 * topC;
                float aoC = lerp(0.62, 1.0, smoothstep(E_NICHE_ZB, E_NICHE_ZB + 0.20, p.z));
                // narrow contact shadow where each block meets the back wall
                aoC *= lerp(0.82, 1.0, smoothstep(0.0, 0.05, p.z - E_NICHE_ZB));
                float3 tintC = float3(1.46, 1.36, 1.20);
                s = envStone(p, Ng, 0.38, tintC, sootC, aoC, 1);
                s.albedo = lerp(s.albedo, s.albedo * 0.72 + float3(0.030, 0.028, 0.024), dustC);
                // chisel tooling (kept along the bracket) and lime-bloom wear
                float toolC = evn(float2(p.z * 210.0, p.y * 95.0) + float2(2.1, 5.3)) * 0.60
                            + evn(float2(p.z * 80.0, p.y * 250.0) + 7.1) * 0.40;
                s.albedo *= 0.86 + 0.26 * toolC;
                float wearC = smoothstep(0.40, 0.75, efbm(p.zy * 22.0 + 2.7));
                s.albedo *= 0.88 + 0.24 * wearC;
                s.rough = saturate(s.rough + 0.06 + 0.08 * dustC);
                float cDepth = saturate((p.z - E_NICHE_ZB) / (E_ZF - E_NICHE_ZB));
                s.occDirect = lerp(0.34, 0.82, smoothstep(0.0, 0.80, cDepth));
                bounceMask = 0.30;
            } else {
            float under = saturate(-Ng.y);
            float front = saturate(Ng.z);
            // soot settles on the soffit, under the corbels and in the heat shadow
            // around the arch crown; the lit front faces stay comparatively clean.
            float soot = 0.46 * under;
            soot += 0.24 * exp(-abs(p.y - 0.588) / 0.022) * (p.y < 0.600 ? 1.0 : 0.0);
            soot += 0.34 * exp(-abs(abs(p.x) - 0.526) / 0.060) * smoothstep(0.600, 0.530, p.y) * step(p.y, 0.600);
            soot += 0.30 * exp(-abs(p.x) / 0.085) * smoothstep(0.630, 0.548, p.y) * step(p.y, 0.630);
            soot = saturate(soot) * 0.72;
            float3 tint = float3(1.50, 1.41, 1.28);
            s = envStone(p, Ng, 0.46, tint, soot, 1.0, 1);
            // [facade] dressed-stone blocks: fine dark bed joints along the shelf,
            // per-block tint, chisel tooling and lighter worn arrises.
            float jcell = (p.x + 0.37) / 0.76;
            float jd = abs(frac(jcell + 0.5) - 0.5) * 0.76;               // metres to nearest vertical joint
            float maskK = (abs(p.x) < 0.068 && p.y > 0.555) ? 0.0 : 1.0;   // no seam through the keystone
            float maskC = (abs(abs(p.x) - 0.526) < 0.046 && p.y < 0.598) ? 0.0 : 1.0;
            float joint = (1.0 - smoothstep(0.0010, 0.0042, jd)) * maskK * maskC * (0.55 + 0.45 * front);
            float blockTint = 0.86 + 0.26 * eh21(float2(floor(jcell), 3.7));
            float tool = evn(float2(p.x * 74.0, p.y * 235.0) + float2(2.1, 5.3)) * 0.62
                       + evn(float2(p.x * 175.0, p.y * 92.0) + 7.1) * 0.38;
            s.albedo *= blockTint * (0.86 + 0.26 * tool);
            s.albedo *= 1.0 - 0.70 * joint;
            float wear = smoothstep(0.42, 0.72, efbm(p.xz * 21.0 + p.y * 19.0 + 2.7));
            s.albedo *= 0.86 + 0.26 * wear;
            // worn, raised mouldings read a touch lighter and smoother than the recessed bed
            float raised = saturate(Ng.y * 0.7 + 0.3) * smoothstep(0.612, 0.640, p.y);
            s.albedo *= 1.0 + 0.10 * raised;
            s.rough = saturate(s.rough + 0.08 * under + 0.14 * joint - 0.07 * raised);
            // groove sidewalls tilt the shading normal so the joints catch oblique light
            float jside = sign(frac(jcell + 0.5) - 0.5);
            s.N = normalize(s.N + float3(jside, 0.0, 0.0) * (0.55 * joint * front));
            // only downward-facing stone (mantel soffit / corbel undersides) sees the fire
            // from below; the mantel front and top stay on the room key/fill rig.
            bounceMask = 0.85 * saturate(-Ng.y * 1.6);
            }
        }

        // ---- ash shading needs its true slope normal for lighting ----------------
        // (s.N already carries it for K_ASH)

        // ---- lighting -----------------------------------------------------------
        float3 ambient; float3 lit = float3(0.0, 0.0, 0.0);
        if (s.region == 0) {
            // interior: a dim cool fill leaking in through the opening + warm fire.
            // (ambient key/fill directions are the same as the log pass, the budget
            //  is reduced because this light has to travel into the cavity)
            float hemiW = saturate(0.5 + 0.5 * s.N.y);
            ambient = lerp(gndAmb, skyAmb, hemiW) * 0.34;
            float3 Lfill = normalize(float3(0.06, 0.26, 0.96));
            lit += envLight(s.N, V, Lfill, float3(0.60, 0.66, 0.80) * 0.36, s.albedo, s.rough);
            float3 Lfill2 = normalize(float3(-0.25, 0.55, 0.80));
            lit += envLight(s.N, V, Lfill2, float3(0.55, 0.60, 0.70) * 0.10, s.albedo, s.rough);
#ifdef ENV_CONTACT_BOUNCE
            // [lighting] contact-rooted bounce lights (b3): inverse-square warm
            // diffuse + GGX specular, wet-soot sheen lobe, soft vault/underside bounce,
            // ember rim.  Zero-cost when no roots burn (count = 0).
            {
                float3 fbD, fbS, fbB, fbR;
                // [round64-tune / r2] bounce sees a rougher brick/ash surface (+0.06); dark soot stays matte.
                fbBounceShade(s.N, V, p, s.albedo, min(s.rough + 0.06, 0.995), s.ao, s.sheen, FB_MAX_LIGHTS, fbD, fbS, fbB, fbR);
                lit += fbD + fbS + fbB + fbR;
            }
#endif
            float fbOld = gBLParams2.w;
            if (fire > 0.001 && fbOld > 0.001) {
                float fI = fire * flick * fbOld;
#ifdef ENV_LIVE_FLAMES
                // legacy: every live flame particle is a small warm point light,
                // so the firebox glow sits under the actual flames and flickers with them.
                [loop] for (int f = 0; f < ENV_MAX_FLAMES; f++) {
                    float4 fp = gFlamePos[f];
                    float4 fd = gFlameData[f];
                    if (fd.z > 0.008 && fd.x > 0.01) {
                        float3 lp = fp.xyz + float3(0.0, fd.x * (0.45 + 0.15 * fd.w), 0.0);
                        float3 dl = lp - p;
                        float d2 = max(dot(dl, dl), 1.0e-5);
                        float3 Lf = dl * rsqrt(d2);
                        float fl = 0.78 + 0.22 * sin(gParams.x * (5.0 + frac(fd.y * 0.191) * 4.5) + fd.y * 1.3);
                        float w = fl * fd.z * (0.55 + 0.45 * fd.w);
                        lit += envLight(s.N, V, Lf, float3(1.0, 0.225, 0.034) * (fI * w * ENV_FLAME_LIGHT_GAIN / (d2 + 0.10)), s.albedo, s.rough);
                    }
                }
#else
                // main flame body just above the bed
                float3 L1 = float3(0.0, 0.250, 0.040) - p; float d1 = length(L1); float3 D1 = L1 / d1;
                lit += envLight(s.N, V, D1, float3(1.0, 0.235, 0.038) * (fI * 0.62 / (d1 * d1 + 0.062)), s.albedo, s.rough);
                // two lower ember lobes in front of it (hotter, redder core)
                float3 L2 = float3(-0.145, 0.085, 0.015) - p; float d2 = length(L2); float3 D2 = L2 / d2;
                lit += envLight(s.N, V, D2, float3(1.0, 0.110, 0.012) * (fI * 0.16 / (d2 * d2 + 0.032)), s.albedo, s.rough);
                float3 L3 = float3(0.150, 0.090, 0.025) - p; float d3 = length(L3); float3 D3 = L3 / d3;
                lit += envLight(s.N, V, D3, float3(1.0, 0.200, 0.028) * (fI * 0.14 / (d3 * d3 + 0.032)), s.albedo, s.rough);
#endif
            }
        } else {
            // exterior: dim room key from upper-left-front (same direction as the log
            // key, lower intensity so the fire-lit interior becomes the brightest part)
            float hemiW = saturate(0.5 + 0.5 * s.N.y);
            ambient = lerp(gndAmb, skyAmb, hemiW) * 0.48 + gndAmb * 0.09;
            // [facade] a slightly lower, more raking key gives the rounded brick
            // arrises and the stone mouldings readable light/shadow separation.
            float3 keyDir = normalize(float3(-0.50, 0.72, 0.50));
            float3 fillDir = normalize(float3(0.70, 0.15, 0.55));
            lit += envLight(s.N, V, keyDir, float3(0.96, 0.90, 0.82) * 1.00, s.albedo, s.rough);
            lit += envLight(s.N, V, fillDir, float3(0.50, 0.62, 0.90) * 0.11, s.albedo, s.rough);
            // soft floor bounce fills undersides and rounds off the soffit edges
            lit += envLight(s.N, V, normalize(float3(0.12, -0.42, 0.90)), float3(0.55, 0.36, 0.24) * 0.13, s.albedo, s.rough);
            if (fire > 0.001) {
                // warm spill leaking out of the opening: light emanates from the
                // nearest point of the opening volume (3D distance), attenuated with
                // distance from the opening lip.
                float3 nearest = float3(clamp(p.x, -E_W, E_W), clamp(p.y, 0.0, envArchY(clamp(p.x, -E_W, E_W)) * 0.82), clamp(p.z, E_ZB, E_ZF + 0.04));
                float3 dp = p - nearest;
                float d3 = length(dp);
                float vis = exp(-d3 / 0.15);
                float3 Ls = normalize(float3(0.0, 0.20, 0.10) - p);
                lit += envLight(s.N, V, Ls, float3(1.0, 0.33, 0.085) * (fire * flick * 0.24 * vis / (d3 * d3 + 0.040)), s.albedo, s.rough);
                // [facade] broad, gentle warm wash from the opening across the
                // front wall / mantel: lets the rounded masonry and stone mouldings
                // pick up ember light without touching exposure or the fire itself.
                float wideVis = exp(-d3 / 0.60);
                lit += envLight(s.N, V, Ls, float3(1.0, 0.35, 0.10) * (fire * flick * 0.32 * wideVis / (d3 * d3 + 0.20)), s.albedo, s.rough);
            }
#ifdef ENV_CONTACT_BOUNCE
            // [lighting] the same contact-rooted lights also warm the hearth, the
            // mantel soffit and a narrow warm lip around the opening.
            if (bounceMask > 0.001) {
                float3 fbD, fbS, fbB, fbR;
                fbBounceShade(s.N, V, p, s.albedo, min(s.rough + 0.05, 0.995), s.ao, s.sheen, FB_MAX_LIGHTS, fbD, fbS, fbB, fbR);
                lit += (fbD + fbS + fbR + fbB) * bounceMask;
            }
#endif
            // contact shadows (rack feet / case underside, wall base, joints) also
            // occlude the room key, fill and bounce on the flagstones, not only ambient
            lit *= s.occDirect;
        }
        if (ashLift > 0.5) {
            // the open ash bed / firebox hearth is near the aperture and sees warm
            // room light; without this the dim blue fill turned dry grey powder
            // into a cold slate-like plane.
            lit *= float3(1.10, 1.03, 0.94);
            ambient *= float3(1.34, 1.24, 1.06);
        }
        col = lit + s.albedo * ambient * s.ao;
        // open hearth surfaces sit under the arch and see much more of the room
        // than the deep vault does: a soft neutral aperture fill keeps dry ash
        // powder pale grey instead of the old blue-black slate.
        col += s.albedo * float3(0.040, 0.037, 0.034) * ashLift * s.ao;
        col += s.emission;
    }

#ifdef ENV_HDR_OUTPUT
    // legacy HDR pipeline: linear radiance; CompositePS adds the fire and
    // bloom targets and applies exposure / ACES-like tonemap / gamma / vignette.
    return float4(max(col, 0.0), 1.0);
#else
    // ---- ACES-like tonemap, gamma, vignette (identical to the old BgPS) --------
    float3 x = max(col * exposure, 0.0);
    x = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14);
    x = pow(saturate(x), 1.0 / 2.2);
    float2 qv = (i.pos.xy / max(gRes.xy, float2(1.0, 1.0)) - 0.5) * 2.0;
    float vig = 1.0 - 0.30 * saturate((qv.x * qv.x + qv.y * qv.y) * 0.5);
    x *= vig;
    return float4(x, 1.0);
#endif
}

#endif // ENV_RENDER_HLSL

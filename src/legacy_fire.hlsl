// =============================================================================
// legacy_fire.hlsl — Stage III bridge to the final-v13 procedural fire.
//
// Source of the fire model (read-only archive):
//   archive/round15-verified/firelight.hlsl
//     hash31/vnoise/fbm3/fbm4      lines 47, 50-70
//     firePalette                  lines 304-311
//     fireSample (12 tongues, deepFolds) lines 314-413
//     integrateFire geometry/jitter/transfer lines 415-444
//
// The maths is copied unchanged; only the names are prefixed with `lf` so the
// include cannot collide with the Stage III shader's own helpers.  What is NEW
// here is the integration glue:
//   * the legacy volume is evaluated through a Stage III -> legacy similarity
//     transform (gLegacyMap0: pLegacy = offset + pStage * scale) because the
//     final-v13 world has floor y=0.155, firebox x=+-0.70, z=-0.56..0.145 while
//     the Stage III world has floor y=0, arch opening his half-width 0.47,
//     back wall z=-0.46, facade z=0.035, spring 0.43, apex ~0.58;
//   * rays are the Stage III camera rays (gInvViewProj / gCamPos), NOT the
//     final-v13 camera; every ray is clamped at the Stage III log depth
//     (gSceneDepth), exactly like the old FirePS, so logs still occlude fire;
//   * a soft arch-opening mask keeps legacy emission off the brick masonry
//     (Stage III's backdrop is a fullscreen shader and writes no depth);
//   * a plain Stage III-distance march (uniform steps, static per-ray jitter)
//     with the legacy fireSample emission/extinction and exponential transfer.
//
// Requires in scope: gLegacyMap0, gLegacyMap1 (cbuffer FlameCB b1).
// =============================================================================
#ifndef FIRELIGHT_LEGACY_FIRE_HLSL
#define FIRELIGHT_LEGACY_FIRE_HLSL

// ---- verbatim helpers (renamed) from archive/round15-verified/firelight.hlsl ----
float lfHash31(float3 p3) { p3 = frac(p3 * 0.1031); p3 += dot(p3, p3.zyx + 31.32); return frac((p3.x + p3.y) * p3.z); }

float lfVnoise(float3 x) {
    float3 i = floor(x);
    float3 f = frac(x);
    f = f * f * (3.0 - 2.0 * f);
    float a = lerp(lfHash31(i + float3(0, 0, 0)), lfHash31(i + float3(1, 0, 0)), f.x);
    float b = lerp(lfHash31(i + float3(0, 1, 0)), lfHash31(i + float3(1, 1, 0)), f.x);
    float c = lerp(lfHash31(i + float3(0, 0, 1)), lfHash31(i + float3(1, 0, 1)), f.x);
    float d = lerp(lfHash31(i + float3(0, 1, 1)), lfHash31(i + float3(1, 1, 1)), f.x);
    return lerp(lerp(a, b, f.y), lerp(c, d, f.y), f.z);
}

float lfFbm3(float3 p) {
    float s = 0.0, a = 0.5;
    [unroll] for (int i = 0; i < 3; ++i) { s += a * lfVnoise(p); p = p * 2.03 + float3(17.1, 9.2, 13.7); a *= 0.5; }
    return s / 0.875;
}
float lfFbm4(float3 p) {
    float s = 0.0, a = 0.5;
    [unroll] for (int i = 0; i < 4; ++i) { s += a * lfVnoise(p); p = p * 2.02 + float3(11.3, 7.7, 19.1); a *= 0.5; }
    return s / 0.9375;
}

// ---- firePalette, final-v13 lines 304-311 (renamed) ----
float3 lfFirePalette(float h) {
    h = saturate(h);
    float3 c = lerp(float3(0.50, 0.018, 0.0015), float3(1.0, 0.125, 0.008), smoothstep(0.0, 0.34, h));
    c = lerp(c, float3(1.0, 0.355, 0.036), smoothstep(0.25, 0.60, h));
    c = lerp(c, float3(1.0, 0.655, 0.155), smoothstep(0.58, 0.88, h));
    c = lerp(c, float3(1.0, 0.880, 0.52), smoothstep(0.86, 1.0, h));
    return c;
}

// ---- fireSample, final-v13 lines 314-413 (renamed; maths unchanged) ----
// Returns emitted radiance coefficient; extinction is returned separately.
float3 lfFireSample(float3 p, float t, float fireGain, out float extinction, bool deepFolds) {
    // Two scales of value-noise turbulence moving upward through the world.
    float3 q1 = float3(p.x * 6.3 + 0.35, p.y * 3.15 - t * 2.12, p.z * 6.3 + 1.70);
    float3 q2 = float3(p.x * 13.2 + 3.10, p.y * 6.65 - t * 3.36, p.z * 13.2 + 5.20);
    float n1 = lfFbm4(q1);
    float n2 = lfFbm3(q2);
    float turb = saturate(n1 * 0.615 + n2 * 0.385);

    // base.xyz, height, width, lean, phase
    static const float4 BASES[12] = {
        float4(-0.145, 0.372, -0.135, 0.662),
        float4( 0.155, 0.358, -0.155, 0.565),
        float4(-0.315, 0.340, -0.145, 0.375),
        float4( 0.030, 0.388, -0.232, 0.708),
        float4( 0.335, 0.342, -0.128, 0.355),
        float4(-0.030, 0.330, -0.076, 0.290),
        // Narrow secondary flames that wrap the stack and break up the silhouette.
        float4(-0.368, 0.404, -0.078, 0.252),
        float4(-0.058, 0.405, -0.090, 0.288),
        float4( 0.273, 0.402, -0.100, 0.236),
        float4( 0.405, 0.384, -0.140, 0.262),
        float4(-0.246, 0.381, -0.142, 0.229),
        float4( 0.096, 0.410, -0.112, 0.318)
    };
    static const float4 SHAPES[12] = {
        float4(0.106, 0.030, 0.25, 1.00),
        float4(0.095, 0.090, 1.85, 1.06),
        float4(0.073, -0.065, 3.40, 0.94),
        float4(0.099, -0.020, 4.70, 0.90),
        float4(0.064, 0.080, 5.50, 1.12),
        float4(0.055, 0.030, 2.40, 1.25),
        float4(0.044, -0.045, 1.20, 1.32),
        float4(0.049,  0.020, 3.00, 1.27),
        float4(0.044,  0.065, 4.30, 1.40),
        float4(0.036,  0.080, 5.00, 1.24),
        float4(0.040, -0.020, 0.70, 1.45),
        float4(0.046, -0.030, 2.15, 1.18)
    };
    float3 em = 0.0;
    float dens = 0.0;
    [loop] for (int i = 0; i < 12; ++i) {
        float3 base = BASES[i].xyz;
        float H = BASES[i].w;
        float W = SHAPES[i].x;
        float lean = SHAPES[i].y;
        float phase = SHAPES[i].z;
        float speed = SHAPES[i].w;
        float h = (p.y - base.y) / H;
        if (h <= 0.0 || h >= 1.0) continue;
        float tt = t * speed;
        float sway = 0.120 * h * sqrt(h) * (sin(phase + 4.6 * h - tt * 1.9) + 0.48 * sin(phase * 1.6 + 8.3 * h - tt * 3.15));
        float bend = lean * h * h + sway;
        float3 q = p;
        q.x -= base.x + bend;
        q.z -= base.z + 0.055 * h * h * sin(phase * 1.3 + 5.1 * h - tt * 1.55);
        float r = W * pow(1.0 - h, 0.63) * (0.73 + 0.39 * sin(3.14159265359 * min(h * 1.08, 1.0)));
        float dx = q.x / r;
        float dz = q.z / (r * 0.80);
        float rad = sqrt(dx * dx + dz * dz);
        float core = 1.0 - rad;
        if (core < -0.75) continue;
        // Contrast-expand the two-scale turbulence: it tears the upper tongues into curls and wisps.
        float nContrast = saturate((turb - 0.5) * 3.2 + 0.5);
        float tl = saturate(nContrast + 0.060 * sin(phase * 2.2 + h * 9.0 - tt * 2.4 + q.x * 11.0));
        // Erosion grows sharply with height: rooted near the coals, torn into curls and gaps near the tips.
        float amp = lerp(0.22, 3.80, pow(h, 0.72));
        float dRaw = core * 1.07 + (tl - 0.50) * amp;
        if (dRaw <= 0.0) continue;
        float d = smoothstep(0.0, 0.21, dRaw);
        float fadeBase = smoothstep(0.0, 0.032, h);
        float fadeTip = 1.0 - smoothstep(0.80, 1.0, h);
        d *= fadeBase * fadeTip;
        // Fine incandescent filaments streaming up through each tongue (breaks up the opaque look).
        float fine = lfVnoise(float3(p.x * 24.0 + 0.8 * sin(p.z * 15.0 + tt * 1.9), p.y * 10.5 - tt * 4.4, p.z * 24.0 + 0.8 * cos(p.x * 17.0 - tt * 1.3)));
        float filaments = smoothstep(0.22, 0.78, fine);
        float heat = saturate(dRaw * 0.95 + 0.025);
        float temp = saturate(heat * (1.0 - 0.57 * h) * (0.72 + 0.28 * tl) * lerp(0.90, 0.985, filaments));
        if (deepFolds) {
            // Experimental deep-fold flamelet model: a finer counter-moving turbulence field carves dark,
            // cooler, thin pockets between hot incandescent filaments. The folds are partially transparent,
            // so the hot inner layers and the firebox brickwork remain visible through them.
            float fine2 = lfVnoise(float3(p.x * 48.0 + 0.9 * cos(p.z * 21.0 - tt * 2.7), p.y * 20.0 - tt * 6.6, p.z * 47.0 + 0.9 * sin(p.x * 19.0 + tt * 1.6)));
            float foldField = fine * 0.60 + fine2 * 0.40;
            float folds = smoothstep(0.31, 0.69, foldField);
            d *= lerp(0.075, 1.55, folds);
            // Cool pockets radiate redder and stay translucent; compressed filaments become golden-white.
            temp = saturate(temp * lerp(0.63, 1.065, folds));
        } else {
            d *= lerp(0.40, 1.18, filaments);
        }
        if (d < 0.001) continue;
        float3 c = lfFirePalette(temp);
        // Incandescent soot radiates strongly in the hot core and falls to deep orange in the skirts.
        em += c * d * (0.16 + 0.84 * temp * temp) * (0.62 + 0.38 * pow(temp, 4.0));
        dens += d;
    }
    // Wood flame is optically thin: keep extinction low so layers, folds and the hot interior show through.
    extinction = dens * 3.2;
    return em * fireGain * (deepFolds ? 90.0 : 75.0);
}

// ---- NEW: Stage III glue -------------------------------------------------------------
// Soft mask against the Stage III arched firebox opening, evaluated at the
// point where this camera ray crosses the facade plane z = E_ZF (0.035), the
// same plane env_render.hlsl uses for its opening silhouette.  Constants from
// env_render.hlsl: E_W 0.47, E_SPRING 0.43, E_RISE 0.15, E_RARCH 0.81133333,
// E_YC -0.23133333, E_ZF 0.035.  The backdrop writes no depth, so without this
// the legacy volume would paint over the brickwork around the arch.
//
// [DOF merge] The prototype masked each sample by p.z < E_ZF.  Once the fire
// volume follows a near pile (depthZ > 0) that per-sample plane cut removed most
// of the volume.  Clipping the RAY at the projected opening silhouette keeps
// the wall clean while allowing an anchored volume on both sides of z = E_ZF.
float lfOpeningMask(float3 roS, float3 rdS) {
    if (abs(rdS.z) < 1.0e-6) return 0.0;
    float tFacade = (0.035 - roS.z) / rdS.z;
    if (tFacade <= 0.0) return 0.0;
    float3 pf = roS + rdS * tFacade;
    float top = (-0.23133333 + sqrt(max(0.81133333 * 0.81133333 - pf.x * pf.x, 0.0)));
    float m = smoothstep(0.0, 0.020, 0.47 - abs(pf.x));
    m *= smoothstep(0.0, 0.020, top - pf.y);
    return m;
}

// Ray-march the legacy deepFolds volume along a Stage III camera ray.
// rdS must be unit length; tScene is the Stage III log-surface distance (or 1e9).
// Returns rgb = integrated in-scattered radiance (HDR), a = 1 - transmittance.
float4 lfLegacyFireLayer(float3 roS, float3 rdS, float tScene, float time, int steps, float jitter) {
    float4 m0 = gLegacyMap0;                 // xyz = legacy-space offset, w = legacy units per Stage III metre
    float4 m1 = gLegacyMap1;                 // x = fireSample gain, y = extinction scale, z = fixed composite trim, w = mode
    // [stage4-perf] Ignition ramp / burnout / pre-ignition frames have gain == 0 exactly:
    // the march below would accumulate zero emission anyway (pixels are identical), so
    // skip the 88-step fire sampling entirely.  This removes ~6 ms of idle GPU work.
    if (m1.x <= 1.0e-7) return float4(0.0, 0.0, 0.0, 0.0);
    const bool deepFolds = (m1.w < 1.5);
    const float3 off = m0.xyz;
    const float sc = m0.w;
    // Legacy fire volume box (archive firelight.hlsl integrateFire lines 416-417).
    const float3 bminL = float3(-0.60, 0.320, -0.43);
    const float3 bmaxL = float3( 0.60, 1.105,  0.115);
    // The same box expressed in Stage III metres for ray/AABB intersection.
    float3 bmin = (bminL - off) / sc;
    float3 bmax = (bmaxL - off) / sc;
    float3 inv = 1.0 / rdS;
    float3 ta = (bmin - roS) * inv, tb = (bmax - roS) * inv;
    float3 tsm = min(ta, tb), tbg = max(ta, tb);
    float tn = max(max(tsm.x, tsm.y), max(tsm.z, 0.0));
    float tf = min(min(min(tbg.x, tbg.y), tbg.z), tScene);
    if (tf <= tn) return float4(0.0, 0.0, 0.0, 0.0);

    int n = clamp(steps, 8, 160);
    float dt = (tf - tn) / (float)n;        // Stage III metres per step
    float dsL = dt * sc;                    // legacy metres per step (for extinction)
    float3 roL = off + roS * sc;
    float T = 1.0;
    float3 L = 0.0;
    // Opening silhouette is constant along the ray (evaluated on the facade plane).
    float mask = lfOpeningMask(roS, rdS);
    if (mask <= 0.001) return float4(0.0, 0.0, 0.0, 0.0);
    for (int i = 0; i < n; ++i) {
        float tt = tn + ((float)i + jitter) * dt;
        float3 pS = roS + rdS * tt;
        float3 pL = off + pS * sc;
        float ext;
        float3 E = lfFireSample(pL, time, m1.x, ext, deepFolds);
        ext *= m1.y * mask;
        if (ext > 1.0e-5) {
            float a = 1.0 - exp(-ext * dsL);
            L += T * (E * mask) * (a / max(ext, 1.0e-6));
            T *= exp(-ext * dsL);
            if (T < 0.008) break;
        }
    }
    return float4(L, 1.0 - T);
}

#endif // FIRELIGHT_LEGACY_FIRE_HLSL

// =============================================================================
// Firelight — log_burn_char.hlsl  (SM 5.0 / Direct3D 11, self-contained include)
// STAGE III CHAR REALISM VARIANT (experiments/stage3-final ONLY).
// Derived from the shared asset assets/log_model/log_burn.hlsl
// (sha256 79d7f5ca9bc27842…, unchanged).  The shared asset stays the reference;
// this copy changes only the burn / char / ash / ember response of the log pass:
//   * burn progress is a soft heat-affected DOSE driven by a distributed field
//     (contact roots + wrapped contact heat + world-space underside + down-facing
//     surfaces + body heat), not a binary contact mask -> brown toast -> char band
//     -> grey-white ash flakes, with soft gradient boundaries;
//   * char cracks keep dark fissure relief but emit much less: deeper red/orange
//     embers in a subset of the cracks + a faint glow inside charred plates;
//   * species tint (slight) of the fresh/soot-browned wood; carbon/ash are neutral.
// Deterministic pure function of the inputs (no time history, no wall clock).
//
// CPU twin: assets/log_model/log_burn_ref.py  (same uint32 hash, same value
// noise / FBM offsets, same 3D Voronoi warps, same widths/stages).
// Preview evidence: reports/log-model/burn_stages.png (rendered by the twin).
//
// NOT a heat solver.  A local "burn" state b(P) is produced from a heated
// contact mask (underside / end faces / hotspots) and a global progress 0..1;
// that state drives organic char plates, ash accumulation, emissive fissure
// cores and a local temperature estimate.  Everything is a pure function of
// (log-local position P, normal N, kind, contact, progress, time, seed).
//
// Usage (see docs/log-model/README.ru.md):
//   #include "log_burn.hlsl"
//   FLBInput in;
//   in.position = logLocalP; in.normal = logLocalN; in.albedo = linBaseAlbedo;
//   in.roughness = baseRough; in.contact = -1; in.kind = 0; // 0 bark, 1 end grain, 2 bare wood
//   in.charTexel = 0; in.ashTexel = 0;                      // optional sampled palette
//   FLBParams bp = { progress, time, seed, 1.0, 1.0 };
//   FLBResult r = flbEvaluate(in, bp);
//   s.albedo = r.albedo; s.roughness = r.roughness; s.normal = r.normal;
//   s.emission += r.emission * gParams.y; s.metallic = 0;
// =============================================================================
#ifndef FIRELIGHT_LOG_BURN_CHAR_HLSL
#define FIRELIGHT_LOG_BURN_CHAR_HLSL

// Compile-time switch: 1 = include the optional finite-difference crack-normal
// relief (4 extra crack-field evaluations, see the cost note in the README);
// define FLB_ENABLE_RELIEF 0 before including to strip it and keep relief off.
#ifndef FLB_ENABLE_RELIEF
#define FLB_ENABLE_RELIEF 1
#endif

static const float FLB_LOG_RADIUS   = 0.075;
static const float FLB_LOG_LENGTH   = 0.42;
static const float FLB_EG_CY        = 0.005;
static const float FLB_EG_CZ        = -0.004;
static const float FLB_EG_SPACING   = 0.0062;
static const float FLB_PI           = 3.14159265359;
static const float FLB_TWO_PI       = 6.28318530718;

// --- public data contract ----------------------------------------------------
struct FLBInput {
    float3 position;    // log-local metres: +X along log, +Y up, +Z toward viewer
    float3 normal;      // log-local unit normal (after normal-map perturbation)
    float3 albedo;      // linear RGB of the fresh/bark/end-grain base material
    float  roughness;   // base roughness 0..1
    float  contact;     // 0..1 heat-contact mask; negative -> derive default from P,N
    float  kind;        // 0 bark, 1 end grain, 2 chipped/bare wood
    float3 charTexel;   // optional linear charred-wood albedo (0,0,0 -> procedural)
    float3 ashTexel;    // optional linear ash albedo colour   (0,0,0 -> procedural)
    // ---- stage3 char realism additions (filled by PSMain from the host frame) ----
    float  heat;        // 0..1 body heat from the host thermal state
    float  under;       // 0..1 WORLD-space underside factor of this pixel (1 = bottom)
    float  downN;       // 0..1 WORLD-space down-facing normal factor
    float  species;     // species tint index 0..6 (rounded; slight hue only)
    // [stage9-char] hot-contact exposure 0..1 from the Jolt contact cache:
    // sum of the real (hot) contact patches' seam + halo kernels around this
    // pixel, broken up along the fibres.  0 = no hot contact reach, 1 = at a
    // burning seam.  Filled by PSMain from gBodyContact * gBodyContactHeat.
    float  charHeat;
};

struct FLBParams {
    float progress;        // 0 = fresh log, 1 = fully converted (ash + dying embers)
    float time;            // seconds, explicit (deterministic; no wall clock)
    float seed;            // uint bits used for lattice hashing, e.g. 7.0
    float emberIntensity;  // 0..2, default 1
    float relief;          // normal relief weight 0..1 (0 disables finite differences)
};

struct FLBResult {
    float3 albedo;         // linear RGB
    float  roughness;
    float3 normal;         // perturbed log-local normal
    float3 emission;       // linear RGB radiance; multiply by scene exposure/fire gain
    float  burn;           // local progress b 0..1
    float  charMask;       // 0..1 carbonised layer
    float  ashMask;        // 0..1 pale ash coverage
    float  crackMask;      // 0..1 open fissure core
    float  emberMask;      // 0..1 post-breathing glow amount
    float  temperatureK;   // indicative local temperature, NOT a simulation
    float  contact;        // contact mask actually used
};

// --- deterministic integer hashing (identical to log_burn_ref.py) ------------
uint flbHashU(uint x) {
    x ^= x >> 16; x *= 0x7feb352du;
    x ^= x >> 15; x *= 0x846ca68bu;
    x ^= x >> 16;
    return x & 0x00ffffffu;
}

float flbHash31(int3 p, uint seed) {
    uint h = ((uint)p.x * 73856093u) ^ ((uint)p.y * 19349663u) ^ ((uint)p.z * 83492791u) ^ seed;
    return float(flbHashU(h)) * (1.0 / 16777216.0);
}

float flbNoise3(float3 p, uint seed) {
    int3 i = (int3)floor(p);
    float3 f = p - (float3)i;
    float3 u = f * f * (3.0 - 2.0 * f);
    float c000 = flbHash31(i + int3(0, 0, 0), seed);
    float c100 = flbHash31(i + int3(1, 0, 0), seed);
    float c010 = flbHash31(i + int3(0, 1, 0), seed);
    float c110 = flbHash31(i + int3(1, 1, 0), seed);
    float c001 = flbHash31(i + int3(0, 0, 1), seed);
    float c101 = flbHash31(i + int3(1, 0, 1), seed);
    float c011 = flbHash31(i + int3(0, 1, 1), seed);
    float c111 = flbHash31(i + int3(1, 1, 1), seed);
    float x00 = c000 + (c100 - c000) * u.x;
    float x10 = c010 + (c110 - c010) * u.x;
    float x01 = c001 + (c101 - c001) * u.x;
    float x11 = c011 + (c111 - c011) * u.x;
    float y0 = x00 + (x10 - x00) * u.y;
    float y1 = x01 + (x11 - x01) * u.y;
    return y0 + (y1 - y0) * u.z;
}

float flbFbm3(float3 p, uint seed, int octaves) {
    static const float3 OFF[4] = {
        float3(17.3, 9.1, 3.7), float3(4.7, 21.9, 11.3),
        float3(31.1, 2.3, 17.9), float3(8.9, 13.7, 29.1)
    };
    float total = 0.0, amp = 0.5, norm = 0.0;
    float3 q = p;
    [loop] for (int k = 0; k < octaves; k++) {
        float v = flbNoise3(q + OFF[k & 3], seed + 1013u * (uint)k);
        total += v * amp;
        norm += amp;
        q = q * 2.03 + 0.37;
        amp *= 0.5;
    }
    return total / norm;
}

float flbWrapPi(float a) {
    return a - FLB_TWO_PI * floor((a + FLB_PI) / FLB_TWO_PI);
}

void flbVoronoi3(float3 p, uint seed, out float f1, out float f2, out float cell) {
    int3 ip = (int3)floor(p);
    float3 fp = p - (float3)ip;
    f1 = 1.0e9; f2 = 1.0e9; cell = 0.0;
    [loop] for (int dz = -1; dz <= 1; dz++) {
        [loop] for (int dy = -1; dy <= 1; dy++) {
            [loop] for (int dx = -1; dx <= 1; dx++) {
                int3 c = ip + int3(dx, dy, dz);
                float ox = flbHash31(c, seed);
                float oy = flbHash31(c, seed + 101u);
                float oz = flbHash31(c, seed + 211u);
                float3 r = float3(dx, dy, dz) + float3(ox, oy, oz) - fp;
                float d = dot(r, r);
                if (d < f1) {
                    f2 = f1; f1 = d;
                    cell = flbHash31(c, seed + 797u);
                } else if (d < f2) {
                    f2 = d;
                }
            }
        }
    }
    f1 = sqrt(f1); f2 = sqrt(f2);
}

// -----------------------------------------------------------------------------
// Contact mask used when FLBInput.contact < 0: underside + lower end faces hot.
// This is the "where the heat touches the wood" driver of the pyrolysis front.
// -----------------------------------------------------------------------------
float flbDefaultContact(float3 P, float3 N, uint seed) {
    float3 q = P / FLB_LOG_RADIUS;
    float below = smoothstep(0.95, -0.65, q.y);
    float down = saturate(0.5 - 0.5 * N.y);
    float ends = smoothstep(0.62, 1.02, abs(q.x)) * below;
    float wisp = flbFbm3(P * float3(14.0, 16.0, 14.0) + 2.7, seed + 301u, 4);
    float c = 0.55 * below * (0.40 + 0.60 * down) + 0.20 * ends + 0.14 * below * wisp;
    return saturate(c * 1.14);
}

// -----------------------------------------------------------------------------
// Object-space fissure field.  dMain / dMacro are distances in a normalised
// Voronoi cell (or 4 mm units for end-grain radial checks): 0 at the crack line.
//   kind 0 bark: warped 3D Voronoi alligator plates (fine 64/m, macro 22/m)
//   kind 1 end grain: concentric ring delamination + 5 wandering radial splits
//   kind 2 bare wood: checks strongly elongated along the log axis (+X)
// -----------------------------------------------------------------------------
void flbCrackGeometry(float3 P, int kind, uint seed, float cscale,
                      out float dMain, out float dMacro, out float cell, out float cellMacro) {
    dMain = 0.0; dMacro = 0.0; cell = 0.0; cellMacro = 0.0;
    float3 warp = float3(
        flbFbm3(P * 11.0 + float3(1.3, 1.3, 1.3), seed, 4),
        flbFbm3(P * 11.0 + float3(5.1, 5.1, 5.1), seed, 4),
        flbFbm3(P * 11.0 + float3(8.7, 8.7, 8.7), seed, 4)) - 0.5;

    if (kind == 0) {
        float f1, f2, c;
        // round2: cscale = per-species crack density (oak coarser, birch finer, ...)
        flbVoronoi3(P * (64.0 * cscale) + warp * 2.0 + 1.3, seed + 11u, f1, f2, c);
        dMain = f2 - f1; cell = c;
        flbVoronoi3(P * (22.0 * cscale) + warp * 1.1 + 5.7, seed + 29u, f1, f2, c);
        dMacro = f2 - f1; cellMacro = c;
    } else if (kind == 2) {
        float f1, f2, c;
        flbVoronoi3(P * float3(9.5, 80.0, 80.0) * cscale + warp * float3(1.6, 2.4, 2.4) + 1.1, seed + 5u, f1, f2, c);
        dMain = f2 - f1; cell = c;
        flbVoronoi3(P * float3(4.0, 29.0, 29.0) * cscale + warp * float3(1.0, 1.5, 1.5) + 4.3, seed + 37u, f1, f2, c);
        dMacro = f2 - f1; cellMacro = c;
    } else {
        float qz = P.z - FLB_EG_CZ;
        float qy = P.y - FLB_EG_CY;
        float r = sqrt(qz * qz + qy * qy);
        float ang = atan2(qy, qz);
        float w = flbFbm3(P * 38.0 + 1.7, seed + 43u, 4) - 0.5;
        float phase = r / FLB_EG_SPACING + 0.45 * w + 0.08 * sin(ang * 3.0 + 0.7);
        float fr = phase - floor(phase);
        float dring = min(fr, 1.0 - fr);
        dMain = dring * 1.55;
        static const float ANG[5] = { 0.62, 2.01, 3.28, 4.55, 5.47 };
        float best = 1.0e9;
        [loop] for (int k = 0; k < 5; k++) {
            float aw = ANG[k] + 0.14 * sin(r * 88.0 + float(k) * 1.7) + 0.07 * w;
            float da = abs(flbWrapPi(ang - aw));
            float dm = da * max(r, 0.005);
            best = min(best, dm);
        }
        float fade = smoothstep(0.0, 0.012, r);
        dMacro = best / 0.004 + (1.0 - fade);
        cell = flbFbm3(P * 17.0 + 4.1, seed + 47u, 4);
        cellMacro = cell;
    }
}

// Scalar char relief height (same formula as the reference; thresholds follow the
// dose scale of the variant: relief appears once the wood is truly carbonising).
float flbReliefHeight(float3 P, int kind, float b, uint seed, float cscale) {
    float dMain, dMacro, cell, cellMacro;
    flbCrackGeometry(P, kind, seed, cscale, dMain, dMacro, cell, cellMacro);
    float vis = smoothstep(0.30, 0.62, b);
    // round3: the fissures keep growing late in the burn -> larger cracks at bt16 / bt46
    float widen = 1.0 + 0.80 * smoothstep(0.70, 0.98, b);
    float wCoreMain = (0.022 + 0.045 * smoothstep(0.20, 0.90, b)) * widen;
    float wCoreMacro = (0.012 + 0.025 * smoothstep(0.20, 0.90, b)) * widen;
    float coreMain = vis * (1.0 - smoothstep(0.0, 1.0, dMain / wCoreMain));
    float coreMacro = vis * (1.0 - smoothstep(0.0, 1.0, dMacro / wCoreMacro));
    float plateMain = smoothstep(0.0, 0.16, dMain);
    float plateMacro = smoothstep(0.0, 0.12, dMacro);
    float charM = smoothstep(0.34, 0.68, b);
    float grain = flbFbm3(P * float3(42.0, 186.0, 186.0) + 3.7, seed + 59u, 4);
    // stage3-char: the high-frequency grain / ash relief terms are dropped (they made
    // broad char / ash areas sparkle as 1-2 px "glitter" under the warm fire lights).
    // round2: relief is no longer flattened by the "late" gate as a whole -- the caller
    // damps the normal gradient by the actual ash coverage instead, so ash plates are
    // smooth flakes while the dark coal windows between them keep the crisp alligator
    // cracks and raised plate faces.
    float h = charM * (0.55 * plateMain + 0.28 * plateMacro - 0.62 * coreMain - 0.40 * coreMacro + 0.010 * (grain - 0.5));
    return h;
}

// -----------------------------------------------------------------------------
// Species response (round2): hue cast + saturation + tone curve + crack density +
// gloss bias.  Everything is evaluated on the fresh wood albedo and is exactly
// luminance-neutral: the hue cast is divided by its own Rec.709 luminance and the
// saturation / tone-curve result is rescaled to the pre-species luminance per pixel.
// -----------------------------------------------------------------------------
void flbSpeciesWood(float s, float3 albedo, out float3 wood, out float crackScale, out float roughBias) {
    // inventory order (experiments/stage3-ui scene model):
    // 0 alder, 1 oak, 2 birch, 3 aspen, 4 cherry, 5 ash, 6 plum.
    // [stage4-polish] Round61 Visual QA: the prototype's species tints turned the
    // rack into a pastel fruit tray (pink / olive / lavender / orange ends).  The
    // hue casts are now subtle, near-neutral warm-wood shifts; luminance stays
    // normalised so the overall exposure is unchanged.  Burned wood is still
    // species-neutral (carbon / ash), only fresh wood carries this tint.
    static const float3 ST[7] = {
        float3(1.055, 0.985, 0.915),   // 0 alder  : warm tan
        float3(0.955, 0.915, 0.850),   // 1 oak    : warm brown
        float3(1.045, 1.015, 0.950),   // 2 birch  : pale cream
        float3(1.030, 1.012, 0.955),   // 3 aspen  : light straw
        float3(1.060, 0.938, 0.880),   // 4 cherry : muted red-brown
        float3(0.955, 0.992, 0.920),   // 5 ash    : grey-beige
        float3(0.990, 0.920, 0.950)    // 6 plum   : dusky muted brown
    };
    static const float SAT[7] = { 0.86, 0.84, 0.72, 0.78, 0.84, 0.74, 0.78 };
    static const float GAM[7] = { 0.99, 1.15, 0.84, 0.92, 0.97, 1.06, 1.11 };
    static const float CS[7]  = { 1.00, 0.86, 1.16, 1.10, 0.96, 0.95, 0.90 };
    static const float RB[7]  = { -0.025, 0.03, -0.04, -0.015, 0.0, 0.035, 0.02 };
    int idx = (int)clamp(floor(s + 0.5), 0.0, 6.0);
    float3 lumW = float3(0.2126, 0.7152, 0.0722);
    float3 t = ST[idx];
    t /= max(dot(t, lumW), 1.0e-3);                        // exactly luminance-neutral hue cast
    float3 c = albedo * t;
    float l0 = dot(c, lumW);
    c = lerp(float3(l0, l0, l0), c, SAT[idx]);             // species saturation
    c = pow(max(c, 0.0), float3(GAM[idx], GAM[idx], GAM[idx]));   // species contrast / tone curve
    float l1 = dot(c, lumW);
    c *= l0 / max(l1, 1.0e-4);                             // restore luminance: contract kept per pixel
    wood = c;
    crackScale = CS[idx];
    roughBias = RB[idx];
}

FLBResult flbEvaluate(FLBInput i, FLBParams p) {
    FLBResult o;
    float3 P = i.position;
    float3 N = normalize(i.normal);
    int kind = (int)(i.kind + 0.5);
    uint seed = (uint)max(p.seed, 0);
    float progress = saturate(p.progress);
    float t = p.time;

    // ---- inputs: heat-contact field + world-space orientation ------------------
    float contact = (i.contact < 0.0) ? flbDefaultContact(P, N, seed) : saturate(i.contact);
    float under = saturate(i.under);
    float down = saturate(i.downN);
    float heat = saturate(i.heat);

    // species response on the fresh wood (luminance-neutral; see flbSpeciesWood)
    float3 woodAlb; float crackScale; float roughBias;
    flbSpeciesWood(i.species, i.albedo, woodAlb, crackScale, roughBias);

    float hot  = flbFbm3(P * 19.0 + 3.1, seed + 23u, 4);
    float fine = flbFbm3(P * 53.0 + 7.7, seed + 71u, 4);
    float lobe = flbFbm3(P * 6.5 + 11.3, seed + 83u, 4);

    // ---- distributed heat-affected dose -----------------------------------------
    // affinity = where the heat load actually is: contact roots (wrapped around
    // the bark by the caller), underside and down-facing surfaces, organic lobes.
    float affinity = saturate(contact * 0.92 + 0.30 * under + 0.12 * down
                            + 0.14 * (hot - 0.5) + 0.06 * (lobe - 0.5));
    // [stage4-polish] the cut end-grain faces are the driest, most exposed wood:
    // once a log is in the fire they toast, soot and char early instead of staying
    // clean pale discs while the bark around them burns.  Only kind 1 (end grain)
    // is affected and progress = 0 (unburned / ready states) is untouched.
    affinity = saturate(affinity + ((kind == 1) ? 0.34 : 0.0));
    // thermal coupling: contact roots char first, the underside follows, the top
    // of the pile only browns until the body itself is far into conversion.
    // A late global term (progress > 0.55) carries the front over the whole body
    // so a fully converted log is char + ash everywhere, top included.
    float coupling = 0.26 + 1.58 * affinity + 0.62 * smoothstep(0.55, 1.0, progress);
    // b is a smooth conversion DOSE (0..1), not a hard binary front.
    float burnDose = progress * coupling * (0.90 + 0.20 * lobe);

    // ---- [stage9-char] spatially varying early char front -------------------------
    // The stage7 "char veil" (smoothstep(0.015, 0.22, progress) * a body-wide
    // dose) carbonised EVERY pixel of a log by ~60 s: the pile turned into one
    // uniform alligator-skin sheet while the real heat was still at the seams.
    // It is replaced here by a FRONT that starts where the Jolt contacts are
    // actually hot and creeps outward along the wood fibres:
    //   * charHeat  (host, hot contact seam + halo kernels) is the ignition seed;
    //   * held heat (world underside, down-facing faces, dry end grain) lets
    //     those surfaces run ahead of the exposed tops at the same distance;
    //   * charring advances like a diffusion front (pEff = 1-(1-p)^2.1, i.e.
    //     fast at first, slowing as the skin thickens) so the early 20-180 s
    //     window shows spreading islands instead of an all-over switch;
    //   * fibre noise (long along the grain, fine across it) + isotropic
    //     blotches make the front ragged: fingers and islands, never a ring;
    //   * a wider, earlier TOAST front runs ahead of the char front and only
    //     browns the wood (sootF), leaving scorched-brown patches between the
    //     black charred seams until the front reaches them;
    //   * late burn converges to the accepted full carbonisation through
    //     burnDose (which is 1 at progress == 1 for every pixel).
    // Pure function of the frame inputs: deterministic, no history buffers.
    float charHeat = saturate(i.charHeat);
    float held = saturate(0.36 * under + 0.12 * down + ((kind == 1) ? 0.18 : 0.0)) * heat;
    float exposure = saturate(charHeat + held);
    float pEff = 1.0 - pow(max(1.0 - progress, 0.0), 2.1);
    float tChar = 0.012 + 0.800 * (1.0 - exposure);
    // anisotropic fibre streaks (x long grain, yz fine), 3D blotches, fine mottle
    float fibreA = flbFbm3(P * float3(11.0, 95.0, 95.0) + 2.1, seed + 131u, 3);
    float fibreB = flbFbm3(P * float3(26.0, 230.0, 230.0) + 5.3, seed + 137u, 2);
    float blotA = flbFbm3(P * float3(24.0, 27.0, 24.0) + 9.7, seed + 139u, 3);
    float blotB = flbFbm3(P * float3(57.0, 64.0, 57.0) + 1.9, seed + 149u, 3);
    float rag = (fibreA - 0.5) * 0.46 + (fibreB - 0.5) * 0.30
              + (blotA - 0.5) * 0.36 + (blotB - 0.5) * 0.20;
    tChar = clamp(tChar + rag * 0.86, 0.0, 0.95);
    float charFront = smoothstep(tChar, tChar + 0.105, pEff);
    float toastStart = tChar * 0.55 - 0.025;
    float toastFront = smoothstep(toastStart, toastStart + 0.32, pEff);
    float earlyGate = smoothstep(0.0, 0.015, progress);       // progress 0 == fresh log exactly
    // fibre breakup of the char edge: a hot fibre core saturates before its walls
    float charEdge = charFront * (0.84 + 0.10 * fibreA) + 0.05 * (blotB - 0.5) * charFront;
    // Whole-log radiated-heat browning: independent of contact distance (the
    // fire heats every exposed face), it turns the wood brown ahead of the
    // contact-driven char front and saturates well below the char thresholds,
    // so uncharred patches stay BROWN wood, not fresh pale wood, at 60-180 s.
    float ovenGate = smoothstep(0.0, 0.26, progress);
    float ovenDose = 0.29 * ovenGate * (0.80 + 0.20 * blotA) * (0.90 + 0.10 * fibreB);
    float toastDose = max(0.30 * toastFront * (0.80 + 0.20 * fibreB), ovenDose);
    float earlyDose = max(charEdge, toastDose) * earlyGate;
    float b = saturate(max(burnDose, earlyDose) + 0.035 * (fine - 0.5));

    // ---- crack field (same geometry as the shared asset, per-species density) ------
    float dMain, dMacro, cell, cellMacro;
    flbCrackGeometry(P, kind, seed, crackScale, dMain, dMacro, cell, cellMacro);
    // round3: fissures widen late in the burn (bigger, deeper cracks at bt16 / bt46)
    float widen = 1.0 + 0.80 * smoothstep(0.70, 0.98, b);
    float wCoreMain = (0.022 + 0.045 * smoothstep(0.20, 0.90, b)) * widen;
    float wHaloMain = 0.070 + 0.120 * smoothstep(0.15, 0.90, b);
    float wCoreMacro = (0.012 + 0.025 * smoothstep(0.20, 0.90, b)) * widen;
    float wHaloMacro = 0.040 + 0.075 * smoothstep(0.15, 0.90, b);
    // fissures open as the char layer forms (not on merely toasted bark)
    float cvis = smoothstep(0.24, 0.58, b);
    float coreMain = cvis * (1.0 - smoothstep(0.0, 1.0, dMain / wCoreMain));
    float haloMain = cvis * (1.0 - smoothstep(0.0, 1.0, dMain / wHaloMain));
    float coreMacro = cvis * (1.0 - smoothstep(0.0, 1.0, dMacro / wCoreMacro));
    float haloMacro = cvis * (1.0 - smoothstep(0.0, 1.0, dMacro / wHaloMacro));
    float crackCore = max(coreMain, coreMacro);
    float crackHalo = max(haloMain, haloMacro);
    float cellC = cell;

    // ---- state fields -------------------------------------------------------------
    float ashNoise = flbFbm3(P * float3(24.0, 28.0, 24.0) + 2.3, seed + 41u, 4);
    float ashFine = flbFbm3(P * float3(120.0, 132.0, 120.0) + 6.1, seed + 43u, 4);
    float roast = flbFbm3(P * float3(7.0, 42.0, 42.0) + 3.3, seed + 47u, 4);
    float glaze = flbFbm3(P * float3(35.0, 38.0, 35.0) + 5.9, seed + 49u, 4);
    float pulseF = flbFbm3(P * float3(21.0, 24.0, 21.0) + 9.1, seed + 53u, 4);
    float grain = flbFbm3(P * float3(42.0, 186.0, 186.0) + 3.7, seed + 59u, 4);

    // stage masks: soft toast -> char bands (accepted round1), late ash rebuilt as plates
    float up = saturate(1.0 - 2.0 * down);                 // world top-facing
    float downF = saturate(1.0 - up);
    // [stage9-char] the oven-browning dose above is no longer confined to the
    // hot-contact lobes, so the browning response is lifted from (0.50 + 0.50*
    // affinity) to (0.72 + 0.28*affinity): exposed top wood now turns a clear
    // warm brown instead of staying pale cream while the seams char.
    float sootF = smoothstep(0.03, 0.27, b) * (0.72 + 0.28 * affinity);
    float charM = smoothstep(0.22, 0.56, b + 0.07 * (hot - 0.5) + 0.05 * (roast - 0.5));
    // Ash stays tied to the real conversion dose (not the early char veil), so a
    // freshly carbonised log is black/charcoal with ember fissures long before it
    // gathers grey-white ash flakes.
    float ashGate = smoothstep(0.56, 0.86, burnDose + 0.15 * up - 0.03 * downF + 0.06 * (roast - 0.5));
    // ---- round3: late ash = ragged, layered, partially embedded flakes ---------------
    // Round2 picked whole macro Voronoi cells -> polygonal mosaic / broken ceramic.
    // Round3 thresholds a multi-scale noise FIELD instead: the contour is organic and
    // ragged, the cell hash is only a weak nudge (no cell border is ever drawn), the
    // opacity fades toward the fringe (thin delaminated skirt / varied thickness), a
    // second pulse-scale field leaves small embedded fragments in the coal windows, and
    // a sparse fine dust settles on the up-facing faces.
    float F = 0.46 * lobe + 0.30 * ashNoise + 0.24 * (roast - 0.5) + 0.20 * (pulseF - 0.5)
            + 0.10 * (cellMacro - 0.5) + 0.10 * (up - 0.5) + 0.10 * (ashFine - 0.5)
            + 0.05 * smoothstep(0.0, 0.10, dMacro);          // flakes tend to stop at a crack (weak)
    float ashSkin = smoothstep(0.375, 0.455, F);            // wide thin veil (semi-transparent)
    float ashBody = smoothstep(0.415, 0.485, F);            // thicker brittle flake core
    float fragF = 0.58 * pulseF + 0.30 * ashNoise + 0.16 * (cellMacro - 0.5)
                + 0.10 * (up - 0.5) + 0.10 * (ashFine - 0.5);
    float ashFrag = smoothstep(0.50, 0.55, fragF) * smoothstep(0.34, 0.42, F);
    float ashDust = 0.34 * smoothstep(0.54, 0.68, ashFine + 0.22 * (ashNoise - 0.5) + 0.18 * (up - 0.5));
    // round3: ash mostly develops late -- keep the accepted mid-phase (bt5/bt7) look mild
    float lateA = 0.35 + 0.65 * smoothstep(0.48, 0.95, progress);
    float ashA = lateA * saturate(ashBody * (0.74 + 0.26 * ashSkin)
                        + 0.40 * ashSkin * (1.0 - ashBody)
                        + 0.80 * ashFrag * (1.0 - ashBody)
                        + ashDust * (1.0 - ashBody));
    float ash = saturate(ashGate * ashA * (1.0 - 0.72 * crackCore));
    float coalWin = ashGate * (1.0 - ash);                 // charred faces not covered by ash

    // ---- albedo --------------------------------------------------------------------
    float3 a = woodAlb;                                    // species hue/tone on fresh wood only
    // toast -> soot: multiplicative warm brown, bark texture detail kept
    a *= lerp(float3(1.0, 1.0, 1.0), float3(0.36, 0.27, 0.185), sootF);
    // small warm umber lift through the toast transition (never on fresh wood)
    a += float3(0.014, 0.006, 0.002) * (sootF * (1.0 - sootF) * 2.0) * (0.5 + 0.5 * roast);

    float3 cc;
    if (max(i.charTexel.r, max(i.charTexel.g, i.charTexel.b)) > 1.0e-5) {
        cc = i.charTexel;                                 // caller: sampled charred-wood palette
    } else {
        cc = lerp(0.006 + float3(0.001, 0.0007, 0.0005), float3(0.020, 0.016, 0.013), cellC * (0.55 + 0.45 * grain));
        cc *= 0.78 + 0.45 * grain;
    }
    float3 umber = cc * 2.5 + float3(0.040, 0.019, 0.008) * (0.7 + 0.6 * roast);
    float3 charCol = lerp(umber, cc, smoothstep(0.30, 0.95, charM));   // scorched brown -> carbon black
    a = lerp(a, charCol, charM);
    a *= lerp(1.0, 0.62, crackCore);                      // dark fissures, softer than the old 0.30
    a *= 1.0 - 0.15 * crackHalo * (1.0 - crackCore);
    a *= lerp(1.0, 0.86, coalWin);                        // dark glassy coal windows at late burn

    float3 ac;
    if (max(i.ashTexel.r, max(i.ashTexel.g, i.ashTexel.b)) > 1.0e-5) {
        ac = i.ashTexel;                                  // caller: sampled ash palette
    } else {
        ac = lerp(float3(0.075, 0.075, 0.072), float3(0.36, 0.345, 0.32), smoothstep(0.25, 0.80, ashNoise));
        ac *= 0.82 + 0.32 * ashFine;
    }
    // round3: tone from flake thickness + soft noise mottle (only a weak cell nudge):
    // thick cores pale grey-white, thin skirts/fragments a bit darker and more transparent.
    float ashThick = saturate(ashBody * (0.72 + 0.28 * ashSkin) + 0.45 * ashFrag + 0.25 * ashDust);
    ac *= clamp(0.78 + 0.24 * ashThick + 0.12 * (ashNoise - 0.5) + 0.10 * (roast - 0.5)
              + 0.08 * (cellMacro - 0.5), 0.62, 1.10);
    a = lerp(a, ac, ash);
    a = saturate(a);

    // ---- roughness -------------------------------------------------------------------
    float glazeMask = smoothstep(0.52, 0.78, glaze);
    float r = i.roughness + roughBias * (1.0 - charM);
    r = lerp(r, 0.80, sootF * 0.70);                      // toast / soot is matte
    r = lerp(r, 0.86 + 0.07 * (grain - 0.5), charM);
    r = lerp(r, 0.52, charM * glazeMask * 0.50 * (1.0 - ash));
    r = lerp(r, 0.56, coalWin * 0.60);                    // smooth dark coal windows
    float ashRough = lerp(0.82, 0.96, saturate(ashBody + 0.5 * ashFrag)) + 0.03 * (ashFine - 0.5);
    r = lerp(r, ashRough, ash);
    r = lerp(r, 0.90, crackCore * charM * 0.60);
    r = clamp(r, 0.30, 0.995);

    // ---- embers: dull deep red/orange in a subset of fissures, not neon ----------------
    float hotspot = smoothstep(0.50, 0.74, pulseF + 0.16 * (affinity - 0.5));
    float emberWin = smoothstep(0.20, 0.55, b) * (1.0 - 0.55 * smoothstep(0.86, 1.0, b));
    float rootHeat = saturate(0.22 + 0.78 * affinity);
    float crackGlow = crackCore * (0.14 + 0.86 * hotspot) * emberWin * rootHeat;
    float haloGlow = 0.06 * crackHalo * hotspot * emberWin * rootHeat;
    float plateGlow = 0.11 * smoothstep(0.42, 0.82, b) * (1.0 - ash) * hotspot * heat * rootHeat; // soft glow inside char
    float emit = crackGlow + haloGlow + plateGlow;
    emit *= (1.0 - 0.85 * ash);                            // the ash blanket hides embers
    emit += 0.10 * crackCore * hotspot * smoothstep(0.92, 1.0, b) * rootHeat;   // residual at full conversion
    emit = saturate(emit);

    float ph = cellC * 37.0 + cellMacro * 13.0;
    float breathe = 0.82 + 0.12 * sin(t * (2.0 + 2.5 * cellC) + ph)
                  + 0.06 * sin(t * 5.3 + P.x * 47.0 + P.z * 39.0 + pulseF * 12.0);
    breathe = clamp(breathe, 0.45, 1.0);
    float glow = saturate(emit * breathe);

    float3 c0 = float3(0.42, 0.020, 0.002);
    float3 c1 = float3(1.00, 0.17, 0.015);
    float3 c2 = float3(1.00, 0.40, 0.08);
    float3 hotCol = lerp(c0, c1, smoothstep(0.0, 0.45, glow));
    hotCol = lerp(hotCol, c2, smoothstep(0.45, 0.95, glow));
    float3 emission = hotCol * (pow(glow, 1.6) * 0.80 + glow * 0.12) * max(p.emberIntensity, 0.0);

    // ---- indicative local temperature (K) ----------------------------------------------
    float T = 300.0 + 300.0 * smoothstep(0.03, 0.30, b) + 300.0 * smoothstep(0.30, 0.65, b);
    T += 420.0 * saturate(glow * 1.2) + 60.0 * smoothstep(0.80, 1.0, b);
    T = 300.0 + (T - 300.0) * (1.0 - 0.30 * smoothstep(0.88, 1.0, b) * (1.0 - glow));

    // ---- char-crack normal relief (finite differences, optional) ------------------------
    float3 Nout = N;
#if FLB_ENABLE_RELIEF
    if (p.relief > 1.0e-4) {
        float eps = 0.0012;
        float h0 = flbReliefHeight(P, kind, b, seed, crackScale);
        float hx = flbReliefHeight(P + float3(eps, 0.0, 0.0), kind, b, seed, crackScale);
        float hy = flbReliefHeight(P + float3(0.0, eps, 0.0), kind, b, seed, crackScale);
        float hz = flbReliefHeight(P + float3(0.0, 0.0, eps), kind, b, seed, crackScale);
        float3 grad = float3(hx - h0, hy - h0, hz - h0) / eps;
        grad -= N * dot(grad, N);
        // stage3-char: bound the crack slope.  The finite-difference gradient of a
        // 1-px fissure is huge; left unbounded it flips the normal at every crack and
        // turns broad char into a sparkling honeycomb under the fire lights.
        float gl = length(grad);
        if (gl > 2.2) grad *= 2.2 / gl;
        // round2: ash plates are flat, crisp flakes (no bumpy crust); the dark coal
        // windows between them keep the full alligator crack relief.
        grad *= (1.0 - 0.92 * ash);
        Nout = normalize(N - grad * p.relief * 0.80);
    }
#endif

    o.albedo = a; o.roughness = r; o.normal = Nout; o.emission = emission;
    o.burn = b; o.charMask = charM; o.ashMask = ash; o.crackMask = crackCore;
    o.emberMask = glow; o.temperatureK = T; o.contact = contact;
    return o;
}

#endif // FIRELIGHT_LOG_BURN_CHAR_HLSL

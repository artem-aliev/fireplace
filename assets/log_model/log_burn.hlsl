// =============================================================================
// Firelight — log_burn.hlsl  (SM 5.0 / Direct3D 11, self-contained include)
// Deterministic pyrolysis → char → ash/ember front on a 3D firewood log.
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
#ifndef FIRELIGHT_LOG_BURN_HLSL
#define FIRELIGHT_LOG_BURN_HLSL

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
void flbCrackGeometry(float3 P, int kind, uint seed,
                      out float dMain, out float dMacro, out float cell, out float cellMacro) {
    dMain = 0.0; dMacro = 0.0; cell = 0.0; cellMacro = 0.0;
    float3 warp = float3(
        flbFbm3(P * 11.0 + float3(1.3, 1.3, 1.3), seed, 4),
        flbFbm3(P * 11.0 + float3(5.1, 5.1, 5.1), seed, 4),
        flbFbm3(P * 11.0 + float3(8.7, 8.7, 8.7), seed, 4)) - 0.5;

    if (kind == 0) {
        float f1, f2, c;
        flbVoronoi3(P * 64.0 + warp * 2.0 + 1.3, seed + 11u, f1, f2, c);
        dMain = f2 - f1; cell = c;
        flbVoronoi3(P * 22.0 + warp * 1.1 + 5.7, seed + 29u, f1, f2, c);
        dMacro = f2 - f1; cellMacro = c;
    } else if (kind == 2) {
        float f1, f2, c;
        flbVoronoi3(P * float3(9.5, 80.0, 80.0) + warp * float3(1.6, 2.4, 2.4) + 1.1, seed + 5u, f1, f2, c);
        dMain = f2 - f1; cell = c;
        flbVoronoi3(P * float3(4.0, 29.0, 29.0) + warp * float3(1.0, 1.5, 1.5) + 4.3, seed + 37u, f1, f2, c);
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

// Scalar char relief height (same formula as the reference).  Finite differences
// in the 3D lattice give the crack normals without needing a tangent frame.
float flbReliefHeight(float3 P, int kind, float b, uint seed) {
    float dMain, dMacro, cell, cellMacro;
    flbCrackGeometry(P, kind, seed, dMain, dMacro, cell, cellMacro);
    float vis = smoothstep(0.05, 0.35, b);
    float wCoreMain = 0.022 + 0.045 * smoothstep(0.20, 0.90, b);
    float wCoreMacro = 0.012 + 0.025 * smoothstep(0.20, 0.90, b);
    float coreMain = vis * (1.0 - smoothstep(0.0, 1.0, dMain / wCoreMain));
    float coreMacro = vis * (1.0 - smoothstep(0.0, 1.0, dMacro / wCoreMacro));
    float plateMain = smoothstep(0.0, 0.16, dMain);
    float plateMacro = smoothstep(0.0, 0.12, dMacro);
    float charM = smoothstep(0.08, 0.42, b);
    float grain = flbFbm3(P * float3(42.0, 186.0, 186.0) + 3.7, seed + 59u, 4);
    float h = charM * (0.55 * plateMain + 0.28 * plateMacro - 0.62 * coreMain - 0.40 * coreMacro + 0.10 * (grain - 0.5));
    float ashFine = flbFbm3(P * float3(120.0, 132.0, 120.0) + 6.1, seed + 43u, 4);
    float ashGate = smoothstep(0.55, 0.92, b);
    return lerp(h, 0.22 + 0.32 * (ashFine - 0.25), 0.55 * ashGate);
}

// -----------------------------------------------------------------------------
// Main evaluation
// -----------------------------------------------------------------------------
FLBResult flbEvaluate(FLBInput i, FLBParams p) {
    FLBResult o;
    float3 P = i.position;
    float3 N = normalize(i.normal);
    int kind = (int)(i.kind + 0.5);
    uint seed = (uint)max(p.seed, 0.0);
    float progress = saturate(p.progress);
    float t = p.time;

    // ---- contact + burn front -------------------------------------------------
    float contact = (i.contact < 0.0) ? flbDefaultContact(P, N, seed) : saturate(i.contact);
    float3 q = P / FLB_LOG_RADIUS;
    float below = smoothstep(0.95, -0.65, q.y);
    float down = saturate(0.5 - 0.5 * N.y);
    float hot = flbFbm3(P * 19.0 + 3.1, seed + 23u, 4);
    float fine = flbFbm3(P * 53.0 + 7.7, seed + 71u, 4);
    float lobe = flbFbm3(P * 6.5 + 11.3, seed + 83u, 4);
    float exposure = saturate(contact * 1.15 + 0.10 * down * below + 0.08 * (hot - 0.5));
    float ign = 1.0 - 0.86 * exposure + 0.26 * (hot - 0.5) + 0.10 * (fine - 0.5) + 0.16 * (lobe - 0.5);
    ign = clamp(ign, 0.03, 1.0);
    float wf = 0.40 + 0.12 * hot;
    float braw = saturate((progress * (1.0 + wf) - ign) / wf);
    float b = braw * braw * (3.0 - 2.0 * braw);
    float vis = smoothstep(0.05, 0.35, b);

    // ---- crack field ----------------------------------------------------------
    float dMain, dMacro, cell, cellMacro;
    flbCrackGeometry(P, kind, seed, dMain, dMacro, cell, cellMacro);
    float wCoreMain = 0.022 + 0.045 * smoothstep(0.20, 0.90, b);
    float wHaloMain = 0.070 + 0.120 * smoothstep(0.15, 0.90, b);
    float wCoreMacro = 0.012 + 0.025 * smoothstep(0.20, 0.90, b);
    float wHaloMacro = 0.040 + 0.075 * smoothstep(0.15, 0.90, b);
    float coreMain = vis * (1.0 - smoothstep(0.0, 1.0, dMain / wCoreMain));
    float haloMain = vis * (1.0 - smoothstep(0.0, 1.0, dMain / wHaloMain));
    float coreMacro = vis * (1.0 - smoothstep(0.0, 1.0, dMacro / wCoreMacro));
    float haloMacro = vis * (1.0 - smoothstep(0.0, 1.0, dMacro / wHaloMacro));
    float crackCore = max(coreMain, coreMacro);
    float crackHalo = max(haloMain, haloMacro);
    float cellC = cell;   // cell hash / variation field

    // ---- state masks -----------------------------------------------------------
    float ashNoise = flbFbm3(P * float3(24.0, 28.0, 24.0) + 2.3, seed + 41u, 4);
    float ashFine = flbFbm3(P * float3(120.0, 132.0, 120.0) + 6.1, seed + 43u, 4);
    float roast = flbFbm3(P * float3(7.0, 42.0, 42.0) + 3.3, seed + 47u, 4);
    float glaze = flbFbm3(P * float3(35.0, 38.0, 35.0) + 5.9, seed + 49u, 4);
    float pulseF = flbFbm3(P * float3(21.0, 24.0, 21.0) + 9.1, seed + 53u, 4);
    float grain = flbFbm3(P * float3(42.0, 186.0, 186.0) + 3.7, seed + 59u, 4);

    float charM = smoothstep(0.08, 0.42, b);
    float ashGate = smoothstep(0.68, 0.97, b);
    float ashSel = smoothstep(0.47, 0.66, ashNoise + 0.10 * contact + 0.06 * (roast - 0.5));
    float ash = saturate(ashGate * ashSel * (1.0 - 0.90 * crackCore)
                       + 0.18 * ashGate * smoothstep(0.66, 0.82, ashFine) * (1.0 - crackCore));

    // ---- albedo -----------------------------------------------------------------
    float heatDark = smoothstep(0.0, 0.30, b);
    float3 a = i.albedo * lerp(1.0, float3(0.45, 0.34, 0.26), heatDark) + float3(0.010, 0.004, 0.001) * heatDark;

    float3 cc;
    if (max(i.charTexel.r, max(i.charTexel.g, i.charTexel.b)) > 1.0e-5) {
        cc = i.charTexel;                                   // caller: sampled charred-wood palette
    } else {
        cc = lerp(0.006 + float3(0.001, 0.0007, 0.0005), float3(0.020, 0.016, 0.013), cellC * (0.55 + 0.45 * grain));
        cc *= 0.78 + 0.45 * grain;
    }
    float roastMask = smoothstep(0.46, 0.66, roast + 0.10 * (contact - 0.5)) * (1.0 - ash);
    float3 umber = cc * 2.2 + float3(0.034, 0.018, 0.008) * (0.7 + 0.6 * roast);
    float3 charCol = lerp(cc, umber, saturate(roastMask * 0.80));

    a = lerp(a, charCol, charM);
    a *= lerp(1.0, 0.30, crackCore);
    a *= 1.0 - 0.20 * crackHalo * (1.0 - crackCore);

    float3 ac;
    if (max(i.ashTexel.r, max(i.ashTexel.g, i.ashTexel.b)) > 1.0e-5) {
        ac = i.ashTexel;                                    // caller: sampled ash palette
    } else {
        ac = lerp(float3(0.075, 0.075, 0.072), float3(0.36, 0.345, 0.32), smoothstep(0.25, 0.80, ashNoise));
        ac *= 0.82 + 0.32 * ashFine;
    }
    a = lerp(a, ac, ash);
    a = saturate(a);

    // ---- roughness ----------------------------------------------------------------
    float glazeMask = smoothstep(0.52, 0.78, glaze);
    float r = i.roughness;
    r = lerp(r, 0.86 + 0.07 * (grain - 0.5), charM);
    r = lerp(r, 0.52, charM * glazeMask * 0.55 * (1.0 - ash));
    r = lerp(r, 0.95 + 0.035 * (ashFine - 0.5), ash);
    r = lerp(r, 0.90, crackCore * charM * 0.60);
    r = clamp(r, 0.30, 0.995);

    // ---- embers (deterministic breathing) ------------------------------------------
    float hotspot = smoothstep(0.43, 0.69, pulseF + 0.30 * (contact - 0.5));
    float emberWin = smoothstep(0.22, 0.52, b) * (1.0 - 0.62 * smoothstep(0.86, 1.0, b));
    float emit = crackCore * (0.28 + 0.72 * hotspot) * emberWin * (0.30 + 0.70 * contact);
    float flake = smoothstep(0.66, 0.82, ashFine) * (1.0 - 0.70 * crackCore) * smoothstep(0.38, 0.62, b)
                * (1.0 - 0.85 * smoothstep(0.88, 1.0, b)) * hotspot * (0.20 + 0.80 * contact) * 0.45;
    emit += flake;
    emit += 0.09 * crackHalo * hotspot * emberWin * (0.2 + 0.8 * contact);
    emit += 0.22 * crackCore * hotspot * smoothstep(0.92, 1.0, b) * contact; // residual at progress 1
    emit = saturate(emit);

    float ph = cellC * 37.0 + cellMacro * 13.0;
    float breathe = 0.82 + 0.12 * sin(t * (2.0 + 2.5 * cellC) + ph)
                  + 0.06 * sin(t * 5.3 + P.x * 47.0 + P.z * 39.0 + pulseF * 12.0);
    breathe = clamp(breathe, 0.45, 1.0);
    float glow = saturate(emit * breathe);

    float3 c0 = float3(0.45, 0.012, 0.0005);
    float3 c1 = float3(1.00, 0.16, 0.012);
    float3 c2 = float3(1.00, 0.55, 0.16);
    float3 hotCol = lerp(c0, c1, smoothstep(0.0, 0.45, glow));
    hotCol = lerp(hotCol, c2, smoothstep(0.45, 0.95, glow));
    float3 emission = hotCol * (pow(glow, 1.6) * 8.0 + glow * 0.8) * max(p.emberIntensity, 0.0);

    // ---- indicative local temperature (K) -------------------------------------------
    float T = 300.0 + 360.0 * smoothstep(0.02, 0.28, b) + 300.0 * smoothstep(0.30, 0.65, b);
    T += 520.0 * saturate(glow * 1.2) + 60.0 * smoothstep(0.80, 1.0, b);
    T = 300.0 + (T - 300.0) * (1.0 - 0.30 * smoothstep(0.88, 1.0, b) * (1.0 - glow));

    // ---- char-crack normal relief (finite differences, optional) --------------------
    float3 Nout = N;
#if FLB_ENABLE_RELIEF
    if (p.relief > 1.0e-4) {
        float eps = 0.0012;
        float h0 = flbReliefHeight(P, kind, b, seed);
        float hx = flbReliefHeight(P + float3(eps, 0.0, 0.0), kind, b, seed);
        float hy = flbReliefHeight(P + float3(0.0, eps, 0.0), kind, b, seed);
        float hz = flbReliefHeight(P + float3(0.0, 0.0, eps), kind, b, seed);
        float3 grad = float3(hx - h0, hy - h0, hz - h0) / eps;
        grad -= N * dot(grad, N);
        Nout = normalize(N - grad * p.relief);
    }
#endif

    o.albedo = a; o.roughness = r; o.normal = Nout; o.emission = emission;
    o.burn = b; o.charMask = charM; o.ashMask = ash; o.crackMask = crackCore;
    o.emberMask = glow; o.temperatureK = T; o.contact = contact;
    return o;
}

#endif // FIRELIGHT_LOG_BURN_HLSL

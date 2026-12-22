// =============================================================================
// contact_fire.hlsl — [stage4-contactfire] contact-rooted volumetric fire.
//
// The visible fire body is no longer the legacy final-v13 12-tongue volume
// rigidly translated to the hearth-log centroid.  Every tongue here is rooted
// at a REAL burning Jolt contact point delivered through the b1 arrays filled
// by GameSession::UpdateFireRoots():
//   gRootPos[i]   = (x, y, z contact point [world m], W half-width [m])
//   gRootData[i]  = (H tongue height [m], phase, intensity 0..1,
//                    kind 0 = wood-wood, 1 = wood-hot floor)
//                    [stage6-perf] the GPU cbuffer copy instead stores
//                    1 / max(H, 0.01) in .w (kind is never read by this shader)
//   gRootShape[i] = (leanX [m over full height], leanZ, speed,
//                    sway amplitude [m])
//   gRootParams.x = number of active roots (0..CF_MAX_ROOTS)
//
// The tongue shape / erosion / palette maths is adapted from the accepted
// final-v13 deepFolds model (lfFirePalette, lfVnoise, lfFbm3/4 live in
// legacy_fire.hlsl) and sampled in the same noise frame (pL = p * 1.4286) so
// the grain size matches the accepted fire.  What changes is the anchor:
//   * radial falloff is centred on the contact point at h = 0;
//   * sway and buoyant lean vanish at the foot (they grow with h), so the
//     tongue base cannot slide off the seam;
//   * erosion grows with height: a dense incandescent root in the V-gap
//     between the two logs tears into cooler, translucent curls at the tip.
// The ray is the normal Stage III/IV camera ray clamped at the log depth
// (gSceneDepth), so logs still occlude fire behind them, and the arch-opening
// mask (lfOpeningMask) keeps emission off the masonry.
//
// [stage6-fire] two changes (reports/stage6-fire/README.md):
//   * no hard radial truncation.  The old `core < -0.75` gate cut every tongue
//     at an ellipse (rad = 1.75 r(h)); above h ~ 0.27 the erosion term is large
//     enough for density to stay positive right up to that gate, which showed as
//     a straight cut flank inside the tight per-root AABB.  Tongues now extend
//     into a cooler, translucent outer skirt whose radial window fades smoothly
//     to exactly zero at CF_RADIAL_MAX.  The CPU volume bounds cover the full
//     CF_RADIAL_MAX reach plus sway/lean and an extra margin.
//   * a subtle deterministic smoke plume.  The layer first integrates a soft,
//     fire-lit grey-brown smoke volume that rises from the top of the hot zone
//     toward the arch crown; the flames are then marched in front of / below it
//     with the smoke transmittance carried in.  The smoke coverage is returned
//     in alpha so CompositePS can veil the backdrop behind it.
// =============================================================================
#ifndef FIRELIGHT_CONTACT_FIRE_HLSL
#define FIRELIGHT_CONTACT_FIRE_HLSL

#define CF_MAX_ROOTS 36
#define CF_NOISE_SCALE 1.4285714   // world metres -> accepted-pipeline noise metres
// Radial support of a tongue in units of its local radius r(h).  Must match
// kCfRadialMax in final_renderer.cpp (the AABB is built from this reach).
#define CF_RADIAL_MAX  2.45
#define CF_RADIAL_FADE 1.15        // radial window starts fading here; density == 0 at CF_RADIAL_MAX
// [stage6-perf] Rigorous upper bound of the radial profile below on h in [0,1]:
//   f(h) = (1-h)^0.60 * (0.78 + 0.34 sin(pi min(1.08 h, 1))) <= 0.87134.
// Used only for a conservative early-out; the exact formula is still evaluated
// for every root that survives it, so the rendered density is unchanged.
#define CF_RADIAL_BOUND 0.875

// Returns emitted radiance coefficient; extinction (1/world metre) is returned
// separately.  pW is the world-space sample position.
float3 cfFireSample(float3 pW, float t, float gain, out float extinction) {
    extinction = 0.0;
    int rootCount = (int)gRootParams.x;
    if (rootCount <= 0) return float3(0.0, 0.0, 0.0);

    // [stage6-perf] The two-scale rising turbulence (same fields as final-v13
    // fireSample) is shared by all roots.  It used to be evaluated for every
    // march sample inside the enlarged AABB, even when the sample was not
    // inside any tongue.  It is now evaluated lazily, on the first root that
    // survives the height + conservative reach test below.  The values are
    // bit-identical to the eager version for every sample that reaches a root.
    float3 p = pW * CF_NOISE_SCALE;
    float nContrast = 0.0;
    bool turbReady = false;
    const float2 crownXZ = gRootParams.yz;
    const float merge = gRootParams.w;

    float3 em = float3(0.0, 0.0, 0.0);
    float dens = 0.0;
    [loop] for (int i = 0; i < CF_MAX_ROOTS; ++i) {
        if (i >= rootCount) break;
        float4 rdat = gRootData[i];
        float I = rdat.z;
        if (I < 0.02) continue;
        float4 rp = gRootPos[i];
        float W = max(rp.w, 0.005);

        // Height above the contact point, normalised by this tongue's height.
        // [stage6-perf] .w is the CPU-precomputed 1 / max(H, 0.01) (final_renderer.cpp).
        float h = (pW.y - rp.y) * rdat.w;
        if (h <= 0.0 || h >= 1.0) continue;

        float4 rsh = gRootShape[i];
        float ph = rdat.y;
        float h2 = h * h;
        // [stage6-perf] Conservative reach box.  The tongue centre can move
        // from the contact by lean*h^2 + crown convergence + the full sway
        // amplitude; its half-extent is at most CF_RADIAL_MAX * r(h), and
        // r(h) <= CF_RADIAL_BOUND * W.  A sample outside this box cannot have
        // rad < CF_RADIAL_MAX for this root, so reject it here - before the
        // two sway sines, the r(h) pow/sin and the ellipse evaluation.
        // h*sqrt(h) <= h on (0,1), so the h factor alone bounds the sway here
        // and sqrt(h) is only needed by roots that survive the box.
        float convEarly = merge * h2 * h;
        float reachX = CF_RADIAL_MAX * CF_RADIAL_BOUND * W
                     + abs(rsh.x) * h2 + abs(crownXZ.x - rp.x) * convEarly + 1.48 * abs(rsh.w) * h;
        float reachZ = CF_RADIAL_MAX * 0.80 * CF_RADIAL_BOUND * W
                     + abs(rsh.y) * h2 + abs(crownXZ.y - rp.z) * convEarly * 0.6 + 0.55 * abs(rsh.w) * h2;
        if (abs(pW.x - rp.x) >= reachX || abs(pW.z - rp.z) >= reachZ) continue;

        if (!turbReady) {
            float3 q1 = float3(p.x * 6.3 + 0.35, p.y * 3.15 - t * 2.12, p.z * 6.3 + 1.70);
            float3 q2 = float3(p.x * 13.2 + 3.10, p.y * 6.65 - t * 3.36, p.z * 13.2 + 5.20);
            float n1 = lfFbm4(q1);
            float n2 = lfFbm3(q2);
            float turb = saturate(n1 * 0.615 + n2 * 0.385);
            nContrast = saturate((turb - 0.5) * 3.2 + 0.5);
            turbReady = true;
        }

        float tt = t * rsh.z;
        float hs = sqrt(h);

        // Buoyant sway: lateral displacement relative to the contact.  It is
        // exactly zero at h = 0 (the foot stays welded to the Jolt contact)
        // and grows like h*sqrt(h), so the root cannot drift off the seam.
        float sway = rsh.w * h * hs * (sin(ph + 5.1 * h - tt * 1.9) + 0.48 * sin(ph * 1.6 + 9.4 * h - tt * 3.15));
        // Flame merging: separate diffusion flames rooted on different contact
        // seams are drawn toward the heat-weighted crown axis above the pile
        // (gRootParams.yz), with a buoyant h^3 convergence that is exactly zero
        // at the contact.  The lower tongues stay vertical above their seams;
        // only the upper part leans in and fuses into one crown, like a real
        // buoyant flame plume above a bed.  Depth convergence is weaker (0.6)
        // so the flame fans upward rather than diving back into the pile.
        float conv = gRootParams.w * h * h * h;
        float cx = rp.x + rsh.x * h * h + (gRootParams.y - rp.x) * conv + sway;
        float cz = rp.z + rsh.y * h * h + (gRootParams.z - rp.z) * conv * 0.6 + 0.55 * rsh.w * h * h * sin(ph * 1.3 + 5.6 * h - tt * 1.55);

        // Tongue cross-section: widest just above the seam, tapering upward.
        // r(h=0) = 0.78 W > 0 is the dense root that fills the contact gap.
        float r = W * pow(max(1.0 - h, 0.0), 0.60) * (0.78 + 0.34 * sin(3.14159265 * min(h * 1.08, 1.0)));
        r = max(r, 1.0e-4);
        // [stage6-perf] Same ellipse distance, evaluated without dividing both
        // axes by r: rad = sqrt(ex^2 + ez^2) / r with ez = (pW.z-cz)/0.80.
        // The squared test rejects before the sqrt; survivors pay one divide.
        float ex = pW.x - cx;
        float ez = (pW.z - cz) * 1.25;
        float r2 = ex * ex + ez * ez;
        float reach = CF_RADIAL_MAX * r;
        if (r2 >= reach * reach) continue;
        float rad = sqrt(r2) / r;
        float core = 1.0 - rad;
        // [stage6-fire] was: if (core < -0.75) continue;  (hard elliptical cut at rad=1.75)

        // Erosion: near the contact the tongue is coherent; higher up the
        // turbulence tears it into curls and gaps (amplitude grows with h).
        float tl = saturate(nContrast + 0.060 * sin(ph * 2.2 + h * 9.0 - tt * 2.4 + (pW.x - rp.x) * 11.0));
        float amp = lerp(0.22, 3.80, pow(h, 0.72));
        float dRaw = core * 1.07 + (tl - 0.50) * amp;
        if (dRaw <= 0.0) continue;
        // [stage6-perf] moved below the dRaw reject (pure function of rad, only
        // used by d): no change to any surviving contribution.
        // Soft outer skirt: the torn cool curls thin out and reach exactly zero at CF_RADIAL_MAX.
        float radialWin = 1.0 - smoothstep(CF_RADIAL_FADE, CF_RADIAL_MAX, rad);
        float d = smoothstep(0.0, 0.21, dRaw) * radialWin;
        float fadeBase = smoothstep(0.0, 0.026, h);   // start exactly at the contact, no gap below the foot
        float fadeTip = 1.0 - smoothstep(0.78, 1.0, h);
        d *= fadeBase * fadeTip;
        if (d < 0.0005) continue;

        // Fine incandescent filaments streaming up through the tongue.
        float fine = lfVnoise(float3(p.x * 24.0 + 0.8 * sin(p.z * 15.0 + tt * 1.9),
                                     p.y * 10.5 - tt * 4.4,
                                     p.z * 24.0 + 0.8 * cos(p.x * 17.0 - tt * 1.3)));
        float filaments = smoothstep(0.22, 0.78, fine);
        // Root-to-tip temperature fall: the seat of the flame (h -> 0) is the
        // hottest, golden part; the tip fades to deep orange.
        float heat = saturate(dRaw * 0.95 + 0.025);
        float temp = saturate(heat * (1.0 - 0.57 * h) * (0.72 + 0.28 * tl) * lerp(0.90, 0.985, filaments));
        // The outer skirt is torn, air-entrained flame: it stays cooler and deep orange.
        temp = saturate(temp * lerp(1.0, 0.66, smoothstep(1.05, 2.15, rad)));

        // Deep-fold model of final-v13: cooler translucent pockets between hot
        // incandescent sheets, so the solid log / brick shows through the fire.
        float fine2 = lfVnoise(float3(p.x * 48.0 + 0.9 * cos(p.z * 21.0 - tt * 2.7),
                                      p.y * 20.0 - tt * 6.6,
                                      p.z * 47.0 + 0.9 * sin(p.x * 19.0 + tt * 1.6)));
        float foldField = fine * 0.60 + fine2 * 0.40;
        float folds = smoothstep(0.31, 0.69, foldField);
        d *= lerp(0.075, 1.55, folds);
        temp = saturate(temp * lerp(0.63, 1.065, folds));
        if (d < 0.001) continue;

        float3 c = lfFirePalette(temp);
        // Soot radiates strongly in the hot core, deep orange in the skirts.
        em += c * d * (0.16 + 0.84 * temp * temp) * (0.62 + 0.38 * pow(temp, 4.0)) * I;
        dens += d * I;
    }
    extinction = dens * 3.2;
    return em * gain * 90.0;
}

// -----------------------------------------------------------------------------
// [stage6-fire] Subtle deterministic procedural smoke plume.
// A widening, slowly curling column that rises from the hot zone above the
// flame tips toward the arch crown.  Not a fluid simulation: a soft cone-shaped
// envelope times two upward-advected value-noise octaves, so it is repeatable
// from (position, time) alone.  Returns a dimensionless soft density in [0,1];
// gSmoke.z turns it into extinction per metre.  Density is exactly zero on and
// outside the plume bounds used by the march below.
// -----------------------------------------------------------------------------
float cfSmokeDensity(float3 pW, float t, float baseY, float topY, out float sLayer) {
    float span = max(topY - baseY, 1.0e-3);
    float s = (pW.y - baseY) / span;
    sLayer = saturate(s);
    if (s <= 0.0 || s >= 1.0) return 0.0;
    // Plume axis over the heat-weighted crown (gRootParams.yz): gentle buoyant
    // lean plus a slow lateral curl.
    float sx = s * s;
    // [stage6-fire pass3] bounded tune: a smaller, tighter plume (was 0.065..0.185 m
    // radius, lean 0.040/0.018) so it stays a faint wisp over the hottest zone only.
    float cx = gRootParams.y + 0.028 * sx + 0.014 * s * sin(t * 0.53 + s * 3.9 + 0.7);
    float cz = gRootParams.z + 0.012 * sx + 0.010 * s * sin(t * 0.41 + s * 4.6 + 2.1);
    float rad = lerp(0.048, 0.120, pow(s, 0.88));
    float dx = (pW.x - cx) / rad;
    float dz = (pW.z - cz) / (rad * 0.80);
    float rr = sqrt(dx * dx + dz * dz);
    if (rr >= 1.60) return 0.0;
    float body = exp(-2.3 * rr * rr) * (1.0 - smoothstep(1.00, 1.60, rr));
    // Born just above the flame support, thinning out well below the arch crown, and
    // more transparent with height (pass3: vfade ended at 1.0, no height thinning).
    float vfade = smoothstep(0.0, 0.16, s) * (1.0 - smoothstep(0.44, 0.90, s));
    float thin = lerp(1.0, 0.52, smoothstep(0.10, 0.85, s));
    float env = body * vfade * thin;
    if (env < 0.0015) return 0.0;
    // Two rising, sheared value-noise octaves -> soft billows with holes.
    float3 q1 = float3(pW.x * 7.2 + 0.85 * sin(pW.z * 4.1 + t * 0.19), (pW.y - t * 0.50) * 4.4, pW.z * 7.2 + 2.70);
    float3 q2 = float3(pW.x * 16.5 - 1.10 + 0.6 * sin(pW.y * 11.0 - t * 0.33), (pW.y - t * 0.78) * 9.8, pW.z * 16.5 + 4.30);
    float n = lfVnoise(q1) * 0.64 + lfVnoise(q2) * 0.36;
    float wisp = smoothstep(0.27, 0.72, n + 0.18 * env);
    return env * (0.16 + 0.84 * wisp);
}

float3 cfSmokeLight(float s, float t) {
    // Faint light scattered from the fire below: warm orange-brown at the root of
    // the plume, cooling to a tanned grey-brown toward the crown.  Slow, deterministic
    // glow breathing (no frame history).
    float glow = pow(saturate(1.0 - s), 1.7);
    float breathe = 0.88 + 0.12 * sin(t * 5.1 + s * 4.3) * sin(t * 2.3 + 1.1);
    float3 cool = float3(0.150, 0.136, 0.126);
    float3 warm = float3(0.560, 0.360, 0.210);
    return lerp(cool, warm, glow) * breathe;
}

// Ray-march the contact-rooted tongues along a world-space camera ray.
// rd must be unit length; tScene is the log-surface distance (or 1e9).
// Returns rgb = integrated in-scattered radiance (HDR, fire + fire-lit smoke),
// a = smoke coverage 1 - T_smoke (used by CompositePS to veil the backdrop).
float4 cfContactFireLayer(float3 ro, float3 rd, float tScene, float time, int steps, float jitter) {
    if (gRootParams.x < 0.5) return float4(0.0, 0.0, 0.0, 0.0);

    // Backdrop writes no depth: the opening silhouette keeps fire/smoke off the brick.
    float mask = lfOpeningMask(ro, rd);
    if (mask <= 0.001) return float4(0.0, 0.0, 0.0, 0.0);

    float T = 1.0;
    float3 L = float3(0.0, 0.0, 0.0);

    // ---- [stage6-fire] smoke first.  The plume sits above the flame support
    // (gSmoke.x >= every root's tip) and the camera eye is above the plume, so a
    // ray that crosses both volumes meets smoke nearer than the fire behind it:
    // L = L_smoke + T_smoke * L_fire.  The smoke AABB is generous (density is zero
    // well inside it); the loop is cheap compared to the per-root flame loop.
    float smokeCoverage = 0.0;
    if (gSmoke.z > 0.0 && gSmoke.y > gSmoke.x) {
        // pass3: smoke AABB tightened around the smaller cone (still > maximum reach).
        float3 smin = float3(gRootParams.y - 0.24, gSmoke.x, gRootParams.z - 0.19);
        float3 smax = float3(gRootParams.y + 0.24, gSmoke.y, gRootParams.z + 0.19);
        float3 sinv = 1.0 / rd;
        float3 sta = (smin - ro) * sinv, stb = (smax - ro) * sinv;
        float3 stsm = min(sta, stb), stbg = max(sta, stb);
        float sn = max(max(stsm.x, stsm.y), max(stsm.z, 0.0));
        float sf = min(min(min(stbg.x, stbg.y), stbg.z), tScene);
        if (sf > sn) {
            const int ns = 40;
            float sdt = (sf - sn) / (float)ns;
            float sj = frac(jitter * 1.6180339 + 0.37);
            [loop] for (int k = 0; k < 40; ++k) {
                float ts = sn + ((float)k + sj) * sdt;
                float3 ps = ro + rd * ts;
                float sl;
                float dens = cfSmokeDensity(ps, time, gSmoke.x, gSmoke.y, sl);
                if (dens > 0.0005) {
                    float sExt = dens * gSmoke.z * mask;       // extinction per metre
                    float sa = 1.0 - exp(-sExt * sdt);
                    L += T * sa * cfSmokeLight(sl, time);
                    T *= 1.0 - sa;
                    if (T < 0.02) break;
                }
            }
            smokeCoverage = 1.0 - T;
        }
    }

    // ---- contact-rooted flame tongues over the expanded flame volume ------------
    float3 bmin = gFireBoxMin.xyz, bmax = gFireBoxMax.xyz;
    float3 inv = 1.0 / rd;
    float3 ta = (bmin - ro) * inv, tb = (bmax - ro) * inv;
    float3 tsm = min(ta, tb), tbg = max(ta, tb);
    float fn = max(max(tsm.x, tsm.y), max(tsm.z, 0.0));
    float ff = min(min(min(tbg.x, tbg.y), tbg.z), tScene);
    if (ff <= fn) return float4(L, smokeCoverage);

    int n = clamp(steps, 8, 160);
    float dt = (ff - fn) / (float)n;       // world metres per step
    [loop] for (int i = 0; i < 160; ++i) {
        if (i >= n) break;
        float tt = fn + ((float)i + jitter) * dt;
        float3 pW = ro + rd * tt;
        float ext;
        float3 E = cfFireSample(pW, time, gFireA.y, ext);
        // extinction is per world metre; the legacy calibration is per legacy
        // metre (0.7 world m), so scale it to keep the same optical thickness.
        ext *= mask * CF_NOISE_SCALE * gLegacyMap1.y;
        if (ext > 1.0e-5) {
            float a = 1.0 - exp(-ext * dt);
            L += T * (E * mask) * (a / max(ext, 1.0e-6));
            T *= exp(-ext * dt);
            if (T < 0.008) break;
        }
    }
    return float4(L, smokeCoverage);
}

#endif // FIRELIGHT_CONTACT_FIRE_HLSL

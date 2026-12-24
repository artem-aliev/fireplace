// Firelight v0.2 (mass-sized burn) РІР‚вЂќ native session selftest (console, no D3D).
// Links final_session.cpp + stage4_physics.cpp + Jolt.lib and drives the same
// GameSession the game host uses: settle, pickup (jitter), mouse-plane aim,
// quaternion yaw/pitch, throw, landing, settle, ignition, burning, determinism.
//
// [mass-sized burn] Mass-sized per-log burn:
//   * duration_i = clamp(600 s * (pristine Jolt hull mass_i / 0.80 kg)^0.60, 240 s, 960 s)
//     fixed at enrollment; the 0.80 kg reference piece burns for exactly 600 s
//   * every log uses u_i = burnClock_i / duration_i, burn = 1-(1-u_i)^1.30,
//     is consumed when burnClock_i >= duration_i (shipped 15 logs: 364.18..823.61 s)
//   * every burning log is consumed individually at its OWN finish time:
//     burn = 1.0, terminal ash, no longer a member / heat / flame / light-root
//     source; FuelEndTime = max(bornAt + duration_i); the scripted six finish at
//     365.42/530.55/547.60/585.65/773.85/791.97 s, BurnedOut = 791.967 s
//   * no artificial rebuild serialization: per-log timing is natural (occasional
//     simultaneous pending rebuilds are reported, not hard-gated)
//   * refuel at 540 s: one spare picked from the rack while Burning, thrown into
//     the hearth, heats via real contacts, extends Burning to refuelBornAt + its
//     own duration (~904.55 s for kindling id 7 in the native test)
//   * rekindle after BurnedOut while the ember bed is warm (burn clock resumes)
//   * cold embers do NOT rekindle
//
// Usage: Firelight v0.2GameplaySessionTests.exe [--out report.json] [--trace]
#include "../src/final_session.h"
#include "../src/splitwood_collision.h"
#include "../src/i18n.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

using namespace finalgame;
using firelight::world::LogPose;
using firelight::world::Vec3;
using firelight::world::Quat;

static bool g_trace = false;
static int g_pass = 0, g_fail = 0;
static std::ostringstream g_json;
static std::vector<std::string> g_checks;

static void check(bool ok, const char* name, const std::string& detail = {}) {
    if (ok) ++g_pass; else ++g_fail;
    g_checks.push_back(std::string("{\"name\":\"") + name + "\",\"pass\":" + (ok ? "true" : "false") + ",\"detail\":\"" + detail + "\"}");
    std::printf("[%s] %s %s\n", ok ? "PASS" : "FAIL", name, detail.c_str());
}

static uint64_t fnv(uint64_t h, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    for (size_t i = 0; i < n; ++i) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}
static uint64_t poseDigest(const GameSession& s) {
    uint64_t h = 1469598103934665603ull;
    for (const LogPose& p : s.World().allPoses()) {
        const float f[13] = { (float)p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                              p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, p.held ? 1.0f : 0.0f, p.sleeping ? 1.0f : 0.0f };
        h = fnv(h, f, sizeof(f));
    }
    return h;
}
static std::string hex64(uint64_t v) { char b[32]; std::snprintf(b, sizeof(b), "%016llX", (unsigned long long)v); return b; }
static std::string f6(double v) { char b[64]; std::snprintf(b, sizeof(b), "%.6f", v); return b; }

static void dumpPose(const char* tag, const LogPose& p) {
    std::printf("  %s id=%u pos=(%.4f,%.4f,%.4f) q=(%.4f,%.4f,%.4f,%.4f) v=(%.3f,%.3f,%.3f) w=(%.2f,%.2f,%.2f) held=%d inWorld=%d sleeping=%d\n",
                tag, p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, p.angularVelocity.x, p.angularVelocity.y, p.angularVelocity.z,
                (int)p.held, (int)p.inWorld, (int)p.sleeping);
}

// [burn] shared deterministic throw script (same values as the host's --capture / live E2E)
struct Throw { float aimX, aimZ, yawDeg, pitchDeg; };
static const Throw kThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};
// The deterministic refuel throw validated for the spare log that follows ids 11, 10, 12 (id 7).
static const Throw kRefuelThrow = { 0.10f, 0.05f, 96.0f, -8.0f };

// One scripted gentle throw -> wait until that log sleeps (or 1500 steps).  Returns the log id or 0.
static uint32_t ScriptedThrowToRest(GameSession& s, const Throw& t, int* stepsOut = nullptr, bool* inHearthOut = nullptr) {
    if (!s.TryPickDefault()) return 0;
    const uint32_t id = s.HoldId();
    s.SetAimOrientationDeg(t.yawDeg, t.pitchDeg);
    s.SetAimFromPlane(t.aimX, t.aimZ);
    if (!s.Release(true)) return 0;
    int steps = 0;
    for (; steps < 1500; ++steps) {
        s.StepFixed();
        if (s.World().logPose(id).sleeping) break;
    }
    if (stepsOut) *stepsOut = steps;
    if (inHearthOut) *inHearthOut = GameSession::InHearth(s.World().logPose(id).position);
    return id;
}

// Fresh settled session -> three scripted throws -> ReadyToIgnite -> ignite.
static bool PlayToIgnite(GameSession& s) {
    for (int k = 0; k < 3; ++k) {
        if (ScriptedThrowToRest(s, kThrows[k]) == 0) return false;
    }
    for (int i = 0; i < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    if (s.GetPhase() != Phase::ReadyToIgnite) return false;
    return s.TryIgnite();
}

// Step while Burning until the combustion clock reaches `target` or the phase ends.
static double StepBurningTo(GameSession& s, double target, int maxSteps = 60 * 2000) {
    for (int i = 0; i < maxSteps && s.GetPhase() == Phase::Burning && s.BurnTime() < target; ++i) s.StepFixed();
    return s.BurnTime();
}
static double StepToBurnedOut(GameSession& s, int maxSteps = 60 * 2000) {
    for (int i = 0; i < maxSteps && s.GetPhase() == Phase::Burning; ++i) s.StepFixed();
    return s.BurnTime();
}

// ---- [burn geometry] geometry helpers for the burn-deformation checks --------
// The "visible envelope" is the AABB of the very vertices the vertex shader
// draws: split-mesh hull vertices scaled by the render state's effective
// bodyDims (buttRadius*radialScale, 2*halfLength*axialScale) and rotated by the
// body quaternion.  The Jolt hull is built from the same vertices with the same
// scale, so the live collider's tight AABB (World::logColliderBounds, hull
// vertices + convex radius) must equal it to within the convex radius (~0.7 mm).
struct Bounds3 { Vec3 mn; Vec3 mx; };

static Bounds3 LogVisualEnvelope(const LogPose& p) {
    const auto& mv = firelight::world::splitwood_assets::kVariants[p.meshVariant];
    const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
    const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
    Bounds3 b{ { 1.0e9f, 1.0e9f, 1.0e9f }, { -1.0e9f, -1.0e9f, -1.0e9f } };
    for (std::size_t i = 0; i < mv.hull_count; ++i) {
        const auto& h = mv.hull[i];
        const Vec3 w = GameSession::QRotate(p.orientation, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float x = w.x + p.position.x, y = w.y + p.position.y, z = w.z + p.position.z;
        b.mn.x = std::min(b.mn.x, x); b.mn.y = std::min(b.mn.y, y); b.mn.z = std::min(b.mn.z, z);
        b.mx.x = std::max(b.mx.x, x); b.mx.y = std::max(b.mx.y, y); b.mx.z = std::max(b.mx.z, z);
    }
    return b;
}

// Same envelope computed ONLY from the GPU frame data (GameRenderState): this
// is what VSMain's splitMeshScale() really multiplies the mesh by.
static Bounds3 LogRenderEnvelope(const GameRenderState& rs, int slot) {
    const int mv = (int)std::lround(rs.bodyXform[slot].w);
    const auto& v = firelight::world::splitwood_assets::kVariants[std::clamp(mv, 0, 3)];
    const float kx = rs.bodyDims[slot].y / v.length_m;
    const float kr = rs.bodyDims[slot].x / v.r0_m;
    const auto& q4 = rs.bodyQuat[slot];
    const Quat q{ q4.x, q4.y, q4.z, q4.w };
    const auto& p = rs.bodyPose[slot];
    Bounds3 b{ { 1.0e9f, 1.0e9f, 1.0e9f }, { -1.0e9f, -1.0e9f, -1.0e9f } };
    for (std::size_t i = 0; i < v.hull_count; ++i) {
        const auto& h = v.hull[i];
        const Vec3 w = GameSession::QRotate(q, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float x = w.x + p.x, y = w.y + p.y, z = w.z + p.z;
        b.mn.x = std::min(b.mn.x, x); b.mn.y = std::min(b.mn.y, y); b.mn.z = std::min(b.mn.z, z);
        b.mx.x = std::max(b.mx.x, x); b.mx.y = std::max(b.mx.y, y); b.mx.z = std::max(b.mx.z, z);
    }
    return b;
}

static float BoundsDelta(const Bounds3& a, const Bounds3& b) {
    return std::max({ std::fabs(a.mn.x - b.mn.x), std::fabs(a.mn.y - b.mn.y), std::fabs(a.mn.z - b.mn.z),
                      std::fabs(a.mx.x - b.mx.x), std::fabs(a.mx.y - b.mx.y), std::fabs(a.mx.z - b.mx.z) });
}
static float BoundsDiag(const Bounds3& b) {
    return std::sqrt((b.mx.x - b.mn.x) * (b.mx.x - b.mn.x) + (b.mx.y - b.mn.y) * (b.mx.y - b.mn.y) +
                     (b.mx.z - b.mn.z) * (b.mx.z - b.mn.z));
}
static Bounds3 ColliderEnvelope(const firelight::world::World& w, std::uint32_t id) {
    Bounds3 b{};
    if (!w.logColliderBounds(id, b.mn, b.mx)) { b.mn = { 0, 0, 0 }; b.mx = { 0, 0, 0 }; }
    return b;
}
// Highest vertex of a log's VISIBLE transformed hull within `radius` (horizontal)
// of (x,z).  Used to prove a Jolt contact really lies on visible supporting
// geometry rather than on an invisible old hull.
static float SupportVisibleTopNear(const LogPose& p, float x, float z, float radius) {
    const auto& mv = firelight::world::splitwood_assets::kVariants[p.meshVariant];
    const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
    const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
    float top = -1.0e9f;
    for (std::size_t i = 0; i < mv.hull_count; ++i) {
        const auto& h = mv.hull[i];
        const Vec3 w = GameSession::QRotate(p.orientation, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
        const float dx = w.x + p.position.x - x, dz = w.z + p.position.z - z;
        if (dx * dx + dz * dz <= radius * radius) top = std::max(top, w.y + p.position.y);
    }
    return top;
}

int main(int argc, char** argv) {
    std::string outPath;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--out" && i + 1 < argc) outPath = argv[++i];
        else if (std::string(argv[i]) == "--trace") g_trace = true;
    }
    g_json << "{\n";
    // =====================================================================
    // 0. [i18n / Stage XI] UI language selection + catalogue invariants.
    //    Pure functions only: no global Windows language setting is read or changed.
    // =====================================================================
    {
        using namespace firelight::i18n;
        Lang parsedLang = Lang::En; bool isAuto = false;
        bool ok = ParseRequest(L"auto", parsedLang, isAuto) && isAuto
               && ParseRequest(L" RU ", parsedLang, isAuto) && !isAuto && parsedLang == Lang::Ru
               && ParseRequest(L"En", parsedLang, isAuto) && !isAuto && parsedLang == Lang::En
               && ParseRequest(L"\tru\n", parsedLang, isAuto) && !isAuto && parsedLang == Lang::Ru
               && !ParseRequest(L"de", parsedLang, isAuto) && !ParseRequest(L"", parsedLang, isAuto)
               && !ParseRequest(L"auto ru", parsedLang, isAuto) && !ParseRequest(nullptr, parsedLang, isAuto);
        check(ok, "i18n_parse_lang_request_accepts_auto_ru_en_case_insensitively_and_rejects_others", "");
    }
    {
        using namespace firelight::i18n;
        const wchar_t* ruPref[] = { L"ru-RU" };
        const wchar_t* enPref[] = { L"en-US", L"de-DE" };
        const wchar_t* ukPref[] = { L"uk-UA" };
        const wchar_t* mixedPref[] = { L"en-US", L"ru-RU" };
        const wchar_t* oddPref[] = { L"bur-RU", L"rus" };
        bool ok = ClassifyUiLanguage(0x0419u, nullptr, 0) == Lang::Ru
               && ClassifyUiLanguage(0x0409u, ruPref, 1) == Lang::Ru
               && ClassifyUiLanguage(0x0409u, enPref, 2) == Lang::En
               && ClassifyUiLanguage(0x0422u, ukPref, 1) == Lang::En
               && ClassifyUiLanguage(0x0422u, nullptr, 0) == Lang::En
               && ClassifyUiLanguage(0x0409u, mixedPref, 2) == Lang::Ru
               && ClassifyUiLanguage(0x0409u, oddPref, 2) == Lang::En
               && ClassifyUiLanguage(0u, nullptr, 0) == Lang::En
               && PrimarySubtagIsRussian(L"ru") && PrimarySubtagIsRussian(L"RU-ru") && PrimarySubtagIsRussian(L"ru_RU")
               && !PrimarySubtagIsRussian(L"rus") && !PrimarySubtagIsRussian(L"bur-RU") && !PrimarySubtagIsRussian(nullptr);
        check(ok, "i18n_windows_ui_classification_russian_by_LANG_RUSSIAN_or_primary_ru_else_english", "");
    }
    {
        using namespace firelight::i18n;
        WindowsLanguageInfo ruWin; ruWin.language = Lang::Ru; ruWin.defaultUiLangId = 0x0419u; ruWin.defaultLocale = L"ru-RU"; ruWin.preferred = L"ru-RU";
        WindowsLanguageInfo enWin; enWin.language = Lang::En; enWin.defaultUiLangId = 0x0409u; enWin.defaultLocale = L"en-US"; enWin.preferred = L"en-US";
        const Selection a = SelectLanguage(L"en", L"ru", ruWin);
        const Selection b = SelectLanguage(L"auto", L"en", ruWin);
        const Selection c = SelectLanguage(L"auto", L"de", ruWin);
        const Selection d = SelectLanguage(L"auto", nullptr, enWin);
        const Selection e = SelectLanguage(L"ru", L"en", enWin);
        const Selection f = SelectLanguage(L"auto", L"auto", enWin);
        const Selection g = SelectLanguage(nullptr, L"ru", enWin);
        bool ok = a.language == Lang::En && a.source == Source::Cli && !a.requestedAuto
               && b.language == Lang::En && b.source == Source::Env && !b.envInvalid
               && c.language == Lang::Ru && c.source == Source::Windows && c.envInvalid
               && d.language == Lang::En && d.source == Source::Windows && !d.envInvalid
               && e.language == Lang::Ru && e.source == Source::Cli
               && f.language == Lang::En && f.source == Source::Windows && !f.envInvalid
               && g.language == Lang::Ru && g.source == Source::Env;
        check(ok, "i18n_selection_precedence_explicit_cli_over_env_over_windows_invalid_env_ignored", "");
        const std::wstring logAuto = FormatSelectionLog(c, ruWin);
        const std::wstring logEnv = FormatSelectionLog(b, ruWin);
        const std::wstring logCli = FormatSelectionLog(e, enWin);
        bool logOk = logAuto == L"lang: selected=ru (Windows UI language 0x0419 ru-RU; preferred: ru-RU)"
                  && logEnv == L"lang: selected=en (Windows UI language 0x0419 ru-RU; preferred: ru-RU; override FIRELIGHT_LANG=en)"
                  && logCli == L"lang: selected=ru (Windows UI language 0x0409 en-US; preferred: en-US; override --lang ru)";
        check(logOk, "i18n_selection_log_names_selected_language_windows_ui_and_override", "");
    }
    {
        using namespace firelight::i18n;
        // Every catalogue entry is present in both columns; the English column
        // never leaks Cyrillic; Russian entries are actually Russian.
        int ruCyrillic = 0, enCyrillic = 0, empty = 0;
        const int total = (int)StrId::Count;
        for (int i = 0; i < total; ++i) {
            const wchar_t* ru = T((StrId)i, Lang::Ru);
            const wchar_t* en = T((StrId)i, Lang::En);
            if (!ru || !*ru || !en || !*en) ++empty;
            auto hasCyr = [](const wchar_t* s) { for (; s && *s; ++s) if (*s >= 0x0400 && *s <= 0x04FF) return true; return false; };
            if (hasCyr(ru)) ++ruCyrillic;
            if (hasCyr(en)) ++enCyrillic;
        }
        char det[160]; std::snprintf(det, sizeof(det), "strings=%d ruCyrillic=%d enCyrillic=%d empty=%d", total, ruCyrillic, enCyrillic, empty);
        check(total >= 100 && empty == 0 && enCyrillic == 0 && ruCyrillic >= total - 5,
              "i18n_catalogue_complete_english_column_has_no_cyrillic_russian_is_russian", det);
        bool wordsOk = std::wstring(T(StrId::HudBurningStats, Lang::En)) == L"BURNING  ·  %ls / %ls  ·  heat %d%%  ·  burning: %d  ·  ash: %d"
                    && std::wstring(T(StrId::HudBurnedWarm, Lang::En)) == L"BURNED OUT  ·  %ls  ·  EMBERS ARE HOT — DROP A LOG IN THE FIREBOX"
                    && std::wstring(T(StrId::HudBurnedCold, Lang::En)) == L"BURNED OUT  ·  %ls  ·  EMBERS ARE COLD — PLACE 3 FRESH LOGS IN THE FIREBOX (%d/3)"
                    && std::wstring(T(StrId::ProgReady, Lang::En)) == L"Ready"
                    && std::wstring(T(StrId::ProgCompilingShaders, Lang::En)) == L"Compiling shaders"
                    && std::wstring(T(StrId::SplashTitle, Lang::En)) == L"Firelight — preparing to start"
                    && std::wstring(T(StrId::HudBurningStats, Lang::Ru)) == L"ГОРИТ  ·  %ls / %ls  ·  жар %d %%  ·  в огне: %d  ·  спеклось: %d"
                    && std::wstring(T(StrId::ProgReady, Lang::Ru)) == L"Готово";
        check(wordsOk, "i18n_spot_checks_english_and_russian_user_wording", "");
        SetCurrent(Lang::Ru);
        bool ruCur = Current() == Lang::Ru && std::wstring(T(StrId::ProgReady)) == L"Готово";
        SetCurrent(Lang::En);
        bool enCur = Current() == Lang::En && std::wstring(T(StrId::ProgReady)) == L"Ready";
        check(ruCur && enCur, "i18n_current_language_switches_all_callers", "");
    }
    GameSession s;
    s.SetSeed(7.0f);
    check(s.World().valid(), "world_valid", s.World().valid() ? std::string(s.World().engineName()) : s.World().lastError());
    check(s.World().logCount() == 15, "log_count_15", std::to_string(s.World().logCount()));
    char buf[768];
    // [mass-sized burn] mass-sized burn constants: 10 minutes is the horizon of the
    // 0.80 kg reference piece only; every log gets its own duration from its
    // pristine Jolt hull mass.  (A process-level env override must not be set.)
    {
        char b[256];
        std::snprintf(b, sizeof(b), "kBurnRefDuration=%.1f kBurnRefMassKg=%.2f p=%.2f clamp=[%.0f,%.0f] burn(0.80kg)=%.9f kBurnEnd=%.3f kEmberTau=%.1f kRekindleEmber=%.3f burnScale=%.2f",
                      kBurnRefDuration, kBurnRefMassKg, kBurnMassExponent, kBurnDurationMin, kBurnDurationMax, BurnDurationForMass(kBurnRefMassKg),
                      (double)kBurnEnd, kEmberTau, (double)kRekindleEmber, s.BurnScale());
        check(kBurnRefDuration == 600.0 && kBurnRefMassKg == 0.80 && kBurnMassExponent == 0.60 && kBurnDurationMin == 240.0 && kBurnDurationMax == 960.0 &&
              std::fabs(BurnDurationForMass(kBurnRefMassKg) - 600.0) < 1.0e-12 && kBurnEnd == 1.0f && kEmberTau > 30.0 && kRekindleEmber > 0.0f && s.BurnScale() == 1.0,
              "mass_sized_burn_constants_reference_0.80kg_is_600s", b);
    }
    {
        // Pure mapping: monotone, follows the documented power law inside the
        // clamps, clamps at both ends, and treats invalid mass as the reference.
        bool mono = true; double prev = 0.0;
        // Strictly increasing strictly inside the clamps; the clamped ends are
        // checked separately below (they are flat, by definition of a clamp).
        const double ms[] = { 0.20, 0.30, 0.35, 0.50, 0.65, 0.80, 1.00, 1.25, 1.60 };
        for (double m : ms) { const double d = BurnDurationForMass(m); if (!(d > prev)) mono = false; prev = d; }
        const double d035 = BurnDurationForMass(0.35);
        const double want035 = 600.0 * std::pow(0.35 / 0.80, 0.60);
        const bool lawOk = std::fabs(d035 - want035) < 1.0e-9 && std::fabs(BurnDurationForMass(1.30) - 600.0 * std::pow(1.30 / 0.80, 0.60)) < 1.0e-9;
        const bool clampOk = BurnDurationForMass(0.01) == kBurnDurationMin && BurnDurationForMass(100.0) == kBurnDurationMax &&
                             BurnDurationForMass(0.10) == kBurnDurationMin && BurnDurationForMass(3.0) == kBurnDurationMax;
        const bool invalidOk = BurnDurationForMass(0.0) == 600.0 && BurnDurationForMass(-1.0) == 600.0 &&
                               BurnDurationForMass(std::numeric_limits<double>::quiet_NaN()) == 600.0 &&
                               BurnDurationForMass(std::numeric_limits<double>::infinity()) == 600.0;
        std::snprintf(buf, sizeof(buf), "burn(0.35kg)=%.4f want=%.4f burn(1.30kg)=%.4f clamp(0.10kg)=%.1f clamp(3.0kg)=%.1f invalid->reference=%d",
                      d035, want035, BurnDurationForMass(1.30), BurnDurationForMass(0.10), BurnDurationForMass(3.0), (int)invalidOk);
        check(mono && lawOk && clampOk && invalidOk, "burn_duration_mapping_is_monotone_power_law_clamped_with_reference_fallback", buf);
    }
    // [mass-sized burn] per-log golden expectations measured from the PRISTINE
    // world (Jolt hull mass after initial settle).  Filled below; later checks
    // compare the session's enrollment-time duration / mass against them.
    double expectedMass[16] = {}, expectedDur[16] = {};

    // ---- 1. initial settle ------------------------------------------------------
    bool settled = s.SettleAll(600);
    std::snprintf(buf, sizeof(buf), "steps=%llu t=%.3f asleep=%d active=%d", (unsigned long long)s.World().stepIndex(), s.World().timeSeconds(), s.AsleepCount(), s.ActiveCount());
    check(settled && s.AsleepCount() == 15, "initial_settle_all_15_asleep", buf);
    if (g_trace) for (const LogPose& p : s.World().allPoses()) dumpPose("initial", p);
    {
        int rackOk = 0, hearthOk = 0;
        for (const LogPose& p : s.World().allPoses()) {
            if (p.id <= 12) { if (p.position.x > 0.7f && p.position.x < 1.5f && p.position.y > 0.2f) ++rackOk; }
            else if (GameSession::InHearth(p.position)) ++hearthOk;
        }
        std::snprintf(buf, sizeof(buf), "rack=%d hearth=%d", rackOk, hearthOk);
        check(rackOk == 12 && hearthOk == 3, "initial_layout_rack12_hearth3", buf);
    }
    std::snprintf(buf, sizeof(buf), "energy t=%.3f poseDigest=%s", s.World().timeSeconds(), hex64(poseDigest(s)).c_str());
    g_json << "\"initial\":{\"steps\":" << s.World().stepIndex() << ",\"time\":" << s.World().timeSeconds() << ",\"poseDigest\":\"" << hex64(poseDigest(s)) << "\"},\n";
    {
        // [mass-sized burn] Actual wood-size mapping of the 15 shipped logs: the
        // duration comes from each log's own pristine Jolt hull mass (variant
        // geometry scaled to its own spec x 560 kg/m^3), NOT from a per-id table.
        // The four splitwood variants must be strictly ordered: kindling
        // shortest < quarter ash < quarter oak < half-split longest.
        double vMin[4] = { 1.0e9, 1.0e9, 1.0e9, 1.0e9 }, vMax[4] = { 0.0, 0.0, 0.0, 0.0 };
        int vCount[4] = {};
        bool posMass = true, durationMatchesLaw = true;
        for (int id = 1; id <= 15; ++id) {
            const LogPose p = s.World().logPose((std::uint32_t)id);
            expectedMass[id] = (double)p.mass;
            expectedDur[id] = BurnDurationForMass((double)p.mass);
            if (!(p.mass > 0.0f) || p.meshVariant < 0 || p.meshVariant > 3) { posMass = false; continue; }
            if (std::fabs(expectedDur[id] - 600.0 * std::pow((double)p.mass / kBurnRefMassKg, kBurnMassExponent)) > 1.0e-9) durationMatchesLaw = false;
            vCount[p.meshVariant]++;
            vMin[p.meshVariant] = std::min(vMin[p.meshVariant], expectedDur[id]);
            vMax[p.meshVariant] = std::max(vMax[p.meshVariant], expectedDur[id]);
        }
        const bool countsOk = vCount[0] == 3 && vCount[1] == 3 && vCount[2] == 5 && vCount[3] == 4;
        const bool orderOk = vMax[3] < vMin[1] && vMax[1] < vMin[0] && vMax[0] < vMin[2];
        const bool rangeOk = vMin[3] > 340.0 && vMax[2] < 840.0 && vMin[3] < 380.0 && vMax[2] > 800.0;
        std::snprintf(buf, sizeof(buf), "kindling[%d] %.2f..%.2f s | quarter_ash[%d] %.2f..%.2f | quarter_oak[%d] %.2f..%.2f | half_birch[%d] %.2f..%.2f | all15 %.2f..%.2f s",
                      vCount[3], vMin[3], vMax[3], vCount[1], vMin[1], vMax[1], vCount[0], vMin[0], vMax[0], vCount[2], vMin[2], vMax[2],
                      *std::min_element(expectedDur + 1, expectedDur + 16), *std::max_element(expectedDur + 1, expectedDur + 16));
        check(posMass && durationMatchesLaw && countsOk && orderOk && rangeOk, "shipped_15_logs_durations_follow_real_hull_mass_kindling_shortest_half_longest", buf);
        g_json << "\"durations\":[";
        for (int id = 1; id <= 15; ++id) {
            const LogPose p = s.World().logPose((std::uint32_t)id);
            g_json << (id > 1 ? "," : "") << "{\"id\":" << id << ",\"variant\":" << p.meshVariant << ",\"massKg\":" << f6(expectedMass[id])
                   << ",\"durationSec\":" << f6(expectedDur[id]) << "}";
        }
        g_json << "],\n";
    }

    // ---- 2. pickup: body leaves the solver, deterministic +-10 deg jitter ---------
    const uint64_t digestBeforePick = poseDigest(s);
    const uint32_t expectPick = s.World().suggestPickLog();
    const LogPose beforePick = s.World().logPose(expectPick);
    check(s.TryPickDefault(), "pickup_default");
    const uint32_t pickId = s.HoldId();
    const float jitDeg = s.World().heldJitterYaw(pickId) * 180.0f / 3.14159265358979f;
    std::snprintf(buf, sizeof(buf), "id=%u jitter=%.5f deg held=%d inWorld=%d logsInWorld=%d", pickId, jitDeg, (int)s.World().isHeld(pickId), (int)s.World().logPose(pickId).inWorld, (int)s.World().lastStepStats().inWorldLogs);
    check(pickId >= 1 && pickId <= 12 && std::fabs(jitDeg) <= 10.0001f && std::fabs(jitDeg) > 1.0e-4f && s.IsHolding(), "pickup_spare_log_with_pm10_jitter", buf);
    {
        LogPose p = s.World().logPose(pickId);
        dumpPose("held-after-pick", p);
        const Quat expectQ = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, jitDeg * 3.14159265358979f / 180.0f), beforePick.orientation);
        const float dq = std::fabs(std::fabs(p.orientation.x * expectQ.x + p.orientation.y * expectQ.y + p.orientation.z * expectQ.z + p.orientation.w * expectQ.w) - 1.0f);
        const float angleDeg = 2.0f * std::acos(std::min(1.0f, std::fabs(p.orientation.x * beforePick.orientation.x + p.orientation.y * beforePick.orientation.y + p.orientation.z * beforePick.orientation.z + p.orientation.w * beforePick.orientation.w))) * 180.0f / 3.14159265358979f;
        std::snprintf(buf, sizeof(buf), "pickupSerial=%llu jitter=%.5f deg, measured pose turn=%.5f deg, quatMatchErr=%.2e", (unsigned long long)s.World().pickupSerial(), jitDeg, angleDeg, dq);
        check(expectPick == pickId && dq < 2.0e-4f && std::fabs(angleDeg - std::fabs(jitDeg)) < 0.05f, "pickup_turned_like_a_toss_about_world_Y", buf);
    }

    // ---- 3. held body ignores collisions while dragged through the room ----------
    {
        int othersMoved = 0;
        std::uint32_t stepsRun = 0;
        for (int i = 0; i < 40; ++i) {
            const float t = (float)i / 39.0f;
            s.SetAimFromPlane(1.10f - 1.30f * t, 0.20f - 0.25f * t);
            s.StepFixed(); ++stepsRun;
            const LogPose p = s.World().logPose(pickId);
            if (!p.held || p.inWorld) { check(false, "held_stays_out_of_solver"); break; }
            if (g_trace && i < 4) dumpPose("drag", p);
        }
        LogPose p = s.World().logPose(pickId);
        std::snprintf(buf, sizeof(buf), "after %u steps held=%d inWorld=%d pos=(%.3f,%.3f,%.3f) others_asleep=%d", stepsRun, (int)p.held, (int)p.inWorld, p.position.x, p.position.y, p.position.z, s.AsleepCount());
        check(p.held && !p.inWorld && s.AsleepCount() == 14, "held_log_excluded_from_solver_while_dragged", buf);
        (void)digestBeforePick; (void)othersMoved;
    }

    // ---- 4. mouse XZ + arrow yaw/pitch are quaternion rotations ------------------
    {
        s.SetAimFromPlane(0.20f, 0.15f);
        LogPose p0 = s.World().logPose(pickId);
        float yaw0 = 0, pitch0 = 0;
        s.AimAngles(yaw0, pitch0);
        const float jr = s.World().heldJitterYaw(pickId);
        const Quat aim0 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p0.orientation);
        bool leftOk = s.TurnYaw(-3.0f * kAimStepDeg);
        s.SetAimFromPlane(0.33f, -0.02f);
        LogPose p1 = s.World().logPose(pickId);
        float yaw1 = 0, pitch1 = 0; s.AimAngles(yaw1, pitch1);
        const Quat aim1 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p1.orientation);
        const Quat expect = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -3.0f * kAimStepDeg * 3.14159265f / 180.0f), aim0);
        const float dq = std::fabs(std::fabs(aim1.x * expect.x + aim1.y * expect.y + aim1.z * expect.z + aim1.w * expect.w) - 1.0f);
        std::snprintf(buf, sizeof(buf), "yaw %.2f->%.2f deg quatMatchErr=%.2e", yaw0, yaw1, dq);
        check(leftOk && dq < 2.0e-4f, "arrow_left_rotates_aim_quat_about_world_Y", buf);
        check(std::fabs(p1.position.x - 0.33f) < 1e-4f && std::fabs(p1.position.z + 0.02f) < 1e-4f && std::fabs(p1.position.y - kHoldPlaneY) < 1e-4f,
              "mouse_plane_moves_held_body_xz", "pos=(" + f6(p1.position.x) + "," + f6(p1.position.y) + "," + f6(p1.position.z) + ")");
        bool upOk = s.TiltPitch(+2.0f * kAimStepDeg);
        bool upOk2 = s.TiltPitch(+2.0f * kAimStepDeg);
        LogPose p2 = s.World().logPose(pickId);
        float yaw2 = 0, pitch2 = 0; s.AimAngles(yaw2, pitch2);
        float cr[3] = { 1.0f, 0.0f, 0.0f };
        CameraRightAxis(kCameraAzimuthDeg, cr[0], cr[1], cr[2]);
        const Quat aim2 = GameSession::QMul(GameSession::QAxisAngle(0, 1, 0, -jr), p2.orientation);
        const Quat expectP = GameSession::QMul(GameSession::QAxisAngle(cr[0], cr[1], cr[2], +32.0f * 3.14159265f / 180.0f), aim1);
        const float dqP = std::fabs(std::fabs(aim2.x * expectP.x + aim2.y * expectP.y + aim2.z * expectP.z + aim2.w * expectP.w) - 1.0f);
        int accepted = 0;
        for (int i = 0; i < 20; ++i) { if (s.TiltPitch(+kAimStepDeg)) ++accepted; }
        float yaw3 = 0, pitch3 = 0; s.AimAngles(yaw3, pitch3);
        std::snprintf(buf, sizeof(buf), "pitch %.2f -> %.2f deg, after +160deg more: %.2f deg (%d edits accepted, limit stops the rest; quatMatchErr=%.2e)", pitch0, pitch2, pitch3, accepted, dqP);
        check(upOk && upOk2 && std::fabs(pitch2 - pitch0) > 20.0f && std::fabs(pitch3) > 55.0f && std::fabs(pitch3) <= 68.5f && accepted <= 6 && dqP < 2.0e-4f, "arrow_up_dn_pitch_about_camera_right_clamped", buf);
        const Vec3 ax = GameSession::QRotate(p2.orientation, { 0, 1, 0 });
        std::snprintf(buf, sizeof(buf), "poseAxis=(%.3f,%.3f,%.3f) expectYaw=%.1f expectPitch=%.1f", ax.x, ax.y, ax.z, yaw2, pitch2);
        check(std::fabs(ax.y - std::sin(pitch2 * 3.14159265f / 180.0f)) < 0.03f, "held_body_pose_carries_quaternion_rotation", buf);
    }

    // ---- 5. release with velocity: real flight, contact, settle ------------------
    {
        s.SetAimFromPlane(0.10f, 0.16f);
        s.SetAimOrientationDeg(180.0f, -8.0f);
        LogPose pre = s.World().logPose(pickId);
        const bool rel = s.Release(true);
        const ActionInfo ai = s.LastAction();
        LogPose post = s.World().logPose(pickId);
        std::snprintf(buf, sizeof(buf), "release=%d id=%u v=(%.3f,%.3f,%.3f) w=(%.3f,%.3f,%.3f) jitter already in pose", (int)rel, ai.logId, ai.velocity.x, ai.velocity.y, ai.velocity.z, ai.angularVelocity.x, ai.angularVelocity.y, ai.angularVelocity.z);
        check(rel && post.inWorld && !post.held && pre.held && std::fabs(post.orientation.x - pre.orientation.x) < 1e-4f, "release_reinserts_held_body_with_velocity", buf);
        double maxSpeed = 0.0; int firstContactStep = -1; int asleepStep = -1; int touchedLog = 0;
        g_json << "\"throw\":{\"releaseVelocity\":[" << ai.velocity.x << "," << ai.velocity.y << "," << ai.velocity.z << "],\"releaseAngular\":[" << ai.angularVelocity.x << "," << ai.angularVelocity.y << "," << ai.angularVelocity.z << "],\"trajectory\":[";
        bool firstTraj = true;
        for (int i = 0; i < 720; ++i) {
            s.StepFixed();
            LogPose p = s.World().logPose(pickId);
            const float sp = std::sqrt(p.linearVelocity.x * p.linearVelocity.x + p.linearVelocity.y * p.linearVelocity.y + p.linearVelocity.z * p.linearVelocity.z);
            if (sp > maxSpeed) maxSpeed = sp;
            bool logContact = false;
            for (const auto& c : s.World().contacts()) if (c.bodyA == pickId || c.bodyB == pickId) { logContact = true; break; }
            if (logContact && firstContactStep < 0) firstContactStep = i + 1;
            if (logContact) ++touchedLog;
            if (g_trace && i < 30) { std::printf("   flight step %d: ", i + 1); dumpPose("", p); }
            if (i < 400 && (i % 2) == 0) { if (!firstTraj) g_json << ","; firstTraj = false; g_json << "[" << p.position.x << "," << p.position.y << "," << p.position.z << "]"; }
            if (p.sleeping && asleepStep < 0 && firstContactStep > 0) { asleepStep = i + 1; break; }
        }
        LogPose fin = s.World().logPose(pickId);
        const bool inHearth = GameSession::InHearth(fin.position);
        std::snprintf(buf, sizeof(buf), "contactStep=%d contactSteps=%d asleepAt=%d rest=(%.4f,%.4f,%.4f) inHearth=%d placed=%d settledPlaced=%d phase=%ls",
                      firstContactStep, touchedLog, asleepStep, fin.position.x, fin.position.y, fin.position.z, (int)inHearth, s.PlacedCount(), s.PlacedSettledCount(), PhaseNameW(s.GetPhase()));
        check(firstContactStep > 0 && asleepStep > 0 && inHearth, "thrown_log_flies_contacts_and_settles_in_hearth", buf);
        g_json << "],\"rest\":[" << fin.position.x << "," << fin.position.y << "," << fin.position.z << "],\"firstContactStep\":" << firstContactStep << ",\"asleepStep\":" << asleepStep << ",\"maxSpeed\":" << maxSpeed << ",\"inHearth\":" << (inHearth ? "true" : "false") << "},\n";
    }

    // ---- 6. scripted playthrough -> ignite -> ten-minute burn -> ash / embers ----
    s.Reset();
    s.SetSeed(7.0f);
    s.SettleAll(600);
    int totalFlightSteps = 0;
    int throwSteps[3] = { 0, 0, 0 };
    for (int k = 0; k < 3; ++k) {
        const uint32_t idGuess = s.World().suggestPickLog();
        int steps = 0; bool inHearth = false;
        const uint32_t id = ScriptedThrowToRest(s, kThrows[k], &steps, &inHearth);
        throwSteps[k] = steps; totalFlightSteps += steps;
        LogPose p = s.World().logPose(id ? id : idGuess);
        std::snprintf(buf, sizeof(buf), "id=%u steps=%d asleep=%d pos=(%.4f,%.4f,%.4f) inHearth=%d placed=%d settled=%d phase=%ls", id, steps, (int)p.sleeping, p.position.x, p.position.y, p.position.z, (int)inHearth, s.PlacedCount(), s.PlacedSettledCount(), PhaseNameW(s.GetPhase()));
        check(id != 0 && p.sleeping && inHearth, ("scripted_throw_" + std::to_string(k + 1) + "_settles_in_hearth").c_str(), buf);
        g_json << "\"throw" << (k + 1) << "\":{\"id\":" << id << ",\"steps\":" << steps << ",\"pos\":[" << p.position.x << "," << p.position.y << "," << p.position.z << "]},\n";
    }
    {
        int waitSteps = 0;
        for (; waitSteps < 600 && s.GetPhase() != Phase::ReadyToIgnite; ++waitSteps) s.StepFixed();
        std::snprintf(buf, sizeof(buf), "extra settle steps=%d placed=%d settled=%d asleep=%d phase=%ls", waitSteps, s.PlacedCount(), s.PlacedSettledCount(), s.AsleepCount(), PhaseNameW(s.GetPhase()));
        check(s.GetPhase() == Phase::ReadyToIgnite, "pile_relaxes_after_last_impact_gate_opens", buf);
    }
    check(s.GetPhase() == Phase::ReadyToIgnite && s.PlacedCount() >= 3 && s.PlacedSettledCount() >= 3, "three_settled_hearth_logs_unlock_ignition", std::string("phase=") + std::to_string((int)s.GetPhase()));
    const uint64_t readyDigest = poseDigest(s);
    const bool ignited = s.TryIgnite();
    check(ignited && s.GetPhase() == Phase::Burning, "space_gate_ignites_to_burning", std::string("phase=") + std::to_string((int)s.GetPhase()));
    double initialExpectedEnd = 0.0;
    {
        // [mass-sized burn] Each of the six enrolled logs must carry the duration
        // implied by its OWN pristine hull mass (not a shared 600 s horizon).
        std::string ids, perLog;
        double expEnd = 0.0, minD = 1.0e9, maxD = 0.0; bool durationsOk = true; int nm = 0;
        for (int id = 1; id <= 15; ++id) if (s.IsBurningMember((std::uint32_t)id)) {
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            ++nm;
            if (!ids.empty()) ids += ","; ids += std::to_string(id);
            char sub[96];
            std::snprintf(sub, sizeof(sub), " %d(m=%.5f,d=%.3f)", id, tb.burnMassKg, tb.burnDuration);
            perLog += sub;
            if (std::fabs(tb.burnDuration - expectedDur[id]) > 1.0e-9 || std::fabs(tb.burnMassKg - expectedMass[id]) > 1.0e-6 || tb.bornAt != 0.0) durationsOk = false;
            expEnd = std::max(expEnd, tb.bornAt + tb.burnDuration);
            minD = std::min(minD, tb.burnDuration); maxD = std::max(maxD, tb.burnDuration);
        }
        initialExpectedEnd = expEnd;
        std::snprintf(buf, sizeof(buf), "members=[%s]%s | fuelEnd=%.3f expectedMax(bornAt+duration)=%.3f minDur=%.3f maxDur=%.3f",
                      ids.c_str(), perLog.c_str(), s.FuelEndTime(), expEnd, minD, maxD);
        check(nm == 6 && durationsOk && std::fabs(s.FuelEndTime() - expEnd) < 1.0e-9 && expEnd > 780.0 && expEnd < 800.0 && (maxD - minD) > 400.0,
              "six_batch_members_get_distinct_mass_sized_durations_fuel_end_is_max", buf);
    }
    g_json << "\"ready\":{\"placed\":" << s.PlacedCount() << ",\"settled\":" << s.PlacedSettledCount() << ",\"poseDigest\":\"" << hex64(readyDigest) << "\",\"ignited\":" << (ignited ? "true" : "false") << "},\n\"burn\":{\"refDuration\":" << kBurnRefDuration << ",\"expectedEnd\":" << f6(initialExpectedEnd) << ",\"samples\":[";

    // [mass-sized burn] Marks extended past the old 600 s horizon: the scripted
    // six finish one by one at ~365 (kindling), ~530, ~547, ~586, ~774 and
    // ~792 s (half-split).  The loop runs to BurnedOut, with a guard well above
    // the heaviest ship log's horizon.
    const double marks[] = { 1, 2, 3, 5, 10, 20, 30, 60, 120, 180, 240, 300, 360, 420, 480, 510, 540, 560, 580, 590, 595, 598, 600, 620, 650, 700, 750, 770, 780, 790, 791, 792, 795, 810 };
    const int nMarks = (int)(sizeof(marks) / sizeof(marks[0]));
    int markIdx = 0; bool firstSample = true;
    float maxHeat = 0.0f, maxBurn = 0.0f; int peakFlames = 0, peakRoots = 0; double firstFlameT = -1.0, firstRootT = -1.0;
    double burnAt60 = -1, burnAt300 = -1, burnAt540 = -1, heatAt60 = -1; int flamesAt60 = -1, rootsAt60 = -1;
    int burnSteps = 0;
    double worstCurveErr = 0.0; long long curveSamples = 0;
    double consumedAt[16] = {};
    std::uint64_t prevRev[16] = {}; bool prevSleeping[16] = {}; bool prevConsumed[16] = {};
    for (int id = 1; id <= 15; ++id) {
        prevRev[id] = s.World().logShapeRevision((std::uint32_t)id);
        prevSleeping[id] = s.World().logPose((std::uint32_t)id).sleeping;
        prevConsumed[id] = s.Thermal()[(size_t)(id - 1)].consumed;
    }
    long long rebuildEvents = 0, wakeEvents = 0, multiRebuildSteps = 0, multiWakeSteps = 0;
    int maxRebuildsInStep = 0, maxWakesInStep = 0;
    for (int i = 0; i < 60 * 1000 && s.GetPhase() == Phase::Burning; ++i) {
        s.StepFixed(); ++burnSteps;
        const double bt = s.BurnTime();
        int rebLogs = 0, wakes = 0;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            const std::uint64_t rev = s.World().logShapeRevision((std::uint32_t)id);
            const long long drev = (long long)rev - (long long)prevRev[id];
            if (drev > 0) { ++rebLogs; rebuildEvents += drev; }
            const LogPose pose = s.World().logPose((std::uint32_t)id);
            if (tb.bornAt >= 0.0) {
                if (prevSleeping[id] && !pose.sleeping) { ++wakes; ++wakeEvents; }
                if (tb.consumed) {
                    if (std::fabs(tb.burnClock - tb.burnDuration) > 1.0e-9 || tb.burn < 1.0 - 1.0e-12) worstCurveErr = 9.0;
                    if (!prevConsumed[id]) consumedAt[id] = bt;
                } else if (s.IsBurningMember((std::uint32_t)id)) {
                    // Per-log normalized progress: burn_i = 1-(1-u_i)^1.30 with
                    // u_i = burnClock_i / burnDuration_i (not burnClock/600).
                    const double u = tb.burnClock / tb.burnDuration;
                    const double expected = (u >= 1.0) ? 1.0 : 1.0 - std::pow(1.0 - u, 1.30);
                    worstCurveErr = std::max(worstCurveErr, std::fabs(tb.burn - expected)); ++curveSamples;
                }
            }
            prevRev[id] = rev; prevSleeping[id] = pose.sleeping; prevConsumed[id] = tb.consumed;
        }
        if (rebLogs > 1) ++multiRebuildSteps;
        if (wakes > 1) ++multiWakeSteps;
        maxRebuildsInStep = std::max(maxRebuildsInStep, rebLogs);
        maxWakesInStep = std::max(maxWakesInStep, wakes);
        maxHeat = std::max(maxHeat, s.MeanHeat()); maxBurn = std::max(maxBurn, s.MeanBurn());
        peakFlames = std::max(peakFlames, (int)s.Flames().size());
        peakRoots = std::max(peakRoots, (int)s.FireRoots().size());
        if (firstFlameT < 0.0 && !s.Flames().empty()) firstFlameT = bt;
        if (firstRootT < 0.0 && !s.FireRoots().empty()) firstRootT = bt;
        while (markIdx < nMarks && bt + 1.0e-9 >= marks[markIdx]) {
            if (!firstSample) g_json << ",";
            firstSample = false;
            g_json << "{\"t\":" << f6(bt) << ",\"mark\":" << marks[markIdx] << ",\"heat\":" << f6(s.MeanHeat()) << ",\"burn\":" << f6(s.MeanBurn()) << ",\"flames\":" << s.Flames().size()
                   << ",\"roots\":" << s.FireRoots().size() << ",\"burning\":" << s.BurningCount() << ",\"consumed\":" << s.ConsumedCount() << "}";
            if (marks[markIdx] == 60) { burnAt60 = s.MeanBurn(); heatAt60 = s.MeanHeat(); flamesAt60 = (int)s.Flames().size(); rootsAt60 = (int)s.FireRoots().size(); }
            if (marks[markIdx] == 300) burnAt300 = s.MeanBurn();
            if (marks[markIdx] == 540) burnAt540 = s.MeanBurn();
            ++markIdx;
        }
    }
    const double tOut = s.BurnTime();
    g_json << "],\"burnout\":" << f6(tOut) << ",\"maxHeat\":" << f6(maxHeat) << ",\"maxBurn\":" << f6(maxBurn) << ",\"peakFlames\":" << peakFlames << ",\"peakRoots\":" << peakRoots
           << ",\"rebuildEvents\":" << rebuildEvents << ",\"wakeEvents\":" << wakeEvents << ",\"multiRebuildSteps\":" << multiRebuildSteps << ",\"multiWakeSteps\":" << multiWakeSteps
           << ",\"maxRebuildsInStep\":" << maxRebuildsInStep << ",\"maxWakesInStep\":" << maxWakesInStep << ",\"consumedAt\":[";
    for (int id = 1; id <= 15; ++id) g_json << (id > 1 ? "," : "") << f6(consumedAt[id]);
    g_json << "]},\n";
    std::snprintf(buf, sizeof(buf), "burnTime=%.3f phase=%ls maxHeat=%.3f maxBurn=%.3f peakFlames=%d peakRoots=%d firstFlameT=%.3f firstRootT=%.3f", tOut, PhaseNameW(s.GetPhase()), maxHeat, maxBurn, peakFlames, peakRoots, firstFlameT, firstRootT);
    check(burnSteps > 60 && maxHeat > 0.5f && peakFlames > 5 && firstFlameT > 0.0 && firstFlameT < 3.0 && firstRootT > 0.0 && firstRootT < 2.0, "burning_heats_from_real_contacts_and_spawns_flames", buf);
    std::snprintf(buf, sizeof(buf), "per-log curve samples=%lld worstErr=%.3e meanBurn@60=%.4f @300=%.4f @540=%.4f (logs differ by design)", curveSamples, worstCurveErr, burnAt60, burnAt300, burnAt540);
    check(worstCurveErr < 1.0e-9 && curveSamples > 100000, "every_log_burn_is_the_pow_1_30_curve_of_its_own_mass_sized_duration", buf);
    std::snprintf(buf, sizeof(buf), "at 60 s: heat=%.3f flames=%d roots=%d", heatAt60, flamesAt60, rootsAt60);
    check(heatAt60 > 0.9 && flamesAt60 > 5 && rootsAt60 > 10, "visible_flames_and_contact_roots_at_60s_despite_burn_0.128", buf);
    {
        // [mass-sized burn] The batch must NOT finish together: record each fuel
        // log's consumption clock, verify it is its own bornAt + duration (+ the
        // tiny contact-gate lag), that the six times are distinct, and that the
        // phase flips to BurnedOut exactly when the last one is consumed.
        double lastConsumed = -1.0, lagMax = 0.0, lagMin = 1.0e9;
        int fuelN = 0, fuelConsumed = 0; bool horizonOk = true; std::vector<double> ct; std::string perLog;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            ++fuelN;
            if (!tb.consumed) continue;
            ++fuelConsumed;
            const double lag = consumedAt[id] - (tb.bornAt + expectedDur[id]);
            lagMin = std::min(lagMin, lag); lagMax = std::max(lagMax, lag);
            if (lag < -1.0e-9 || lag > 2.0) horizonOk = false;
            if (std::fabs(tb.burnDuration - expectedDur[id]) > 1.0e-9 || std::fabs(tb.burnMassKg - expectedMass[id]) > 1.0e-6) horizonOk = false;
            if (std::fabs(tb.burnClock - tb.burnDuration) > 1.0e-9 || std::fabs(tb.burn - 1.0) > 1.0e-12) horizonOk = false;
            ct.push_back(consumedAt[id]); lastConsumed = std::max(lastConsumed, consumedAt[id]);
            char sub[72]; std::snprintf(sub, sizeof(sub), " %d:%.3f(+%.3f)", id, consumedAt[id], lag); perLog += sub;
        }
        std::sort(ct.begin(), ct.end());
        double minGap = 1.0e9; for (size_t k = 1; k < ct.size(); ++k) minGap = std::min(minGap, ct[k] - ct[k - 1]);
        std::snprintf(buf, sizeof(buf), "burnout=%.4f s phase=%ls consumed=%d/%d lastConsumedAt=%.4f expectedLast=%.4f gateLag[min=%.4f max=%.4f] finishGapMin=%.3f s | finish clocks:%s",
                      tOut, PhaseNameW(s.GetPhase()), fuelConsumed, fuelN, lastConsumed, initialExpectedEnd, lagMin, lagMax, minGap, perLog.c_str());
        check(s.GetPhase() == Phase::BurnedOut && fuelConsumed == 6 && fuelN == 6 && lastConsumed > 0.0 && std::fabs(tOut - lastConsumed) < 1.0e-9 &&
              horizonOk && tOut > initialExpectedEnd - 1.0e-6 && tOut - initialExpectedEnd <= 2.0 && minGap > 1.0 && ct.size() == 6 && ct.front() < 400.0 && ct.back() > 780.0,
              "single_batch_burns_out_at_the_last_mass_sized_log_not_together", buf);
        g_json << "\"finishOrder\":[";
        for (size_t k = 0; k < ct.size(); ++k) g_json << (k ? "," : "") << f6(ct[k]);
        g_json << "],\n";
    }

    // per-log terminal state
    int consumed = 0, consumedBurnOne = 0, activeLeft = 0; std::string ashIds, notConsumed;
    for (int id = 1; id <= 15; ++id) {
        const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
        if (tb.consumed) {
            ++consumed; if (tb.burn >= 1.0 - 1e-12) ++consumedBurnOne;
            if (!ashIds.empty()) ashIds += ","; ashIds += std::to_string(id);
        } else if (tb.bornAt >= 0.0 || tb.burn > 0.0) { if (!notConsumed.empty()) notConsumed += ","; notConsumed += std::to_string(id); }
        if (s.IsBurningMember((std::uint32_t)id)) ++activeLeft;
    }
    std::snprintf(buf, sizeof(buf), "consumed=[%s] burn==1:%d activeMembers=%d BurningCount=%d ConsumedCount=%d notConsumed=[%s]", ashIds.c_str(), consumedBurnOne, activeLeft, s.BurningCount(), s.ConsumedCount(), notConsumed.c_str());
    check(consumed == 6 && consumedBurnOne == 6 && activeLeft == 0 && s.BurningCount() == 0 && s.ConsumedCount() == 6 && s.MeanBurn() == 0.0f, "all_six_logs_consumed_burn_eq_1_terminal_not_active", buf);
    check(s.Flames().empty() && s.FireRoots().empty() && s.MeanHeat() == 0.0f, "no_flame_particles_or_fire_roots_after_all_consumed", "flames=" + std::to_string(s.Flames().size()) + " roots=" + std::to_string(s.FireRoots().size()));
    // [burn geometry] The final collapse replaces every hull with its low coal
    // lump in the consumption step; the lumps then settle under gravity, so wait
    // for the ember bed to come to rest before asserting the all-asleep state.
    int ashSettleSteps = 0;
    for (; ashSettleSteps < 240 && s.AsleepCount() < 15; ++ashSettleSteps) s.StepFixed();
    {
        std::snprintf(buf, sizeof(buf), "emberHeat=%.4f emberCount=%d EmbersWarm=%d asleep=%d active=%d settleSteps=%d", s.EmberHeat(), s.EmberCount(), (int)s.EmbersWarm(), s.AsleepCount(), s.ActiveCount(), ashSettleSteps);
        check(s.EmbersWarm() && s.EmberHeat() > 0.85f && s.EmberCount() == 6 && s.AsleepCount() == 15 && s.ActiveCount() == 0 && s.World().logCount() == 15, "ember_bed_residual_heat_and_ash_bodies_at_rest", buf);
    }
    {
        // render state: consumed logs are fully converted (burn 1), carry ZERO live fire/heat, and spawn no roots
        GameRenderState rs; s.BuildRenderState(rs);
        int ashSlots = 0, ashFlagsOk = 0, ashZeroFire = 0, ashBurnOne = 0, ashStillWarm = 0; float ashEmberSum = 0.0f; int flagsOk = 0;
        const auto& ids = s.World().logIds();
        for (int i = 0; i < rs.bodyCount; ++i) {
            const int id = (int)ids[(size_t)i];
            const SimBody& tb = s.Thermal()[(size_t)(id - 1)];
            const unsigned fl = (unsigned)std::lround(rs.bodyFuelInfo[i].w);
            if (tb.consumed) {
                ++ashSlots;
                if ((fl & 1u) == 0u && (fl & 2u) != 0u && (fl & 4u) != 0u) ++ashFlagsOk;
                if (rs.bodyFuel[i].z == 0.0f && rs.bodyThermal[i].z == 0.0f && rs.bodyThermal[i].x == 0.0f) ++ashZeroFire;
                if (rs.bodyFuel[i].x == 1.0f && rs.bodyDims[i].z == 1.0f) ++ashBurnOne;
                ashEmberSum += rs.bodyFuel[i].w;
                if (rs.bodyFuel[i].w > 0.05f) ++ashStillWarm;
            } else if (fl & 1u) ++flagsOk;
        }
        std::snprintf(buf, sizeof(buf), "roots=%d flames=%d ashSlots=%d flagsOk=%d zeroFire=%d burnOne=%d activeFlags=%d ashStillWarm=%d bodyFuel[ash].w.sum=%.3f burningCount=%d consumedCount=%d fuelEnd=%.2f emberHeat=%.3f viewMode=%d",
                      rs.rootCount, rs.flameCount, ashSlots, ashFlagsOk, ashZeroFire, ashBurnOne, flagsOk, ashStillWarm, ashEmberSum, rs.burningCount, rs.consumedCount, rs.fuelEndClockSeconds, rs.emberHeat, rs.viewMode);
        // [mass-sized burn] The six ash slots finish at different times, so their
        // residual emberHeat differs (early ashes have cooled more): the old
        // "sum > 5" (six * >0.83) no longer holds.  All six must still be warm
        // (>0.05 each), the hottest >0.85, and the sum > 2.0 (observed ~2.48).
        check(rs.rootCount == 0 && rs.flameCount == 0 && ashSlots == 6 && ashFlagsOk == 6 && ashZeroFire == 6 && ashBurnOne == 6 && flagsOk == 0 && ashStillWarm == 6 && ashEmberSum > 2.0f && rs.burningCount == 0 && rs.consumedCount == 6 &&
              std::fabs((double)rs.fuelEndClockSeconds - s.FuelEndTime()) < 1.0e-3 && std::fabs((double)rs.fuelEndClockSeconds - initialExpectedEnd) < 0.05 && rs.emberHeat > 0.85f && rs.viewMode == 1,
              "render_state_ash_is_terminal_zero_fire_and_exposes_ember_telemetry", buf);
    }
    {
        // ember bed cools only on the combustion clock, phase stays BurnedOut, no resurrection
        double emberAt[5] = {}; int k = 0;
        for (int i = 0; i < 60 * 900; ++i) {
            s.StepFixed();
            if ((i + 1) % (60 * 180) == 0 && k < 5) emberAt[k++] = s.EmberHeat();
        }
        bool allBurnOne = true; for (int id = 1; id <= 15; ++id) { const SimBody& tb = s.Thermal()[(size_t)(id - 1)]; if (tb.consumed && tb.burn < 1.0 - 1e-12) allBurnOne = false; }
        std::snprintf(buf, sizeof(buf), "emberHeat after 180/360/540/720/900 s = %.4f/%.4f/%.4f/%.4f/%.4f phase=%ls burnClock=%.3f consumed=%d", emberAt[0], emberAt[1], emberAt[2], emberAt[3], emberAt[4], PhaseNameW(s.GetPhase()), s.BurnTime(), s.ConsumedCount());
        check(s.GetPhase() == Phase::BurnedOut && emberAt[0] < 0.80 && emberAt[1] < emberAt[0] && emberAt[2] < emberAt[1] && emberAt[4] < kRekindleEmber && !s.EmbersWarm() && allBurnOne && s.ConsumedCount() == 6 && std::fabs(s.BurnTime() - tOut) < 1e-9, "embers_cool_while_burned_out_without_resurrection", buf);
        g_json << "\"bcool\":{\"emberAfter180\":" << emberAt[0] << ",\"emberAfter360\":" << emberAt[1] << ",\"emberAfter540\":" << emberAt[2] << ",\"emberAfter720\":" << emberAt[3] << ",\"emberAfter900\":" << emberAt[4] << "},\n";
    }

    // ---- 7. refuel at 540 s: add a rack log while Burning -> fire continues past the original batch's deadline ----
    {
        GameSession r; r.SetSeed(7.0f); r.SettleAll(600);
        const bool rIgn = PlayToIgnite(r);
        check(rIgn && r.GetPhase() == Phase::Burning, "refuel_scenario_ignites", std::string("phase=") + std::to_string((int)r.GetPhase()));
        StepBurningTo(r, 540.0);
        // [mass-sized burn] At 540 s the two lightest of the scripted six (the
        // kindling id 10 and the lighter quarter ash id 12) are ALREADY ash;
        // the other four are at different collapse stages (not one shared 95 %).
        double minB = 1.0, maxB = 0.0; int mem = 0, already = 0; double maxBorn = -1.0; bool stageSpread = false;
        std::string state;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed) { ++already; continue; }
            if (!r.IsBurningMember((std::uint32_t)id)) continue;
            ++mem; minB = std::min(minB, tb.burn); maxB = std::max(maxB, tb.burn); maxBorn = std::max(maxBorn, tb.bornAt);
            char sub[72]; std::snprintf(sub, sizeof(sub), " %d:burn=%.3f/stage=%d", id, tb.burn, r.World().logBurnStage((std::uint32_t)id)); state += sub;
            const int st = r.World().logBurnStage((std::uint32_t)id);
            if (st == 16 || st == 17 || st == 18 || st == 19) stageSpread = true; // at least one mid/late half-split log
        }
        std::snprintf(buf, sizeof(buf), "bt=%.3f phase=%ls burningMembers=%d alreadyAsh=%d burn[min=%.4f max=%.4f] fuelEnd=%.3f %s | members:%s",
                      r.BurnTime(), PhaseNameW(r.GetPhase()), mem, already, minB, maxB, r.FuelEndTime(), stageSpread ? "stageSpread=1" : "stageSpread=0", state.c_str());
        check(mem == 4 && already == 2 && r.ConsumedCount() == 2 && maxBorn == 0.0 && (maxB - minB) > 0.15 && minB > 0.70 && maxB > 0.95 && stageSpread &&
              std::fabs(r.FuelEndTime() - initialExpectedEnd) < 1.0e-6,
              "at_540s_kindling_and_one_ash_are_already_ash_other_four_at_different_stages_fuelend_is_heaviest", buf);
        const bool picked = r.TryPickDefault();
        const uint32_t rid = r.HoldId();
        check(picked && r.IsHolding() && r.GetPhase() == Phase::Burning && rid >= 1 && rid <= 12, "rack_pick_allowed_while_burning", std::string("picked=") + std::to_string((int)picked) + " id=" + std::to_string(rid) + " phaseCode=" + std::to_string((int)r.GetPhase()));
        r.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        r.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool rrel = r.Release(true);
        check(rrel && r.GetPhase() == Phase::Burning && r.BurningCount() == 4, "release_while_burning_keeps_existing_fire", std::string("release=") + std::to_string((int)rrel) + " burning=" + std::to_string(r.BurningCount()));
        int joinSteps = -1; double joinClock = -1.0;
        for (int i = 0; i < 240; ++i) {
            r.StepFixed();
            const SimBody& nb = r.Thermal()[(size_t)(rid - 1)];
            if (joinSteps < 0 && r.IsBurningMember(rid) && nb.nsrc > 0) { joinSteps = i + 1; joinClock = r.BurnTime(); }
        }
        // [burn geometry] A landed log can be woken again when a neighbouring
        // shrinking hull is rebuilt (the pile has to settle onto the new hull);
        // it sleeps again ~0.55 s later.  Wait for that sleep before checking.
        int refuelSettleSteps = 0;
        for (; refuelSettleSteps < 240 && !r.World().logPose(rid).sleeping; ++refuelSettleSteps) r.StepFixed();
        const SimBody& nb = r.Thermal()[(size_t)(rid - 1)];
        const LogPose np = r.World().logPose(rid);
        std::snprintf(buf, sizeof(buf), "id=%u joinedContactAtStep=%d bt_join=%.3f refuelSettleSteps=%d rest=(%.4f,%.4f,%.4f) asleep=%d heat=%.4f burn=%.4f clock=%.3f bornAt=%.4f", rid, joinSteps, joinClock, refuelSettleSteps, np.position.x, np.position.y, np.position.z, (int)np.sleeping, nb.heat, nb.burn, nb.burnClock, nb.bornAt);
        check(joinSteps > 0 && r.IsBurningMember(rid) && !nb.consumed && r.IsHolding() == false && np.sleeping && GameSession::InHearth(np.position), "refuel_log_enrolls_lands_in_hearth_and_sleeps", buf);
        // [burn geometry] At 540 s the original six logs have collapsed to low
        // charcoal lumps, so the fresh log lands on the hearth slab in front of
        // them: three slab contact patches (0.6 each) -> equilibrium heat
        // 1-exp(-1.15*1.8) = 0.874 instead of the old invisible-pedestal > 0.9.
        check(nb.heat > 0.8 && nb.burn > 0.004 && nb.burn < 0.02 && nb.burnClock > 2.5 && r.BurningCount() == 5 && std::fabs(nb.bornAt - 540.0) < 0.05 &&
              std::fabs(nb.burnDuration - expectedDur[rid]) < 1.0e-9 && std::fabs(nb.burnMassKg - expectedMass[rid]) < 1.0e-6 && std::fabs(nb.burnDuration - 600.0) > 20.0,
              "refuel_log_heats_via_real_contacts_and_starts_own_progress",
              "heat=" + f6(nb.heat) + " burn=" + f6(nb.burn) + " burnClock=" + f6(nb.burnClock) + " bornAt=" + f6(nb.bornAt) +
              " refuelMass=" + f6(nb.burnMassKg) + " refuelDuration=" + f6(nb.burnDuration) + " (not 600)");
        // originals kept their own clocks / own horizons and are not reset by the refuel
        bool origOk = true; double origMin = 1.0, origMax = 0.0; int origLive = 0;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)rid) continue;
            const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt == 0.0 && r.IsBurningMember((std::uint32_t)id)) {
                ++origLive; origMin = std::min(origMin, tb.burn); origMax = std::max(origMax, tb.burn);
                const double u = tb.burnClock / tb.burnDuration;
                const double expected = (u >= 1.0) ? 1.0 : 1.0 - std::pow(1.0 - u, 1.30);
                if (tb.burnClock < 540.0 || tb.bornAt != 0.0 || std::fabs(tb.burn - expected) > 1.0e-9 || std::fabs(tb.burnDuration - expectedDur[id]) > 1.0e-9) origOk = false;
            }
        }
        // [mass-sized burn] FuelEndTime is the max over every log's own bornAt+duration:
        // here the fresh kindling piece (bornAt ~540 + ~364 s) becomes the latest.
        const double refuelProjectedEnd = nb.bornAt + expectedDur[rid];
        const double wantFuelEnd = std::max(initialExpectedEnd, refuelProjectedEnd);
        check(origOk && origLive == 4 && origMin > 0.70 && origMax > 0.95 && (origMax - origMin) > 0.15 && std::fabs(r.FuelEndTime() - wantFuelEnd) < 1.0e-6 && r.FuelEndTime() > 900.0,
              "refuel_does_not_reset_other_logs_and_extends_fuel_end_to_refuel_bornAt_plus_its_own_duration",
              "origBurn[min=" + f6(origMin) + " max=" + f6(origMax) + "] origLive=" + std::to_string(origLive) + " initialEnd=" + f6(initialExpectedEnd) +
              " refuelProjectedEnd=" + f6(refuelProjectedEnd) + " (id=" + std::to_string(rid) + " dur=" + f6(expectedDur[rid]) + ") fuelEnd=" + f6(r.FuelEndTime()));
        {
            GameRenderState rr; r.BuildRenderState(rr);
            int slot = -1; const auto& ids = r.World().logIds();
            for (int i = 0; i < rr.bodyCount; ++i) if ((int)ids[(size_t)i] == (int)rid) slot = i;
            const bool slotOk = slot >= 0 && rr.bodyFuel[slot].z > 0.99f && rr.bodyFuel[slot].w == 0.0f && (std::lround(rr.bodyFuelInfo[slot].w) & 1) != 0 && (std::lround(rr.bodyFuelInfo[slot].w) & 2) == 0 && rr.bodyThermal[slot].z > 0.5f;
            std::snprintf(buf, sizeof(buf), "slot=%d fire=%.3f heat=%.3f flags=%ld burn=%.4f burningCount=%d viewMode=%d", slot, rr.bodyFuel[slot].z, rr.bodyThermal[slot].x, std::lround(rr.bodyFuelInfo[slot].w), rr.bodyFuel[slot].x, rr.burningCount, rr.viewMode);
            check(slotOk && rr.burningCount == 5 && rr.viewMode == 1 && rr.fuelEndClockSeconds > 900.0f && std::fabs((double)rr.fuelEndClockSeconds - r.FuelEndTime()) < 1.0e-2,
                  "render_state_shows_five_live_members_and_refuel_extended_deadline", buf);
        }
        {
            // [burn geometry / jitter audit] late-burn refuel (540 s, old
            // logs at ~95 % burn = stage 19/20: thin ~2 cm radius remnants).  The
            // fresh log must rest on REAL visible supports: the hearth slab/floor
            // itself or the remaining VISIBLE wood hull of an old log (possibly
            // both).  With the staged collider the deterministic landing point is
            // supported by wood + slab, so every cached contact is verified against
            // its visible support surface (slab top 0.012 / floor 0.0 / highest
            // visible hull vertex of the partner within 35 mm horizontally)
            // instead of assuming slab-only contact.  Invisible full-size hulls
            // would give wood contacts centimetres above the shrunken partner hull
            // -> worstWoodGap > 0.0035 m, which still fails.
            const auto cs = r.LogContactSources(rid);
            const Bounds3 fb = ColliderEnvelope(r.World(), rid);
            int floorP = 0, woodP = 0; float woodW = 0.0f, worstWoodGap = -1.0e9f, worstFloorGap = -1.0e9f;
            for (const auto& c : cs) {
                if (c.other >= 1u && c.other <= 15u) {
                    ++woodP; woodW += c.w;
                    const LogPose partner = r.World().logPose(c.other);
                    const float top = SupportVisibleTopNear(partner, c.x, c.z, 0.035f);
                    worstWoodGap = std::max(worstWoodGap, c.y - top);
                } else if (c.other == 1005u) { ++floorP; worstFloorGap = std::max(worstFloorGap, c.y - 0.012f); }
                else if (c.other == 1001u) { ++floorP; worstFloorGap = std::max(worstFloorGap, c.y - 0.0f); }
            }
            const float bottomGap = fb.mn.y - 0.012f;
            const bool onSlab = (floorP > 0) && worstFloorGap <= 0.0035f && std::fabs(bottomGap) <= 0.0035f;
            const bool onWood = (woodP > 0) && worstWoodGap <= 0.0035f && bottomGap >= -0.005f && bottomGap <= 1.0f;
            std::snprintf(buf, sizeof(buf), "lateRefuel: contacts=%zu floorPatches=%d woodPatches=%d woodWeight=%.2f worstFloorGap=%.5f worstWoodGap=%.5f colliderBottomAboveSlab=%.5f sleeping=%d heat=%.4f",
                          cs.size(), floorP, woodP, woodW, worstFloorGap, worstWoodGap, bottomGap, (int)np.sleeping, nb.heat);
            check(cs.size() >= 1 && (onSlab || onWood) &&
                  (woodP == 0 || worstWoodGap <= 0.0035f) && (floorP == 0 || worstFloorGap <= 0.0035f),
                  "lateburn_refuel_rests_on_visible_wood_or_slab_not_on_the_old_full_hulls", buf);
            g_json << "\"refuelLateBurn\":{\"contacts\":" << cs.size() << ",\"woodPatches\":" << woodP << ",\"woodWeight\":" << f6(woodW)
                   << ",\"worstFloorGap\":" << f6(worstFloorGap) << ",\"worstWoodGap\":" << f6(worstWoodGap) << ",\"colliderBottomAboveSlab\":" << f6(bottomGap) << "},\n";
        }
        // [mass-sized burn] Desynchronized finish: at 605 s the two light originals
        // (kindling + lighter ash) and the oak are already ash, while the
        // quarter ash id 13 is on its last seconds and BOTH half-split logs
        // (stages 16-19) are still burning.  The refueled log keeps its own clock.
        StepBurningTo(r, 605.0);
        int oldConsumed = 0, oldActive = 0, oldBurnOne = 0; std::string oldIds;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)rid) continue;
            const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed) { ++oldConsumed; if (tb.burn >= 1.0 - 1e-12) ++oldBurnOne; if (!oldIds.empty()) oldIds += ","; oldIds += std::to_string(id); }
            if (r.IsBurningMember((std::uint32_t)id)) ++oldActive;
        }
        const SimBody& nb2 = r.Thermal()[(size_t)(rid - 1)];
        const double burnAt605 = nb2.burn;          // value at the 605 s checkpoint (nb2 is a live reference)
        const double ownU605 = nb2.burnClock / nb2.burnDuration;
        const double ownBurn605 = (ownU605 >= 1.0) ? 1.0 : 1.0 - std::pow(1.0 - ownU605, 1.30);
        std::snprintf(buf, sizeof(buf), "bt=%.3f phase=%ls burning=%d consumed=%d fresh{burn=%.4f heat=%.4f clock=%.2f bornAt=%.4f} oldConsumed=%d oldBurnOne=%d oldActive=%d fuelEnd=%.3f",
                      r.BurnTime(), PhaseNameW(r.GetPhase()), r.BurningCount(), r.ConsumedCount(), nb2.burn, nb2.heat, nb2.burnClock, nb2.bornAt, oldConsumed, oldBurnOne, oldActive, r.FuelEndTime());
        check(r.GetPhase() == Phase::Burning && r.BurningCount() == 3 && r.IsBurningMember(rid) && !nb2.consumed && oldConsumed == 4 && oldBurnOne == 4 && oldActive == 2 && r.ConsumedCount() == 4,
              "at_605s_three_light_originals_are_ash_both_half_logs_and_fresh_log_still_burn", buf);
        check(nb2.heat > 0.8 && std::fabs(nb2.burn - ownBurn605) < 1.0e-9 && r.EmbersWarm() && !r.Flames().empty() && !r.FireRoots().empty(), "fresh_log_and_ember_bed_carry_flames_at_605s",
              "burn=" + f6(nb2.burn) + " flames=" + std::to_string(r.Flames().size()) + " roots=" + std::to_string(r.FireRoots().size()) + " emberHeat=" + f6(r.EmberHeat()));
        // Between the original batch's last finish (~792 s) and the fresh
        // kindling's own finish (~904 s) the fresh log must be the ONLY fuel.
        StepBurningTo(r, 850.0);
        oldConsumed = oldActive = oldBurnOne = 0;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)rid) continue;
            const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed) { ++oldConsumed; if (tb.burn >= 1.0 - 1e-12) ++oldBurnOne; }
            if (r.IsBurningMember((std::uint32_t)id)) ++oldActive;
        }
        const double ownU850 = nb2.burnClock / nb2.burnDuration;
        const double ownBurn850 = (ownU850 >= 1.0) ? 1.0 : 1.0 - std::pow(1.0 - ownU850, 1.30);
        const double burnAt850 = nb2.burn;
        std::snprintf(buf, sizeof(buf), "bt=%.3f phase=%ls burning=%d consumed=%d fresh{burn=%.4f ownCurve=%.4f heat=%.4f clock=%.2f duration=%.3f} oldConsumed=%d oldBurnOne=%d oldActive=%d fuelEnd=%.3f",
                      r.BurnTime(), PhaseNameW(r.GetPhase()), r.BurningCount(), r.ConsumedCount(), nb2.burn, ownBurn850, nb2.heat, nb2.burnClock, nb2.burnDuration, oldConsumed, oldBurnOne, oldActive, r.FuelEndTime());
        check(r.GetPhase() == Phase::Burning && r.BurningCount() == 1 && r.IsBurningMember(rid) && !nb2.consumed && oldConsumed == 6 && oldBurnOne == 6 && oldActive == 0 && r.ConsumedCount() == 6 &&
              nb2.burn > 0.80 && nb2.burn < 0.97 && std::fabs(nb2.burn - ownBurn850) < 1.0e-9 && std::fabs(r.FuelEndTime() - (nb2.bornAt + nb2.burnDuration)) < 1.0e-6,
              "past_original_batch_deadline_fresh_log_is_the_only_live_member_until_its_own_end", buf);
        check(nb2.heat > 0.8 && r.EmbersWarm() && !r.Flames().empty() && !r.FireRoots().empty(), "fresh_log_and_ember_bed_carry_flames_at_850s",
              "burn=" + f6(nb2.burn) + " flames=" + std::to_string(r.Flames().size()) + " roots=" + std::to_string(r.FireRoots().size()) + " emberHeat=" + f6(r.EmberHeat()));
        {
            GameRenderState rr; r.BuildRenderState(rr);
            int ashes = 0, ashZero = 0, live = 0, liveFire = 0; const auto& ids = r.World().logIds();
            for (int i = 0; i < rr.bodyCount; ++i) {
                const int id = (int)ids[(size_t)i];
                const SimBody& tb = r.Thermal()[(size_t)(id - 1)];
                const unsigned fl = (unsigned)std::lround(rr.bodyFuelInfo[i].w);
                if (tb.consumed) { ++ashes; if (rr.bodyFuel[i].z == 0.0f && rr.bodyThermal[i].x == 0.0f && rr.bodyThermal[i].z == 0.0f) ++ashZero; }
                // [mass-sized burn] at 850 s the fresh kindling is ~92 % burned:
                // FlameFade (final 18 %) has already cut its fire signal to
                // ~0.40, so the late-burn live-source threshold is >0.25 rather
                // than the old mid-burn >0.5.  It still emits roots and flames.
                else if (fl & 1u) { ++live; if (rr.bodyFuel[i].z > 0.25f && rr.bodyThermal[i].z > 0.25f) ++liveFire; }
            }
            std::snprintf(buf, sizeof(buf), "roots=%d flames=%d burningCount=%d ashes=%d ashZeroFire=%d live=%d liveFire=%d fuelEnd=%.2f", rr.rootCount, rr.flameCount, rr.burningCount, ashes, ashZero, live, liveFire, rr.fuelEndClockSeconds);
            check(rr.rootCount > 0 && rr.flameCount > 0 && rr.burningCount == 1 && ashes == 6 && ashZero == 6 && live == 1 && liveFire == 1 && rr.fuelEndClockSeconds > 900.0f &&
                  std::fabs((double)rr.fuelEndClockSeconds - r.FuelEndTime()) < 1.0e-2, "render_state_at_850s_only_fresh_log_is_a_live_source_with_refuel_deadline", buf);
        }
        const double refuelBornAt = nb2.bornAt;
        const double rEnd = StepToBurnedOut(r);
        // [burn geometry] the last collapse happens at rEnd; let the lumps settle.
        int rEndSettleSteps = 0;
        for (; rEndSettleSteps < 240 && r.AsleepCount() < 15; ++rEndSettleSteps) r.StepFixed();
        const double refuelExpectedEnd = refuelBornAt + expectedDur[rid];
        std::snprintf(buf, sizeof(buf), "finalBurnClock=%.3f expected bornAt+duration=%.3f delta=%.3f phase=%ls consumed=%d burning=%d asleep=%d settleSteps=%d (original batch end=%.3f)",
                      rEnd, refuelExpectedEnd, rEnd - refuelExpectedEnd, PhaseNameW(r.GetPhase()), r.ConsumedCount(), r.BurningCount(), r.AsleepCount(), rEndSettleSteps, initialExpectedEnd);
        check(r.GetPhase() == Phase::BurnedOut && rEnd >= refuelExpectedEnd - 1.0e-6 && rEnd - refuelExpectedEnd <= 2.0 && r.ConsumedCount() == 7 && r.BurningCount() == 0 && r.AsleepCount() == 15,
              "refueled_batch_burns_out_at_refuel_bornAt_plus_its_own_duration", buf);
        check(rEnd > initialExpectedEnd + 60.0 && r.EmbersWarm(), "refuel_extends_fire_beyond_original_batch_deadline", "extendedBy=" + f6(rEnd - initialExpectedEnd));
        g_json << "\"refuel\":{\"addedAt\":540.0,\"id\":" << rid << ",\"joinStep\":" << joinSteps << ",\"joinClock\":" << f6(joinClock) << ",\"bornAt\":" << f6(refuelBornAt)
               << ",\"fuelEnd\":" << f6(r.FuelEndTime()) << ",\"refuelDuration\":" << f6(expectedDur[rid]) << ",\"originalEnd\":" << f6(initialExpectedEnd)
               << ",\"finalBurnClock\":" << f6(rEnd) << ",\"burnAt605\":" << f6(burnAt605) << ",\"burnAt850\":" << f6(burnAt850) << ",\"consumed\":" << r.ConsumedCount() << "},\n";
    }

    // ---- 8. BurnedOut -> add a log onto warm embers -> rekindle (clock resumes, not reset) ----
    {
        GameSession k; k.SetSeed(7.0f); k.SettleAll(600);
        const bool kIgn = PlayToIgnite(k);
        const double kOut = StepToBurnedOut(k);
        // [mass-sized burn] the last log to finish is now a half-split piece; its
        // last live heat is ~0.87 (still far above kRekindleEmber=0.10), so the
        // ember bed is warm but the old >0.9 expectation no longer holds.
        check(kIgn && k.GetPhase() == Phase::BurnedOut && k.EmbersWarm() && k.EmberHeat() > 0.8f, "rekindle_scenario_reaches_burned_out_with_warm_embers", "burnedOutAt=" + f6(kOut) + " emberHeat=" + f6(k.EmberHeat()));
        const bool kpick = k.TryPickDefault();
        const uint32_t kid = k.HoldId();
        check(kpick && k.IsHolding() && k.GetPhase() == Phase::BurnedOut, "rack_pick_allowed_after_burned_out", "id=" + std::to_string(kid));
        k.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        k.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool krel = k.Release(true);
        int rekindleSteps = -1; bool stayedOutInFlight = false; double outClockBeforeRekindle = k.BurnTime();
        for (int i = 0; i < 180; ++i) {
            k.StepFixed();
            if (k.GetPhase() == Phase::BurnedOut) stayedOutInFlight = true;
            if (rekindleSteps < 0 && k.GetPhase() == Phase::Burning) { rekindleSteps = i + 1; break; }
        }
        check(krel && rekindleSteps > 1 && stayedOutInFlight && k.GetPhase() == Phase::Burning, "burned_out_rekindles_when_log_lands_on_warm_embers", "rekindleStep=" + std::to_string(rekindleSteps));
        check(std::fabs(k.BurnTime() - outClockBeforeRekindle) < 1e-9, "rekindle_keeps_paused_burn_clock_then_resumes", "clockAtRekindle=" + f6(k.BurnTime()) + " burnedOutClock=" + f6(outClockBeforeRekindle));
        for (int i = 0; i < 180; ++i) k.StepFixed();
        const SimBody& kb = k.Thermal()[(size_t)(kid - 1)];
        const LogPose kp = k.World().logPose(kid);
        std::snprintf(buf, sizeof(buf), "phase=%ls burning=%d consumed=%d fresh{id=%u heat=%.4f burn=%.4f clock=%.3f bornAt=%.4f} bt=%.3f flames=%zu roots=%zu asleep=%d", PhaseNameW(k.GetPhase()), k.BurningCount(), k.ConsumedCount(), kid, kb.heat, kb.burn, kb.burnClock, kb.bornAt, k.BurnTime(), k.Flames().size(), k.FireRoots().size(), k.AsleepCount());
        check(k.GetPhase() == Phase::Burning && k.BurningCount() == 1 && k.ConsumedCount() == 6 && k.IsBurningMember(kid) && !kb.consumed && kb.heat > 0.8 && kb.burn > 0.003 &&
              std::fabs(kb.burnDuration - expectedDur[kid]) < 1.0e-9 && std::fabs(kb.burnMassKg - expectedMass[kid]) < 1.0e-6 && k.Flames().size() > 0 && k.FireRoots().size() > 0 && k.AsleepCount() == 15,
              "rekindled_log_heats_from_embers_and_creates_new_fire_with_its_own_duration", buf);
        check(kp.sleeping && GameSession::InHearth(kp.position) && k.BurnTime() > outClockBeforeRekindle + 2.9 && k.BurnTime() < outClockBeforeRekindle + 3.15, "rekindled_clock_resumes_from_the_pause_value", "bt=" + f6(k.BurnTime()));
        int stillConsumed = 0, resurrected = 0;
        for (int id = 1; id <= 15; ++id) {
            if (id == (int)kid) continue;
            const SimBody& tb = k.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0) continue;
            if (tb.consumed && tb.burn >= 1.0 - 1e-12) ++stillConsumed;
            if (k.IsBurningMember((std::uint32_t)id)) ++resurrected;
        }
        check(stillConsumed == 6 && resurrected == 0, "rekindle_does_not_resurrect_consumed_logs", "stillConsumed=" + std::to_string(stillConsumed) + " resurrected=" + std::to_string(resurrected));
        // [mass-sized burn] The rekindled log's horizon is bornAt + ITS OWN mass-sized
        // duration (the kindling piece picked here is ~364 s, not 600 s).
        const double kEndExpected = kb.bornAt + kb.burnDuration;
        check(std::fabs(k.FuelEndTime() - kEndExpected) < 1e-6 && k.FuelEndTime() > kOut + 300.0 && std::fabs(kb.burnDuration - expectedDur[kid]) < 1.0e-9,
              "rekindle_deadline_is_bornAt_plus_the_rekindled_logs_own_duration",
              "fuelEnd=" + f6(k.FuelEndTime()) + " bornAt=" + f6(kb.bornAt) + " duration=" + f6(kb.burnDuration) + " (not 600) originalBatchEnd=" + f6(kOut));
        {
            GameRenderState kr; k.BuildRenderState(kr);
            int slot = -1; const auto& ids = k.World().logIds();
            for (int i = 0; i < kr.bodyCount; ++i) if ((int)ids[(size_t)i] == (int)kid) slot = i;
            check(slot >= 0 && kr.burningCount == 1 && kr.consumedCount == 6 && kr.rootCount > 0 && kr.bodyFuel[slot].z > 0.9f && kr.bodyFuel[slot].x > 0.003f, "render_state_rekindled_member_is_live_again", "roots=" + std::to_string(kr.rootCount) + " burning=" + std::to_string(kr.burningCount));
        }
        const double kEnd = StepToBurnedOut(k);
        std::snprintf(buf, sizeof(buf), "finalBurnClock=%.3f expected bornAt+duration=%.3f delta=%.3f phase=%ls consumed=%d burning=%d originalBatchEnd=%.3f", kEnd, kEndExpected, kEnd - kEndExpected, PhaseNameW(k.GetPhase()), k.ConsumedCount(), k.BurningCount(), kOut);
        check(k.GetPhase() == Phase::BurnedOut && kEnd >= kEndExpected - 1.0e-6 && kEnd - kEndExpected <= 2.0 && k.ConsumedCount() == 7 && k.BurningCount() == 0 && kEnd > kOut + 300.0,
              "rekindled_batch_burns_out_at_bornAt_plus_the_rekindled_logs_own_duration", buf);
        g_json << "\"rekindle\":{\"burnedOutAt\":" << f6(kOut) << ",\"id\":" << kid << ",\"rekindleStep\":" << rekindleSteps << ",\"bornAt\":" << f6(kb.bornAt) << ",\"duration\":" << f6(kb.burnDuration)
               << ",\"finalBurnClock\":" << f6(kEnd) << ",\"fuelEnd\":" << f6(kEndExpected) << ",\"consumed\":" << k.ConsumedCount() << "},\n";
    }

    // ---- 9. cold embers: a thrown log lands but does NOT rekindle ----
    {
        GameSession c; c.SetSeed(7.0f); c.SettleAll(600);
        const bool cIgn = PlayToIgnite(c);
        const double cOut = StepToBurnedOut(c);
        for (int i = 0; i < 60 * 800; ++i) c.StepFixed();       // ember bed cools on the combustion clock while BurnedOut
        const float coldEmber = c.EmberHeat();
        check(cIgn && c.GetPhase() == Phase::BurnedOut && coldEmber < kRekindleEmber && !c.EmbersWarm() && std::fabs(c.BurnTime() - cOut) < 1e-9, "cold_embers_fall_below_rekindle_threshold_burnedout_clock_paused", "emberHeat=" + f6(coldEmber) + " burnClock=" + f6(c.BurnTime()));
        const bool cpick = c.TryPickDefault();
        const uint32_t cid = c.HoldId();
        c.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
        c.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
        const bool crel = c.Release(true);
        for (int i = 0; i < 60 * 6; ++i) c.StepFixed();
        const SimBody& cb = c.Thermal()[(size_t)(cid - 1)];
        const LogPose cp = c.World().logPose(cid);
        std::snprintf(buf, sizeof(buf), "picked=%d id=%u release=%d rest=(%.4f,%.4f,%.4f) asleep=%d inHearth=%d member=%d joined=%d heat=%.4f burn=%.4f clock=%.3f phase=%ls burning=%d burnClock=%.3f",
                      (int)cpick, cid, (int)crel, cp.position.x, cp.position.y, cp.position.z, (int)cp.sleeping, (int)GameSession::InHearth(cp.position), (int)c.IsBurningMember(cid), (int)(cb.bornAt >= 0.0), cb.heat, cb.burn, cb.burnClock, PhaseNameW(c.GetPhase()), c.BurningCount(), c.BurnTime());
        check(cpick && crel && cp.sleeping && GameSession::InHearth(cp.position), "cold_throw_still_physically_lands_in_hearth", buf);
        check(c.GetPhase() == Phase::BurnedOut && c.BurningCount() == 0 && !c.IsBurningMember(cid) && !cb.consumed && cb.bornAt < 0.0 && cb.heat == 0.0 && cb.burn == 0.0 && cb.burnClock == 0.0 && std::fabs(c.BurnTime() - cOut) < 1e-9 && c.ConsumedCount() == 6, "throwing_into_cold_ash_does_not_rekindle_or_heat_the_log", buf);
        g_json << "\"coldEmbers\":{\"burnedOutAt\":" << f6(cOut) << ",\"id\":" << cid << ",\"emberHeat\":" << f6(coldEmber) << ",\"phase\":\"" << (c.GetPhase() == Phase::BurnedOut ? "BurnedOut" : "other") << "\"},\n";
    }

    // ---- 10. determinism: same seed/script -> same pose digest after 300 steps --------
    {
        GameSession a, b;
        a.SetSeed(7.0f); b.SetSeed(7.0f);
        a.SettleAll(600); b.SettleAll(600);
        const uint64_t ha = poseDigest(a), hb = poseDigest(b);
        check(ha == hb, "two_worlds_settle_bit_identical", hex64(ha));
        a.TryPickDefault(); b.TryPickDefault();
        a.SetAimOrientationDeg(150.0f, 20.0f); b.SetAimOrientationDeg(150.0f, 20.0f);
        a.SetAimFromPlane(0.4f, 0.2f); b.SetAimFromPlane(0.4f, 0.2f);
        const float jita = a.World().heldJitterYaw(a.HoldId()), jitb = b.World().heldJitterYaw(b.HoldId());
        a.Release(true); b.Release(true);
        for (int i = 0; i < 300; ++i) { a.StepFixed(); b.StepFixed(); }
        const uint64_t da = poseDigest(a), db = poseDigest(b);
        std::snprintf(buf, sizeof(buf), "jitterA=%.6f jitterB=%.6f digestA=%s digestB=%s", jita, jitb, hex64(da).c_str(), hex64(db).c_str());
        check(da == db && jita == jitb, "same_script_same_quaternion_poses_and_flames", buf);
        g_json << "\"determinism\":{\"poseDigestA\":\"" << hex64(da) << "\",\"poseDigestB\":\"" << hex64(db) << "\",\"jitterDeg\":" << (jita * 180.0f / 3.14159265f) << "},\n";
    }

    // ---- 11. reset restores a fresh world ------------------------------------------
    {
        // reuse the cold-embers session? no: fresh deterministic reset check on a dedicated world
        GameSession z; z.SetSeed(7.0f); z.SettleAll(600); PlayToIgnite(z);
        StepBurningTo(z, 30.0);
        const uint64_t d0 = poseDigest(z);
        z.Reset();
        check(z.GetPhase() == Phase::Gathering && z.PlacedCount() == 0 && z.HoldId() == 0 && z.World().stepIndex() == 0 && z.BurningCount() == 0 && z.ConsumedCount() == 0 && z.EmberHeat() == 0.0f && z.FuelEndTime() == 0.0 && poseDigest(z) != d0, "reset_recreates_pristine_world");
        z.SettleAll(600);
        check(z.AsleepCount() == 15 && z.PlacedCount() == 0 && z.BurnTime() == 0.0, "reset_world_settles_again");
    }

    // =====================================================================
    // 12. [burn geometry] synchronized burn deformation: the Jolt hull and the
    //     rendered mesh shrink with the SAME body-local transform; mass/inertia
    //     follow the remaining hull volume; consumed logs end as low lumps.
    // =====================================================================
    {
        // (a) World API: one hearth log shrunk to 25 / 50 / 75 / 95 / 100 %.
        firelight::world::World w(GameSession::MakeConfig());
        for (int i = 0; i < 1200 && !w.allLogsSleeping(); ++i) w.step();
        const std::uint32_t wid = 13;
        const LogPose wp0 = w.logPose(wid);
        const Bounds3 ce0 = ColliderEnvelope(w, wid);
        const Bounds3 ve0 = LogVisualEnvelope(wp0);
        float vol0 = 0.0f, mass0 = 0.0f;
        w.logColliderMetrics(wid, vol0, mass0);
        const float delta0 = BoundsDelta(ce0, ve0);
        bool envOk = w.valid() && w.allLogsSleeping() && delta0 < 0.0025f;
        bool deformOk = envOk;
        bool massOk = true;
        bool monotone = true;
        float prevDiag = BoundsDiag(ce0);
        std::string detail = "id=13 pristine envDelta=" + f6(delta0);
        float envWorst[5] = {}, volFrac[5] = {}, massFrac[5] = {};
        const float tsamp[5] = { 0.25f, 0.50f, 0.75f, 0.95f, 1.00f };
        for (int k = 0; k < 5; ++k) {
            const float t = tsamp[k];
            // [jitter audit] setLogBurn applies a discrete stage of the curve:
            // the hull AND the rendered scale use burnDeformForStage(stage); the
            // applied progress is burnStageProgress(stage).  The shape is still
            // the same continuous curve sampled at that stage threshold.
            const int stage = firelight::world::World::burnStageFor(t);
            const firelight::world::BurnDeform want = firelight::world::World::burnDeformForStage(stage);
            const float appliedProgress = firelight::world::World::burnStageProgress(stage);
            const bool acc = w.setLogBurn(wid, t);
            int st = 0;
            w.step();
            while (!w.logPose(wid).sleeping && st < 900) { w.step(); ++st; }
            const LogPose p = w.logPose(wid);
            const Bounds3 ce = ColliderEnvelope(w, wid);
            const Bounds3 ve = LogVisualEnvelope(p);
            const float delta = BoundsDelta(ce, ve);
            float vol = 0.0f, mass = 0.0f;
            w.logColliderMetrics(wid, vol, mass);
            const float ratio = want.axialScale * want.radialScale * want.radialScale;
            volFrac[k] = vol / vol0; massFrac[k] = mass / mass0; envWorst[k] = delta;
            const bool scalesOk = std::fabs(p.axialScale - want.axialScale) < 1.0e-5f &&
                                  std::fabs(p.radialScale - want.radialScale) < 1.0e-5f &&
                                  std::fabs(p.burnDeform - appliedProgress) < 1.0e-5f &&
                                  w.logBurnStage(wid) == stage;
            const bool ratioOk = std::fabs(volFrac[k] - ratio) < 0.02f * ratio + 1.0e-6f &&
                                 std::fabs(massFrac[k] - ratio) < 0.02f * ratio + 1.0e-6f;
            const float diag = BoundsDiag(ce);
            if (!(acc && scalesOk && delta < 0.0025f && st < 900)) deformOk = false;
            if (!ratioOk) massOk = false;
            if (!(diag < prevDiag - 1.0e-3f)) monotone = false;
            prevDiag = diag;
            char sub[192];
            std::snprintf(sub, sizeof(sub), " | t=%.2f stage=%d/20 applied=%.4f ax=%.4f rad=%.4f envDelta=%.5f volFrac=%.4f diag=%.4f settle=%d",
                          t, stage, p.burnDeform, p.axialScale, p.radialScale, delta, volFrac[k], diag, st);
            detail += sub;
        }
        check(deformOk, "burn_collider_matches_visible_log_envelope_at_25_50_75_95_100", detail);
        check(massOk && monotone, "burn_collider_volume_mass_and_size_follow_the_remaining_hull",
              "massFrac[.25,.5,.75,.95,1]=" + f6(massFrac[0]) + "," + f6(massFrac[1]) + "," + f6(massFrac[2]) + "," + f6(massFrac[3]) + "," + f6(massFrac[4]));
        // determinism of the incremental rebuild: two identical worlds, same requests, same hulls.
        {
            firelight::world::World a(GameSession::MakeConfig()), b(GameSession::MakeConfig());
            for (int i = 0; i < 1200 && !(a.allLogsSleeping() && b.allLogsSleeping()); ++i) { a.step(); b.step(); }
            for (int rep = 0; rep < 2; ++rep) {
                for (float t : tsamp) {
                    a.setLogBurn(wid, t); b.setLogBurn(wid, t);
                    for (int s = 0; s < 20; ++s) { a.step(); b.step(); }
                }
            }
            const Bounds3 ba = ColliderEnvelope(a, wid), bb = ColliderEnvelope(b, wid);
            const LogPose pa = a.logPose(wid), pb = b.logPose(wid);
            const bool same = BoundsDelta(ba, bb) == 0.0f && a.logShapeRevision(wid) == b.logShapeRevision(wid) &&
                              pa.position.x == pb.position.x && pa.position.y == pb.position.y && pa.position.z == pb.position.z &&
                              pa.mass == pb.mass;
            std::snprintf(buf, sizeof(buf), "revisionA=%llu revisionB=%llu boundsDelta=%.8f posDelta=(%.8f,%.8f,%.8f)",
                          (unsigned long long)a.logShapeRevision(wid), (unsigned long long)b.logShapeRevision(wid),
                          BoundsDelta(ba, bb), pa.position.x - pb.position.x, pa.position.y - pb.position.y, pa.position.z - pb.position.z);
            check(same, "burn_hull_rebuild_is_deterministic", buf);
        }
        g_json << "\"burnDeform\":{\"worldId\":" << wid << ",\"pristineEnvDelta\":" << f6(delta0)
               << ",\"envDelta\":[" << f6(envWorst[0]) << "," << f6(envWorst[1]) << "," << f6(envWorst[2]) << "," << f6(envWorst[3]) << "," << f6(envWorst[4]) << "]"
               << ",\"volFrac\":[" << f6(volFrac[0]) << "," << f6(volFrac[1]) << "," << f6(volFrac[2]) << "," << f6(volFrac[3]) << "," << f6(volFrac[4]) << "]},\n";
    }
    {
        // (b) Live session: per-log shrink while burning, checked against the GPU frame.
        GameSession b; b.SetSeed(7.0f); b.SettleAll(800);
        const bool bIgn = PlayToIgnite(b);
        firelight::world::World& bw = b.World();
        float initVol[16] = {}; Bounds3 initBounds[16] = {}; float initMass[16] = {};
        for (int id = 1; id <= 15; ++id) { const LogPose p = bw.logPose((std::uint32_t)id); initVol[id] = p.volume; initMass[id] = p.mass; initBounds[id] = ColliderEnvelope(bw, (std::uint32_t)id); }
        bool sessOk = bIgn;
        float prevRadial = 1.0e9f, prevVolSum = 1.0e9f;
        float firstRadial = 0.0f, lastRadial = 0.0f, firstVolSum = 0.0f, lastVolSum = 0.0f, worstEnvDelta = 0.0f, worstDimsErr = 0.0f;
        // [mass-sized burn] Logs are consumed at their own durations, so the member
        // count falls over time (kindling leaves first).  The strict monotonic
        // shrink comparison therefore follows the SURVIVORS - the logs still
        // burning at 540 s - across all five marks, while every log that is a
        // member at a mark is still checked for collider/render parity.
        float radialAt[5][16] = {}, volAt[5][16] = {};
        bool memberAt[5][16] = {};
        int memberCount[5] = {};
        // [collapse waves] Sample ON shared wave boundaries (the step that
        // applies a wave): between waves the applied stage is intentionally
        // held at the previous wave, so a mark in the middle of a gap would
        // compare a pre-wave collider with a post-wave target.  Survivor
        // shrinkage is still strict across these wave-applied marks; the
        // between-wave equality (no hidden shrink/wake) is asserted separately
        // by the shared-wave log test.
        const double marks[5] = { 64.0, 192.0, 320.0, 448.0, 544.0 };
        for (int k = 0; k < 5; ++k) {
            StepBurningTo(b, marks[k]);
            GameRenderState rs; b.BuildRenderState(rs);
            const auto& ids = bw.logIds();
            int nm = 0;
            for (int i = 0; i < rs.bodyCount; ++i) {
                const std::uint32_t id = ids[(size_t)i];
                if (!b.IsBurningMember(id)) continue;
                const LogPose p = bw.logPose(id);
                const float ex = std::fabs(rs.bodyDims[i].x - p.buttRadius * p.radialScale);
                const float ey = std::fabs(rs.bodyDims[i].y - 2.0f * p.halfLength * p.axialScale);
                worstDimsErr = std::max(worstDimsErr, std::max(ex, ey));
                const float d = BoundsDelta(ColliderEnvelope(bw, id), LogRenderEnvelope(rs, i));
                worstEnvDelta = std::max(worstEnvDelta, d);
                radialAt[k][id] = p.radialScale; volAt[k][id] = p.volume; memberAt[k][id] = true; ++nm;
            }
            if (nm == 0) { sessOk = false; break; }
            memberCount[k] = nm;
        }
        int survivors[16] = {}, survivorCount = 0;
        for (int id = 1; id <= 15; ++id) if (memberAt[4][id]) survivors[survivorCount++] = id;
        for (int k = 0; k < 5; ++k) {
            float radialSum = 0.0f, volSum = 0.0f;
            for (int s = 0; s < survivorCount; ++s) {
                const int id = survivors[s];
                if (!memberAt[k][id]) { sessOk = false; continue; }
                radialSum += radialAt[k][id]; volSum += volAt[k][id];
            }
            const float radialMean = radialSum / (float)std::max(1, survivorCount);
            if (k == 0) { firstRadial = radialMean; firstVolSum = volSum; }
            if (k == 4) { lastRadial = radialMean; lastVolSum = volSum; }
            if (!(radialMean < prevRadial - 1.0e-4f) || !(volSum < prevVolSum - 1.0e-5f)) sessOk = false;
            std::printf("  shrinkMark k=%d t=%.0f radialMean=%.6f volSum=%.8f (prev %.6f / %.8f)\n",
                        k, marks[k], radialMean, volSum, prevRadial, prevVolSum);
            prevRadial = radialMean; prevVolSum = volSum;
        }
        if (!(worstDimsErr < 3.0e-6f && worstEnvDelta < 0.0025f && memberCount[0] == 6 && memberCount[1] == 6 && memberCount[2] == 6 &&
              memberCount[4] >= 4 && memberCount[4] < memberCount[0] && survivorCount >= 4)) sessOk = false;
        // [stage12-coals] the late shrink retains radial bulk on purpose: radialScale is
        // 1 - 0.70 f + 0.26 f^2 (terminal 0.56 instead of 0.30, terminal hull volume 0.1316
        // of pristine instead of 0.0378).  The survivors' measured radial mean at 540 s is
        // ~0.588 (was ~0.42) and their remaining volume share ~0.225 of the 60 s pile (was
        // ~0.10).  Strict per-step/per-log shrinkage is still asserted above; only the
        // curve-specific end-state bounds moved to the new intended envelope.
        if (!(firstRadial < 0.92f && lastRadial < 0.60f && lastVolSum < 0.24f * firstVolSum)) sessOk = false;
        std::snprintf(buf, sizeof(buf), "ign=%d members@64/192/320/448/544=%d/%d/%d/%d/%d survivors=%d radialMean(survivors)@64=%.4f @544=%.4f volSumRatio544/64=%.4f worstEnvDelta=%.5f worstDimsErr=%.7f",
                      (int)bIgn, memberCount[0], memberCount[1], memberCount[2], memberCount[3], memberCount[4], survivorCount, firstRadial, lastRadial, lastVolSum / std::max(firstVolSum, 1.0e-9f), worstEnvDelta, worstDimsErr);
        check(sessOk, "live_burning_logs_shrink_per_log_and_survivors_keep_shrinking_collider_and_dims_together_until_their_own_ends", buf);
        // Burn out: every consumed log is a low lump collider, not the original log hull.
        const double bOut = StepToBurnedOut(b);
        int settleSteps = 0;
        for (; settleSteps < 360 && b.AsleepCount() < 15; ++settleSteps) b.StepFixed();
        int lumps = 0, lumpsOk = 0; float worstLumpDelta = 0.0f, worstVolFrac = 0.0f, worstMassRatio = 0.0f;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = b.Thermal()[(size_t)(id - 1)];
            if (!tb.consumed) continue;
            ++lumps;
            const LogPose p = bw.logPose((std::uint32_t)id);
            float vol = 0.0f, mass = 0.0f; bw.logColliderMetrics((std::uint32_t)id, vol, mass);
            const Bounds3 ce = ColliderEnvelope(bw, (std::uint32_t)id), ve = LogVisualEnvelope(p);
            const float d = BoundsDelta(ce, ve);
            const float wantRatio = 0.42f * 0.56f * 0.56f;     // [stage12-coals] axial * radial^2 of burnDeformFor(1)
            const float volRatio = vol / initVol[id];
            worstLumpDelta = std::max(worstLumpDelta, d);
            worstVolFrac = std::max(worstVolFrac, volRatio);
            worstMassRatio = std::max(worstMassRatio, std::fabs(mass / initMass[id] - wantRatio));
            const bool isLump = p.burnDeform >= 1.0f && std::fabs(p.axialScale - 0.42f) < 1.0e-5f &&
                                std::fabs(p.radialScale - 0.56f) < 1.0e-5f &&
                                std::fabs(volRatio - wantRatio) < 0.002f && d < 0.0025f &&
                                BoundsDiag(ce) < 0.62f * BoundsDiag(initBounds[id]);
            if (isLump) ++lumpsOk;
        }
        std::snprintf(buf, sizeof(buf), "burnedOutAt=%.3f phase=%ls settleSteps=%d asleep=%d lumps=%d lumpsOk=%d worstEnvDelta=%.5f worstVolFrac=%.5f (full log = 1.0) worstMassRatioErr=%.6f",
                      bOut, PhaseNameW(b.GetPhase()), settleSteps, b.AsleepCount(), lumps, lumpsOk, worstLumpDelta, worstVolFrac, worstMassRatio);
        check(b.GetPhase() == Phase::BurnedOut && lumps == 6 && lumpsOk == 6 && b.AsleepCount() == 15, "consumed_logs_leave_only_low_lump_colliders_matching_the_visible_coals", buf);
        g_json << "\"burnSession\":{\"ignited\":" << (bIgn ? "true" : "false") << ",\"radialMean60\":" << f6(firstRadial) << ",\"radialMean540\":" << f6(lastRadial)
               << ",\"memberCount60\":" << memberCount[0] << ",\"memberCount180\":" << memberCount[1] << ",\"memberCount300\":" << memberCount[2]
               << ",\"memberCount420\":" << memberCount[3] << ",\"memberCount540\":" << memberCount[4] << ",\"survivors\":" << survivorCount
               << ",\"worstEnvDelta\":" << f6(worstEnvDelta) << ",\"lumpVolumeFraction\":" << f6(worstVolFrac) << ",\"lumpWorstEnvDelta\":" << f6(worstLumpDelta) << "},\n";
    }
    {
        // (c) Mid-burn refuel: a fresh log dropped onto the 300 s pile (old logs
        // still ~half size) must be supported by the VISIBLE remaining logs.  We
        // read the real Jolt contact patches of the fresh log (what thermally
        // supports it) and verify each wood contact lies on the supporting log's
        // rendered hull within 3.5 mm.  The old visual-only build had contacts on
        // full-size hulls while the rendering showed much smaller logs -> fail.
        GameSession m; m.SetSeed(7.0f); m.SettleAll(800);
        const bool mIgn = PlayToIgnite(m);
        StepBurningTo(m, 300.0);
        const bool mpick = m.TryPickDefault();
        const std::uint32_t fid = m.HoldId();
        m.SetAimOrientationDeg(96.0f, -8.0f);
        m.SetAimFromPlane(-0.02f, 0.03f);
        const bool mrel = m.Release(true);
        int msteps = 0;
        for (; msteps < 1500; ++msteps) {
            m.StepFixed();
            const SimBody& ftb = m.Thermal()[(size_t)(std::clamp((int)fid - 1, 0, 14))];
            if (m.World().logPose(fid).sleeping && ftb.burnClock > 2.0) break;
        }
        const LogPose fp = m.World().logPose(fid);
        const SimBody& ftb = m.Thermal()[(size_t)(fid - 1)];
        const auto cs = m.LogContactSources(fid);
        float woodW = 0.0f, woodMaxY = -1.0e9f, worstWoodGap = -1.0e9f, worstFloorGap = -1.0e9f;
        float worstSideTopGap = -1.0e9f, worstOutsideLiveAabb = 0.0f;
        int woodPatches = 0, floorPatches = 0, topContacts = 0, sideContacts = 0;
        std::string cdbg;
        for (const auto& c : cs) {
            if (c.other >= 1u && c.other <= 15u) {
                woodPatches++;
                woodW += c.w;
                woodMaxY = std::max(woodMaxY, c.y);
                const LogPose partner = m.World().logPose(c.other);
                const float top = SupportVisibleTopNear(partner, c.x, c.z, 0.035f);
                // [mass-sized burn] With mass-sized durations the pile at 300 s is
                // deliberately uneven (kindling at stage 18, ash at 14, half
                // logs at 9-10), so the fresh piece can be WEDGED against the
                // side of a still-large log as well as rest on the top of a
                // thin one.  A side contact has no "top vertex within 35 mm"
                // directly above it; it is valid only if the contact point is
                // inside/on the partner's LIVE (shrunken) collider AABB.
                // Top contacts keep the strict 3.5 mm visible-top check, and at
                // least one top contact is required to carry the weight.
                const Bounds3 pbb = ColliderEnvelope(m.World(), c.other);
                const float outsideAabb = std::max({ 0.0f, pbb.mn.x - c.x, c.x - pbb.mx.x, pbb.mn.y - c.y, c.y - pbb.mx.y, pbb.mn.z - c.z, c.z - pbb.mx.z });
                worstOutsideLiveAabb = std::max(worstOutsideLiveAabb, outsideAabb);
                if (c.y - top <= 0.0035f) { ++topContacts; worstWoodGap = std::max(worstWoodGap, c.y - top); }
                else { ++sideContacts; worstSideTopGap = std::max(worstSideTopGap, c.y - top); }
                char s[256];
                std::snprintf(s, sizeof(s), " [other=%u pos=(%.4f,%.4f,%.4f) w=%.2f partnerTop=%.4f gap=%.5f partnerStage=%d partnerVariant=%d partnerRad=%.3f partnerPos=(%.5f,%.5f,%.5f) partnerQuat=(%.5f,%.5f,%.5f,%.5f) partnerHalfLen=%.5f partnerButtR=%.5f partnerAx=%.4f]",
                              c.other, c.x, c.y, c.z, c.w, top, c.y - top, m.World().logBurnStage(c.other), partner.meshVariant, partner.radialScale,
                              partner.position.x, partner.position.y, partner.position.z,
                              partner.orientation.x, partner.orientation.y, partner.orientation.z, partner.orientation.w,
                              partner.halfLength, partner.buttRadius, partner.axialScale);
                cdbg += s;
            } else if (c.other == 1005u) {
                floorPatches++;
                worstFloorGap = std::max(worstFloorGap, c.y - 0.012f);
            } else if (c.other == 1001u) {
                floorPatches++;
                worstFloorGap = std::max(worstFloorGap, c.y - 0.0f);
            }
        }
        const bool mOk = mIgn && mpick && mrel && fp.sleeping && m.IsBurningMember(fid) && ftb.heat > 0.9f &&
                         // wood contacts must be clearly above the slab top (0.012 m); the
                         // new uneven pile carries the piece at ~0.022 m on thin logs, so
                         // require > 0.012 + 0.005 m rather than the old +0.012 m.
                         woodPatches >= 1 && woodW >= 2.0f && woodMaxY > 0.012f + 0.005f && topContacts >= 1 &&
                         worstWoodGap <= 0.0035f && worstOutsideLiveAabb <= 0.0035f && worstFloorGap <= 0.0035f;
        std::snprintf(buf, sizeof(buf), "at=300s id=%u steps=%d rest=(%.4f,%.4f,%.4f) asleep=%d heat=%.4f totalWeight=%.2f woodPatches=%d(top=%d side=%d) woodWeight=%.2f woodMaxContactY=%.4f floorPatches=%d worstTopSupportGap=%.5f worstSideTopGap=%.5f worstOutsideLiveAabb=%.5f worstFloorGap=%.5f",
                      fid, msteps, fp.position.x, fp.position.y, fp.position.z, (int)fp.sleeping, ftb.heat, ftb.total, woodPatches, topContacts, sideContacts, woodW, woodMaxY, floorPatches, worstWoodGap, worstSideTopGap, worstOutsideLiveAabb, worstFloorGap);
        std::printf("  midburn contacts:%s\n", cdbg.c_str());
        check(mOk, "midburn_refuel_rests_on_or_is_wedged_against_the_visible_remaining_logs_not_old_full_hulls", buf);
        g_json << "\"refuelMidBurn\":{\"at\":" << f6(m.BurnTime()) << ",\"id\":" << fid << ",\"restY\":" << f6(fp.position.y)
               << ",\"heat\":" << f6(ftb.heat) << ",\"woodPatches\":" << woodPatches << ",\"topContacts\":" << topContacts << ",\"sideContacts\":" << sideContacts
               << ",\"worstOutsideLiveAabb\":" << f6(worstOutsideLiveAabb) << ",\"woodWeight\":" << f6(woodW)
               << ",\"woodMaxContactY\":" << f6(woodMaxY) << ",\"worstWoodSupportGap\":" << f6(worstWoodGap)
               << ",\"worstFloorGap\":" << f6(worstFloorGap) << "},\n";
    }

    // ---- [jitter audit] staged / hysteretic burn collapse -------------------
    {
        // (a) World API: stage curve is the continuous curve sampled at equal
        // throttle steps; applied shape is HELD between thresholds; one rebuild
        // per stage, and only while the body sleeps (unless it stays awake and
        // falls firelight::world::kBurnMaxPendingStages behind); collapse never goes backwards.
        using firelight::world::World;
        using firelight::world::BurnDeform;
        const std::uint32_t sid = 13;
        World w(GameSession::MakeConfig());
        for (int i = 0; i < 1500 && !w.allLogsSleeping(); ++i) w.step();
        const bool settled0 = w.allLogsSleeping() && w.logBurnStage(sid) == 0 && w.logShapeRevision(sid) == 0;
        const float t1 = World::burnStageProgress(1), t2 = World::burnStageProgress(2),
                    t3 = World::burnStageProgress(3), t4 = World::burnStageProgress(4);
        bool curveOk = (World::burnStageFor(0.0f) == 0 && World::burnStageFor(1.0f) == firelight::world::kBurnStageCount);
        float worstCurveErr = 0.0f;
        for (int k = 1; k <= firelight::world::kBurnStageCount; ++k) {
            const BurnDeform sd = World::burnDeformForStage(k);
            const BurnDeform cd = World::burnDeformFor(World::burnStageProgress(k));
            worstCurveErr = std::max(worstCurveErr, std::max(std::fabs(sd.axialScale - cd.axialScale), std::fabs(sd.radialScale - cd.radialScale)));
            if (!(sd.axialScale < World::burnDeformForStage(k - 1).axialScale && sd.radialScale < World::burnDeformForStage(k - 1).radialScale)) curveOk = false;
            if (World::burnStageFor(World::burnStageProgress(k)) != k) curveOk = false;
        }
        const BurnDeform d1 = World::burnDeformForStage(1), d2 = World::burnDeformForStage(2);
        w.setLogBurn(sid, t1 * 0.98f);                        // below the stage-1 threshold: held pristine
        const LogPose pb = w.logPose(sid);
        const bool belowHeld = w.logShapeRevision(sid) == 0 && w.logBurnStage(sid) == 0 && w.logBurnApplied(sid) == 0.0f &&
                               pb.radialScale == 1.0f && pb.axialScale == 1.0f;
        w.setLogBurn(sid, t1 + 1.0e-5f);                      // asleep + threshold crossed: exactly one rebuild
        const LogPose p1 = w.logPose(sid);
        const bool firstOk = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1 &&
                             std::fabs(p1.axialScale - d1.axialScale) < 1.0e-6f && std::fabs(p1.radialScale - d1.radialScale) < 1.0e-6f &&
                             std::fabs(p1.burnDeform - t1) < 1.0e-6f;
        w.setLogBurn(sid, t2 * 0.98f);                        // still stage 1: held, no rebuild, same hull/mass
        const LogPose p1b = w.logPose(sid);
        const bool heldOk = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1 && p1b.radialScale == p1.radialScale &&
                            p1b.axialScale == p1.axialScale && p1b.mass == p1.mass && p1b.volume == p1.volume;
        const bool awakeAfterRebuild = !w.logPose(sid).sleeping;   // SetShape(Activate) wakes only the rebuilt body
        w.setLogBurn(sid, t2 + 1.0e-5f);                      // next stage while awake: deferred (pending = 1)
        const bool deferred = w.logShapeRevision(sid) == 1 && w.logBurnStage(sid) == 1;
        bool appliedAtRest = false, stayedHeldWhileAwake = true;
        int waited = 0;
        for (; waited < 1200; ++waited) {
            if (w.logPose(sid).sleeping) {
                w.setLogBurn(sid, t2 + 1.0e-5f);
                if (w.logBurnStage(sid) == 2) { appliedAtRest = true; break; }
            }
            w.setLogBurn(sid, t2 + 1.0e-5f);
            if (w.logBurnStage(sid) != 1) stayedHeldWhileAwake = false;     // must not advance while awake with pending == 1
            w.step();
        }
        const LogPose p2 = w.logPose(sid);
        const bool secondOk = appliedAtRest && w.logShapeRevision(sid) == 2 && w.logBurnStage(sid) == 2 &&
                              std::fabs(p2.radialScale - d2.radialScale) < 1.0e-6f && stayedHeldWhileAwake;
        // bounded staleness: a body still awake is reshaped only once it is 2 stages behind.
        const bool awakeNow = !w.logPose(sid).sleeping;
        w.setLogBurn(sid, t3 + 1.0e-5f);                      // pending 1 while awake: still held
        const bool oneMoreDeferred = w.logBurnStage(sid) == 2;
        w.setLogBurn(sid, t4 + 1.0e-5f);                      // pending 2 while awake: applied (bounded staleness)
        const bool staleBoundOk = awakeNow && oneMoreDeferred && w.logBurnStage(sid) == 4 && w.logShapeRevision(sid) == 3;
        w.setLogBurn(sid, 0.0f);                              // a smaller request never grows the hull back
        const bool monotoneOk = w.logBurnStage(sid) == 4 && w.logShapeRevision(sid) == 3 && w.logBurnRequested(sid) == 0.0f;
        std::string sd = "N=" + std::to_string(firelight::world::kBurnStageCount) + " settled=" + std::to_string((int)settled0) + " curveOk=" + std::to_string((int)curveOk) +
                         " worstStageCurveErr=" + f6(worstCurveErr) + " belowHeld=" + std::to_string((int)belowHeld) + " first=" + std::to_string((int)firstOk) +
                         " held=" + std::to_string((int)heldOk) + " awakeAfterRebuild=" + std::to_string((int)awakeAfterRebuild) + " deferred=" + std::to_string((int)deferred) +
                         " appliedAtRest=" + std::to_string((int)appliedAtRest) + " waited=" + std::to_string(waited) + " second=" + std::to_string((int)secondOk) +
                         " staleBound=" + std::to_string((int)staleBoundOk) + " monotone=" + std::to_string((int)monotoneOk) +
                         " stage1(ax,rad)=(" + f6(d1.axialScale) + "," + f6(d1.radialScale) + ")";
        check(settled0 && curveOk && worstCurveErr < 2.0e-5f && belowHeld && firstOk && heldOk && awakeAfterRebuild && deferred && secondOk && staleBoundOk && monotoneOk,
              "burn_collapse_is_staged_held_at_rest_and_bounded_when_awake", sd);
        g_json << "\"burnStaging\":{\"stages\":" << firelight::world::kBurnStageCount << ",\"maxPendingStages\":" << firelight::world::kBurnMaxPendingStages
               << ",\"worstStageCurveErr\":" << f6(worstCurveErr) << ",\"stage1Axial\":" << f6(d1.axialScale) << ",\"stage1Radial\":" << f6(d1.radialScale) << "},\n";
    }
    {
        // (b) [LOGS around scheduled shared collapse waves] Deterministic real
        // session: 3 scripted throws -> ignite -> burn to the last mass-sized
        // finish, sampled every fixed 1/60 s step.  v0.2/v0.3 fed each log's
        // continuous target to Jolt every step, so ~105 desynchronised stage
        // deadlines woke the pile over and over (wakeBursts 302, awakeFrac
        // 3.93 %, minQuiet 0.05 s, fuelPath 2970 mm).  The policy asserted here
        // is the shared-wave one: burning logs are reshaped ONLY on a wave step
        // (global burnTime multiple of kBurnWaveIntervalSec) where several logs
        // jump to their own target stage in the same fixed step, the pile is
        // completely asleep between waves (no awake step >2 s after a rebuild,
        // no unattributed wake), per-log build durations/finish times stay
        // distinct, and the per-step impulse stays bounded.  A rebuild may jump
        // several stages, so revisions are no longer 20 per log; the wave
        // signature (multi-log rebuild steps, fewer revisions than stages) is
        // asserted instead of the old one-rebuild-per-stage arithmetic.
        GameSession j; j.SetSeed(7.0f); j.SettleAll(1200);
        const bool jIgn = PlayToIgnite(j);
        firelight::world::World& jw = j.World();
        LogPose prevPose[16]; bool prevSleeping[16] = {}; bool prevUsable[16] = {}; std::uint64_t prevRev[16] = {};
        for (int id = 1; id <= 15; ++id) {
            const std::uint32_t uid = (std::uint32_t)id;
            prevPose[id] = jw.logPose(uid); prevSleeping[id] = prevPose[id].sleeping;
            prevUsable[id] = prevPose[id].inWorld && !prevPose[id].held;
            prevRev[id] = jw.logShapeRevision(uid);
        }
        long long jSteps = 0, jRebuilds = 0, jBursts = 0, jAwakeFuel = 0, jAsleepFuel = 0, jStepsWithAnyAwake = 0;
        long long impulseDbg = 0;   // [stage12-coals] diagnostic: report the largest step impulses
        long long jAsleepNoContacts = 0, jAsleepStaleStage = 0, jUnattributedWakes = 0, jAwakeAwayFromRebuild = 0;
        int jAsleepMaxStageLag = 0;   // [collapse waves] sleeping logs may await the next wave, bounded below
        long long jMultiRebuildSteps = 0, jMultiWakeSteps = 0; int jMaxRebuildsInStep = 0, jMaxWakesInStep = 0;
        double jPathMm = 0.0, jMaxAwakeStepMm = 0.0, jMaxAwakeStepDeg = 0.0;
        auto jAngleDeg = [](const Quat& a, const Quat& b) {
            double d = (double)a.x * b.x + (double)a.y * b.y + (double)a.z * b.z + (double)a.w * b.w;
            if (d < 0.0) d = -d;
            if (d > 1.0) d = 1.0;
            return 2.0 * std::acos(d) * 57.29577951308232;
        };
        double jMaxAwakeSpeed = 0.0, jMaxAwakeOmegaDeg = 0.0, jMaxSleepSpeed = 0.0;
        // [FIRE around the same waves] Per-step render-state telemetry sampled
        // from 0.5 s before to 1.5 s after every scheduled wave.  rootEmission =
        // sum(root height * intensity), flameEmission = sum(flame height *
        // intensity), bodyFire = sum(active body fire strength).  These are the
        // renderer inputs that drive flame brightness: a collapse that flashes
        // the fire would show as a spike in one/all of them, not in the logs.
        struct FireWave {
            double t = 0.0;
            bool rebuilt = false;
            int preN = 0, lateN = 0;
            double preRoot = 0, preFlame = 0, preFire = 0;
            double peakRoot = 0, peakFlame = 0, peakFire = 0;
            double at1Root = -1, at1Flame = -1, at1Fire = -1;
            double lateRoot = 0, lateFlame = 0, lateFire = 0;
            double preRoots = 0, preFlames = 0;
            int maxRoots = 0, maxFlames = 0, minRoots = 1 << 30, minFlames = 1 << 30;
        };
        constexpr int kFireWaveMax = 48;
        FireWave fw[kFireWaveMax];
        int fwN = 0;
        for (double t = kBurnWaveIntervalSec; t < 800.0 && fwN < kFireWaveMax; t += kBurnWaveIntervalSec) {
            fw[fwN] = FireWave{};
            fw[fwN].t = t;
            ++fwN;
        }
        auto sampleFireWaves = [&]() {
            const double bt = j.BurnTime();
            bool inWindow = false;
            for (int w = 0; w < fwN; ++w)
                if (bt >= fw[w].t - 0.5 && bt < fw[w].t + 1.5) { inWindow = true; break; }
            if (!inWindow) return;
            GameRenderState rs;
            j.BuildRenderState(rs);
            double rootEmission = 0, flameEmission = 0, bodyFire = 0;
            for (int k = 0; k < rs.rootCount; ++k) rootEmission += (double)rs.rootData[k].x * rs.rootData[k].z;
            for (int k = 0; k < rs.flameCount; ++k) flameEmission += (double)rs.flameData[k].x * rs.flameData[k].z;
            for (int k = 0; k < rs.bodyCount; ++k) bodyFire += rs.bodyThermal[k].z;
            for (int w = 0; w < fwN; ++w) {
                FireWave& f = fw[w];
                if (bt >= f.t - 0.5 && bt < f.t - 1.0e-9) {
                    ++f.preN; f.preRoot += rootEmission; f.preFlame += flameEmission; f.preFire += bodyFire;
                    f.preRoots += rs.rootCount; f.preFlames += rs.flameCount;
                } else if (bt >= f.t - 1.0e-9 && bt < f.t + 1.5) {
                    f.peakRoot = std::max(f.peakRoot, rootEmission);
                    f.peakFlame = std::max(f.peakFlame, flameEmission);
                    f.peakFire = std::max(f.peakFire, bodyFire);
                    f.maxRoots = std::max(f.maxRoots, rs.rootCount);
                    f.maxFlames = std::max(f.maxFlames, rs.flameCount);
                    f.minRoots = std::min(f.minRoots, rs.rootCount);
                    f.minFlames = std::min(f.minFlames, rs.flameCount);
                    if (bt >= f.t + 1.0 - 1.0e-9) {
                        ++f.lateN; f.lateRoot += rootEmission; f.lateFlame += flameEmission; f.lateFire += bodyFire;
                    }
                    if (f.at1Root < 0.0 && bt >= f.t + 0.95) {
                        f.at1Root = rootEmission; f.at1Flame = flameEmission; f.at1Fire = bodyFire;
                    }
                }
            }
        };
        long long stepsSinceRebuild = 1000000, quietRun = 0, minQuietRun = 1000000000;
        bool seenAwake = false;
        long long prevWaveIndex = BurnWaveIndexAt(j.BurnTime());
        while (jSteps < 60 * 1000 && j.GetPhase() == Phase::Burning) {
            j.StepFixed();
            ++jSteps;
            LogPose cur[16]; bool curUsable[16] = {}; bool rebuildStep = false;
            int fuelAwake = 0, rebuildLogs = 0, wakesThisStep = 0;
            for (int id = 1; id <= 15; ++id) {
                const std::uint32_t uid = (std::uint32_t)id;
                cur[id] = jw.logPose(uid);
                curUsable[id] = cur[id].inWorld && !cur[id].held;
                const std::uint64_t rev = jw.logShapeRevision(uid);
                if (rev != prevRev[id]) { rebuildStep = true; ++rebuildLogs; jRebuilds += (long long)(rev - prevRev[id]); }
            }
            const long long dSince = rebuildStep ? 0 : stepsSinceRebuild + 1;
            for (int id = 1; id <= 15; ++id) {
                const std::uint32_t uid = (std::uint32_t)id;
                const SimBody& tb = j.Thermal()[(size_t)(id - 1)];
                const bool fuel = tb.bornAt >= 0.0 || tb.consumed;
                const LogPose& p = cur[id];
                if (fuel && curUsable[id]) {
                    const double speedNow = std::sqrt((double)p.linearVelocity.x * p.linearVelocity.x +
                                                      (double)p.linearVelocity.y * p.linearVelocity.y +
                                                      (double)p.linearVelocity.z * p.linearVelocity.z);
                    const double omegaDegNow = std::sqrt((double)p.angularVelocity.x * p.angularVelocity.x +
                                                         (double)p.angularVelocity.y * p.angularVelocity.y +
                                                         (double)p.angularVelocity.z * p.angularVelocity.z) * 57.29577951308232;
                    double dmm = 0.0, ddeg = 0.0;
                    if (prevUsable[id]) {
                        const float dx = p.position.x - prevPose[id].position.x, dy = p.position.y - prevPose[id].position.y, dz = p.position.z - prevPose[id].position.z;
                        dmm = std::sqrt((double)dx * dx + (double)dy * dy + (double)dz * dz) * 1000.0;
                        ddeg = jAngleDeg(prevPose[id].orientation, p.orientation);
                    }
                    if (p.sleeping) {
                        ++jAsleepFuel;
                        jMaxSleepSpeed = std::max(jMaxSleepSpeed, speedNow);
                        if (j.LogContactSources(uid).empty()) ++jAsleepNoContacts;
                        const float want = tb.consumed ? 1.0f : (float)tb.burn;
                        {
                            const int wantStage = firelight::world::World::burnStageFor(want);
                            const int appliedStage = jw.logBurnStage(uid);
                            if (appliedStage < wantStage) {
                                ++jAsleepStaleStage;
                                jAsleepMaxStageLag = std::max(jAsleepMaxStageLag, wantStage - appliedStage);
                            }
                        }
                    } else {
                        ++fuelAwake; ++jAwakeFuel;
                        jMaxAwakeSpeed = std::max(jMaxAwakeSpeed, speedNow);
                        jMaxAwakeOmegaDeg = std::max(jMaxAwakeOmegaDeg, omegaDegNow);
                        if ((dmm > 7.5 || ddeg > 40.0) && impulseDbg < 24) { ++impulseDbg; std::fprintf(stderr, "IMPULSE step=%lld bt=%.3f id=%d dmm=%.3f ddeg=%.3f stage=%d burn=%.4f rebuildStep=%d\n", jSteps, j.BurnTime(), id, dmm, ddeg, (int)jw.logBurnStage(uid), tb.burn, (int)rebuildStep); }
                        jPathMm += dmm; jMaxAwakeStepMm = std::max(jMaxAwakeStepMm, dmm);
                        jMaxAwakeStepDeg = std::max(jMaxAwakeStepDeg, ddeg);
                        if (dSince > 120) ++jAwakeAwayFromRebuild;
                    }
                    if (prevUsable[id] && prevSleeping[id] && !p.sleeping) {     // asleep -> awake
                        ++jBursts; ++wakesThisStep;
                        if (dSince > 120) ++jUnattributedWakes;
                    }
                }
                prevPose[id] = p; prevSleeping[id] = p.sleeping; prevUsable[id] = curUsable[id]; prevRev[id] = jw.logShapeRevision(uid);
            }
            stepsSinceRebuild = dSince;
            if (rebuildLogs > 1) ++jMultiRebuildSteps;
            if (wakesThisStep > 1) ++jMultiWakeSteps;
            jMaxRebuildsInStep = std::max(jMaxRebuildsInStep, rebuildLogs);
            jMaxWakesInStep = std::max(jMaxWakesInStep, wakesThisStep);
            const double waveBtNow = j.BurnTime();
            const long long waveIdxNow = BurnWaveIndexAt(waveBtNow);
            if (waveIdxNow != prevWaveIndex) {
                prevWaveIndex = waveIdxNow;
                if (rebuildLogs > 0) {
                    for (int w = 0; w < fwN; ++w)
                        if (waveBtNow >= fw[w].t - 1.0e-9 && waveBtNow < fw[w].t + 0.035) fw[w].rebuilt = true;
                }
            }
            sampleFireWaves();
            if (fuelAwake > 0) {
                // quietRun = whole steps with NO awake fuel log since the previous
                // active interval; the smallest such run is the shortest stable phase.
                if (seenAwake && quietRun > 0) minQuietRun = std::min(minQuietRun, quietRun);
                seenAwake = true;
                ++jStepsWithAnyAwake; quietRun = 0;
            } else {
                ++quietRun;
            }
        }
        int stagesEnd[16] = {}; int atFull = 0, fuelLogs = 0; std::uint64_t revSum = 0;
        for (int id = 1; id <= 15; ++id) {
            const SimBody& tb = j.Thermal()[(size_t)(id - 1)];
            if (!(tb.bornAt >= 0.0 || tb.consumed)) continue;
            ++fuelLogs; stagesEnd[id] = jw.logBurnStage((std::uint32_t)id); revSum += jw.logShapeRevision((std::uint32_t)id);
            if (stagesEnd[id] == firelight::world::kBurnStageCount) ++atFull;
        }
        const long long fuelSteps = jAwakeFuel + jAsleepFuel;
        const double awakeFrac = fuelSteps > 0 ? (double)jAwakeFuel / (double)fuelSteps : 1.0;
        const double quiescent = jSteps > 0 ? 1.0 - (double)jStepsWithAnyAwake / (double)jSteps : 0.0;
        const double minQuietSec = minQuietRun < 1000000000LL ? (double)minQuietRun / 60.0 : 0.0;
        // [LOGS gate] Shared-wave regression, measured on the final exe
        // (seed 7, burn scale 1, 47,518 fixed steps):
        //   rebuilds 99 (< 6*20 stages: waves jump several stages),
        //   multiRebuildSteps 21 / maxRebuildsInStep 6 (shared pulses vs v0.3
        //   never having a multi-log rebuild step), wakeBursts 107 (v0.1 158,
        //   v0.3 302), awakeFrac 0.0136 (v0.1 .0297, v0.3 .0393), quiescent
        //   .9824 (v0.1 .9658, v0.3 .9154), minQuietSec 30.8 s (v0.1 15.63,
        //   v0.3 0.05), awakeAwayFromRebuild 0 (v0.3 330), maxAwakeStep
        //   3.64 mm / 9.14 deg (v0.1 6.44 / 31.88, v0.3 6.14 / 19.84),
        //   fuelPath 769 mm (v0.1 1979, v0.3 2970).
        // The velocity gates bound the motion of awake logs and require sleep
        // to be real rest (sleeping logs carry no residual speed).
        const double jSpeedGate = 0.60, jOmegaGateDeg = 400.0, jSleepSpeedGate = 1.0e-4;
        const bool jitterOk = jIgn && j.GetPhase() == Phase::BurnedOut && fuelLogs == 6 && atFull == 6 &&
                              revSum == (std::uint64_t)jRebuilds &&
                              jRebuilds < (long long)(fuelLogs * firelight::world::kBurnStageCount) &&
                              jMultiRebuildSteps >= 20 && jMaxRebuildsInStep >= 5 && jBursts <= 158 &&
                              awakeFrac <= 0.025 && quiescent >= 0.97 && jUnattributedWakes == 0 &&
                              jAwakeAwayFromRebuild == 0 && minQuietRun >= 720 &&
                              jAsleepNoContacts == 0 && jAsleepMaxStageLag <= 3 &&
                              jMaxAwakeStepMm < 7.5 && jMaxAwakeStepDeg < 40.0 &&
                              jMaxAwakeSpeed <= jSpeedGate && jMaxAwakeOmegaDeg <= jOmegaGateDeg &&
                              jMaxSleepSpeed <= jSleepSpeedGate;
        char jb[1800];
        std::snprintf(jb, sizeof(jb), "WAVES interval=%.1fs ignited=%d steps=%lld btEnd=%.3f rebuilds=%lld (fuelLogs=%d stagesAtEnd=%d revSum=%llu stageSum=%d) wakeBursts=%lld "
                      "multiRebuildSteps=%lld multiWakeSteps=%lld maxRebuildsInStep=%d maxWakesInStep=%d "
                      "awakeFrac=%.5f quiescent=%.5f minQuietSec=%.2f unattributedWakes=%lld awakeAwayFromRebuild=%lld "
                      "asleepNoContacts=%lld asleepStaleStage=%lld asleepMaxStageLag=%d maxAwakeStepMm=%.4f maxAwakeStepDangDeg=%.4f "
                      "maxAwakeSpeedMps=%.4f maxAwakeOmegaDegS=%.2f maxSleepSpeedMps=%.7f fuelPathMm=%.2f",
                      kBurnWaveIntervalSec, (int)jIgn, jSteps, j.BurnTime(), jRebuilds, fuelLogs, atFull, (unsigned long long)revSum,
                      fuelLogs * firelight::world::kBurnStageCount, jBursts,
                      jMultiRebuildSteps, jMultiWakeSteps, jMaxRebuildsInStep, jMaxWakesInStep,
                      awakeFrac, quiescent, minQuietSec, jUnattributedWakes, jAwakeAwayFromRebuild,
                      jAsleepNoContacts, jAsleepStaleStage, jAsleepMaxStageLag, jMaxAwakeStepMm, jMaxAwakeStepDeg,
                      jMaxAwakeSpeed, jMaxAwakeOmegaDeg, jMaxSleepSpeed, jPathMm);
        check(jitterOk, "shared_collapse_waves_keep_logs_quiescent_between_waves_no_microtremble", jb);
        g_json << "\"burnJitter\":{\"waveIntervalSec\":" << f6(kBurnWaveIntervalSec)
               << ",\"steps\":" << jSteps << ",\"rebuilds\":" << jRebuilds << ",\"wakeBursts\":" << jBursts
               << ",\"multiRebuildSteps\":" << jMultiRebuildSteps << ",\"multiWakeSteps\":" << jMultiWakeSteps << ",\"maxRebuildsInStep\":" << jMaxRebuildsInStep << ",\"maxWakesInStep\":" << jMaxWakesInStep
               << ",\"awakeFrac\":" << f6(awakeFrac) << ",\"quiescent\":" << f6(quiescent) << ",\"minQuietSec\":" << f6(minQuietSec)
               << ",\"unattributedWakes\":" << jUnattributedWakes << ",\"awakeAwayFromRebuild\":" << jAwakeAwayFromRebuild
               << ",\"asleepNoContacts\":" << jAsleepNoContacts << ",\"asleepStaleStage\":" << jAsleepStaleStage
               << ",\"asleepMaxStageLag\":" << jAsleepMaxStageLag
               << ",\"maxAwakeStepMm\":" << f6(jMaxAwakeStepMm) << ",\"maxAwakeStepDangDeg\":" << f6(jMaxAwakeStepDeg)
               << ",\"maxAwakeSpeedMps\":" << f6(jMaxAwakeSpeed) << ",\"maxAwakeOmegaDegS\":" << f6(jMaxAwakeOmegaDeg)
               << ",\"maxSleepSpeedMps\":" << f6(jMaxSleepSpeed) << ",\"revSum\":" << revSum << ",\"fuelPathMm\":" << jPathMm << "},\n";

        // [FIRE gate, measured independently of the log metrics] Aggregate the
        // per-wave render telemetry over every scheduled wave that really
        // rebuilt at least one log.  For each telemetry channel compare the
        // peak in the first 0.5 s after the wave and the value 1 s after it
        // with that wave's own 0.5 s pre-wave mean.  A sustained flash would
        // keep the 1 s / late (1.0..1.5 s) ratios far above 1; a transient
        // spike must be bounded and already gone by 1 s.  Root/flame counts
        // must never drop out during a wave (no flash-to-dark either).
        int fireWavesUsed = 0;
        double fPeakRoot = 0, fPeakFlame = 0, fPeakFire = 0;
        double fAt1Root = 0, fAt1Flame = 0, fAt1Fire = 0;
        double fLateRootLo = 1e9, fLateRootHi = 0, fLateFlameLo = 1e9, fLateFlameHi = 0, fLateFireLo = 1e9, fLateFireHi = 0;
        double fMinRootFrac = 1e9, fMinFlameFrac = 1e9;
        double fWorstWaveT = 0;
        for (int w = 0; w < fwN; ++w) {
            const FireWave& f = fw[w];
            if (!f.rebuilt || f.preN < 10 || f.lateN < 10 || f.at1Root < 0.0) continue;
            const double preRoot = f.preRoot / f.preN, preFlame = f.preFlame / f.preN, preFire = f.preFire / f.preN;
            if (preRoot < 1.0e-6 || preFlame < 1.0e-6 || preFire < 1.0e-6) continue;
            ++fireWavesUsed;
            const double pr = f.peakRoot / preRoot, pf = f.peakFlame / preFlame, pb = f.peakFire / preFire;
            if (pr > fPeakRoot || (fPeakRoot == 0)) { fWorstWaveT = f.t; }
            fPeakRoot = std::max(fPeakRoot, pr);
            fPeakFlame = std::max(fPeakFlame, pf);
            fPeakFire = std::max(fPeakFire, pb);
            fAt1Root = std::max(fAt1Root, f.at1Root / preRoot);
            fAt1Flame = std::max(fAt1Flame, f.at1Flame / preFlame);
            fAt1Fire = std::max(fAt1Fire, f.at1Fire / preFire);
            const double lr = (f.lateRoot / f.lateN) / preRoot, lf = (f.lateFlame / f.lateN) / preFlame, lb = (f.lateFire / f.lateN) / preFire;
            fLateRootLo = std::min(fLateRootLo, lr); fLateRootHi = std::max(fLateRootHi, lr);
            fLateFlameLo = std::min(fLateFlameLo, lf); fLateFlameHi = std::max(fLateFlameHi, lf);
            fLateFireLo = std::min(fLateFireLo, lb); fLateFireHi = std::max(fLateFireHi, lb);
            fMinRootFrac = std::min(fMinRootFrac, (double)f.minRoots / (f.preRoots / f.preN));
            fMinFlameFrac = std::min(fMinFlameFrac, (double)f.minFlames / (f.preFlames / f.preN));
            std::printf("  fireWave t=%.0f roots(preMean/min/max)=%.2f/%d/%d flames(preMean/min/max)=%.2f/%d/%d "
                        "rootEm(pre/peak/at1/late)=%.4f/%.4f/%.4f/%.4f flameEm(pre/peak/at1/late)=%.4f/%.4f/%.4f/%.4f "
                        "bodyFire(pre/peak/at1/late)=%.4f/%.4f/%.4f/%.4f\n",
                        f.t, f.preRoots / f.preN, f.minRoots, f.maxRoots, f.preFlames / f.preN, f.minFlames, f.maxFlames,
                        preRoot, f.peakRoot, f.at1Root, f.lateRoot / f.lateN,
                        preFlame, f.peakFlame, f.at1Flame, f.lateFlame / f.lateN,
                        preFire, f.peakFire, f.at1Fire, f.lateFire / f.lateN);
        }
        // Gates (measured after the fire-root emission budget was added):
        //   root emission peak <= 1.20x pre, +1 s <= 1.12x, 0.5..1.5 s mean
        //   <= 1.12x pre (and >= 0.30x: it may dim briefly but not go dark);
        //   flame-particle emission peak <= 1.60x (a sub-second flicker),
        //   +1 s <= 1.25x and 0.5..1.5 s mean <= 1.20x (measured 1.488 /
        //   1.162 / 1.140 worst cases); body fire strength flat within 0.5 %;
        //   root/flame COUNT may change when Jolt regenerates contacts, but
        //   must not fall below 45 % of the pre-wave count.  A long brightness
        //   flash would keep the +1 s or the 0.5..1.5 s mean ratios high.
        const bool fireOk = fireWavesUsed >= 15 &&
                            fPeakRoot <= 1.20 && fAt1Root <= 1.12 && fLateRootLo >= 0.30 && fLateRootHi <= 1.12 &&
                            fPeakFlame <= 1.60 && fAt1Flame <= 1.25 && fLateFlameLo >= 0.80 && fLateFlameHi <= 1.20 &&
                            fPeakFire <= 1.005 && fAt1Fire <= 1.005 && fLateFireLo >= 0.94 && fLateFireHi <= 1.005 &&
                            fMinRootFrac >= 0.45 && fMinFlameFrac >= 0.45;
        char fb[1400];
        std::snprintf(fb, sizeof(fb), "FIRE waves=%d telemetry frames sampled every fixed step [-0.5s,+1.5s] worstWaveT=%.1f "
                      "peakRatio(rootEmission/flameEmission/bodyFire)=(%.3f/%.3f/%.3f) at1sRatio=(%.3f/%.3f/%.3f) "
                      "lateMeanRatioRoot=[%.3f,%.3f] lateMeanRatioFlame=[%.3f,%.3f] lateMeanRatioFire=[%.3f,%.3f] "
                      "minCountFraction(root/flame)=(%.3f/%.3f)",
                      fireWavesUsed, fWorstWaveT, fPeakRoot, fPeakFlame, fPeakFire, fAt1Root, fAt1Flame, fAt1Fire,
                      fLateRootLo, fLateRootHi, fLateFlameLo, fLateFlameHi, fLateFireLo, fLateFireHi, fMinRootFrac, fMinFlameFrac);
        std::printf("  fire-wave telemetry: %s\n", fb);
        check(fireOk, "fire_telemetry_does_not_flash_sustained_during_shared_collapse_waves", fb);
        g_json << "\"fireWaveTelemetry\":{\"waves\":" << fireWavesUsed << ",\"worstWaveTimeSec\":" << f6(fWorstWaveT)
               << ",\"peakRatioRoot\":" << f6(fPeakRoot) << ",\"peakRatioFlame\":" << f6(fPeakFlame) << ",\"peakRatioBodyFire\":" << f6(fPeakFire)
               << ",\"at1sRatioRoot\":" << f6(fAt1Root) << ",\"at1sRatioFlame\":" << f6(fAt1Flame) << ",\"at1sRatioBodyFire\":" << f6(fAt1Fire)
               << ",\"lateRatioRoot\":" << f6(fLateRootHi) << ",\"lateRatioFlame\":" << f6(fLateFlameHi) << ",\"lateRatioBodyFire\":" << f6(fLateFireHi)
               << ",\"minCountFractionRoot\":" << f6(fMinRootFrac) << ",\"minCountFractionFlame\":" << f6(fMinFlameFrac) << "},\n";
    }


    {
        // (c) [SOFT ASH] Independent regression for the ash contact model.
        // One fresh rack log is picked and released with ZERO throw velocity
        // at x=0.35,z=-0.08 on the hearth slab (exposed ash-covered floor,
        // collider 1005) from the 0.30 m hold plane.  Every fixed step records
        // the speed before the first real floor contact (downward), the
        // upward / angular velocity after it, the rise of the centre above its
        // first-contact height, and the number of steps until Jolt reports the
        // body asleep.  The soft-ash law must absorb the drop without a
        // rebound, never leave the log hovering (it must be asleep with a real
        // 1001/1005 contact, not suspended above it), and settle well inside
        // 1.5 s of the first contact.  This is contact tuning only: no pose is
        // written and no body is frozen; the same table is also exercised for
        // the burning pile by the wave test above (awakeAwayFromRebuild == 0,
        // asleepNoContacts == 0, awakeFrac <= 2.5 %).
        GameSession a;
        a.SetSeed(7.0f);
        const bool aSettled = a.SettleAll(2400);
        const bool aPicked = a.TryPickDefault();
        const std::uint32_t aid = a.HoldId();
        a.SetAimFromPlane(0.35f, -0.08f);
        const bool aReleased = aPicked && a.Release(false);
        const LogPose ap0 = a.World().logPose(aid);
        const double startY = ap0.position.y;
        long long aSteps = 0, hitStep = -1, sleepStep = -1;
        double maxDownSpeed = 0.0, maxUpAfter = 0.0, hitY = 0.0, maxAfterY = -1.0e9, maxAfterOmegaDeg = 0.0;
        std::uint32_t hitWith = 0;
        bool sawAsh = false, restAsh = false;
        for (; aReleased && aSteps < 60 * 8; ++aSteps) {
            a.StepFixed();
            const LogPose p = a.World().logPose(aid);
            bool ashTouch = false;
            std::uint32_t ashId = 0;
            for (const auto& c : a.LogContactSources(aid))
                if (c.other == 1001u || c.other == 1005u) { ashTouch = true; ashId = c.other; break; }
            const double vy = p.linearVelocity.y;
            const double omegaDeg = std::sqrt((double)p.angularVelocity.x * p.angularVelocity.x +
                                              (double)p.angularVelocity.y * p.angularVelocity.y +
                                              (double)p.angularVelocity.z * p.angularVelocity.z) * 57.29577951308232;
            if (!sawAsh) {
                if (ashTouch) {
                    sawAsh = true; hitStep = aSteps + 1; hitY = p.position.y; hitWith = ashId;
                } else {
                    maxDownSpeed = std::max(maxDownSpeed, -vy);
                }
            }
            if (sawAsh) {
                maxUpAfter = std::max(maxUpAfter, vy);
                maxAfterY = std::max(maxAfterY, (double)p.position.y);
                maxAfterOmegaDeg = std::max(maxAfterOmegaDeg, omegaDeg);
                if (p.sleeping) { sleepStep = aSteps + 1; break; }
            }
        }
        const LogPose rest = a.World().logPose(aid);
        if (sawAsh) {
            for (const auto& c : a.LogContactSources(aid))
                if (c.other == 1001u || c.other == 1005u) restAsh = true;
        }
        const double settleSec = (sawAsh && sleepStep >= 0) ? (double)(sleepStep - hitStep) / 60.0 : -1.0;
        const double dropHeightM = startY - rest.position.y;
        const double riseMm = (sawAsh && maxAfterY > -1.0e8) ? (maxAfterY - hitY) * 1000.0 : -1.0;
        const double restSpeed = std::sqrt((double)rest.linearVelocity.x * rest.linearVelocity.x +
                                           (double)rest.linearVelocity.y * rest.linearVelocity.y +
                                           (double)rest.linearVelocity.z * rest.linearVelocity.z);
        const bool softOk = aSettled && aPicked && aReleased && sawAsh && restAsh && rest.sleeping && sleepStep >= 0 &&
                            maxDownSpeed >= 0.8 && maxUpAfter <= 0.035 && settleSec >= 0.0 && settleSec <= 1.5 &&
                            riseMm <= 2.0 && maxAfterOmegaDeg <= 720.0 && restSpeed <= 1.0e-4;
        char sb[1100];
        std::snprintf(sb, sizeof(sb), "pickedId=%u hitAshId=%u dropHeightM=%.4f preImpactDownSpeedMps=%.4f "
                      "maxPostAshUpSpeedMps=%.5f reboundRiseMm=%.3f postContactMaxOmegaDegS=%.2f settleSec=%.3f "
                      "stepsAfterHit=%lld restAsleep=%d restAshContact=%d restY=%.4f startY=%.4f restSpeedMps=%.7f",
                      aid, hitWith, dropHeightM, maxDownSpeed, maxUpAfter, riseMm, maxAfterOmegaDeg, settleSec,
                      sleepStep - hitStep, (int)rest.sleeping, (int)restAsh, rest.position.y, startY, restSpeed);
        check(softOk, "soft_ash_landing_absorbs_rebound_and_settles_in_real_contact", sb);
        g_json << "\"softAsh\":{\"pickedId\":" << aid << ",\"hitAshId\":" << hitWith
               << ",\"dropHeightM\":" << f6(dropHeightM) << ",\"preImpactDownSpeedMps\":" << f6(maxDownSpeed)
               << ",\"maxPostAshUpSpeedMps\":" << f6(maxUpAfter) << ",\"reboundRiseMm\":" << f6(riseMm)
               << ",\"postContactMaxOmegaDegS\":" << f6(maxAfterOmegaDeg) << ",\"settleSec\":" << f6(settleSec)
               << ",\"stepsAfterHit\":" << (sleepStep - hitStep) << ",\"restAsleep\":" << (rest.sleeping ? "true" : "false")
               << ",\"restAshContact\":" << (restAsh ? "true" : "false") << ",\"restY\":" << f6(rest.position.y)
               << ",\"restSpeedMps\":" << f6(restSpeed) << "},\n";
    }


    // =====================================================================
    // 15. [gameplay] v0.2 gameplay: R reloads the RIGHT-HAND RACK (never
    //     resets world / burning logs / embers / clocks) and any spare in the
    //     rack can be selected by pointing at its live hull.
    // =====================================================================
    {
        auto sameThermal = [](const SimBody& a, const SimBody& b) {
            return a.heat == b.heat && a.burn == b.burn && a.total == b.total && a.nsrc == b.nsrc &&
                   a.consumed == b.consumed && a.burnClock == b.burnClock && a.age == b.age &&
                   a.bornAt == b.bornAt && a.emberHeat == b.emberHeat && a.ashAge == b.ashAge &&
                   a.burnMassKg == b.burnMassKg && a.burnDuration == b.burnDuration;
        };
        auto samePose = [](const LogPose& a, const LogPose& b) {
            return a.position.x == b.position.x && a.position.y == b.position.y && a.position.z == b.position.z &&
                   a.orientation.x == b.orientation.x && a.orientation.y == b.orientation.y &&
                   a.orientation.z == b.orientation.z && a.orientation.w == b.orientation.w;
        };
        // Wide framing eye (FinalRenderer kCamWide): target (0.46,0.25,0.0), az 2, el 15, dist 2 m.
        const float azr = 2.0f * 3.14159265358979323846f / 180.0f;
        const float elr = 15.0f * 3.14159265358979323846f / 180.0f;
        const Vec3 eye{ 0.46f + 2.0f * std::sin(azr) * std::cos(elr), 0.25f + 2.0f * std::sin(elr), 2.0f * std::cos(azr) * std::cos(elr) };
        auto rayTo = [&eye](const Vec3& t) { return Vec3{ t.x - eye.x, t.y - eye.y, t.z - eye.z }; };

        // ---- (a) point-select: every visible spare is recovered by pointing at its hull ----
        GameSession ps; ps.SetSeed(7.0f); ps.SettleAll(800);
        const std::vector<uint32_t> spareIds = ps.RackSpareIds();
        bool idsOk = spareIds.size() == 12 && ps.RackRemainingCount() == 12;
        for (size_t i = 0; i < spareIds.size(); ++i) idsOk = idsOk && spareIds[i] == (uint32_t)(i + 1);
        check(idsOk, "v02_rack_spare_ids_are_the_12_fresh_logs", "count=" + std::to_string(spareIds.size()) + " rack=" + std::to_string(ps.RackRemainingCount()));
        std::vector<uint32_t> visible;
        std::vector<Vec3> witness;
        std::string visMap;
        for (uint32_t id : spareIds) {
            const LogPose p = ps.World().logPose(id);
            const auto& mv = firelight::world::splitwood_assets::kVariants[p.meshVariant];
            const float kx = (2.0f * p.halfLength * p.axialScale) / mv.length_m;
            const float kr = (p.buttRadius * p.radialScale) / mv.r0_m;
            bool found = false;
            for (std::size_t hi = 0; hi < mv.hull_count && !found; ++hi) {
                const auto& h = mv.hull[hi];
                const Vec3 w = GameSession::QRotate(p.orientation, Vec3{ -h.y * kr, h.x * kx, h.z * kr });
                const Vec3 pt{ p.position.x + w.x, p.position.y + w.y, p.position.z + w.z };
                if (ps.SpareAtRay(eye, rayTo(pt)) == id) { found = true; witness.push_back(pt); }
            }
            if (found) { visible.push_back(id); visMap += " " + std::to_string(id); }
            else visMap += " (" + std::to_string(id) + ":hidden)";
        }
        check(visible.size() >= 6, "v02_point_select_finds_each_visible_rack_piece", "visible=" + std::to_string(visible.size()) + " of 12:" + visMap);
        // click the first four visibly distinct pieces (first one is the default top log 11)
        std::vector<uint32_t> targets;
        for (size_t i = 0; i < visible.size() && targets.size() < 4; ++i) {
            if (std::find(targets.begin(), targets.end(), visible[i]) == targets.end()) targets.push_back(visible[i]);
        }
        // Make sure at least 3 DIFFERENT pieces other than the default are among the tested ones when possible
        if (targets.size() >= 3 && targets[0] == 11) std::swap(targets[0], targets[targets.size() - 1]);
        int pickOk = 0;
        std::string pickDetail;
        for (uint32_t want : targets) {
            // witness point for this id
            const size_t wi = (size_t)(std::find(visible.begin(), visible.end(), want) - visible.begin());
            GameSession one; one.SetSeed(7.0f); one.SettleAll(800);
            uint32_t got = 0;
            const bool ok = one.TryPickAtRay(eye, rayTo(witness[wi]), got);
            const bool exact = ok && got == want && one.HoldId() == want && one.IsHolding() && !one.IsRackSpare(want);
            if (exact) ++pickOk;
            pickDetail += " " + std::to_string(want) + "->" + std::to_string(got) + (exact ? "=OK" : "=BAD");
        }
        check(targets.size() >= 4 && pickOk == (int)targets.size(), "v02_click_picks_the_specific_pointed_spare_not_only_the_default_top_log", "picks:" + pickDetail);
        // The ray only ever picks pickable spares: empty space and a hearth-origin log are not selectable.
        const LogPose hp13 = ps.World().logPose(13);
        const Vec3 ray13 = rayTo(hp13.position);
        float t13 = 0.0f;
        const bool hull13Hit = ps.World().raycastLog(13, eye, ray13, t13);
        const uint32_t notSpare = ps.SpareAtRay(eye, ray13);
        const uint32_t emptyMiss = ps.SpareAtRay(eye, Vec3{ 0.0f, 1.0f, 0.0f });
        check(hull13Hit && notSpare == 0 && emptyMiss == 0, "v02_point_select_ignores_hearth_logs_ash_and_empty_space", "hull13Hit=" + std::to_string((int)hull13Hit) + " spareAtHearth=" + std::to_string(notSpare) + " empty=" + std::to_string(emptyMiss));

        // ---- (b) R before ignition: only the rack is re-stacked; placed wood stays ----
        {
            GameSession g; g.SetSeed(7.0f); g.SettleAll(800);
            const uint32_t gid = ScriptedThrowToRest(g, kThrows[0]);
            const LogPose before = g.World().logPose(gid);
            const uint64_t stepBefore = g.World().stepIndex();
            const RefillReport rr = g.RefillRack();
            const LogPose after = g.World().logPose(gid);
            std::snprintf(buf, sizeof(buf), "id=%u rackSpares=%d reseated=%d recycled=%d keptBurning=%d keptHearth=%d keptHeld=%d ashLeft=%d step=%llu->%llu bt=%.3f phase=%ls placed=%d",
                          gid, rr.rackSpares, rr.reseated, rr.recycled, rr.keptBurning, rr.keptHearth, rr.keptHeld, rr.ashLeft,
                          (unsigned long long)stepBefore, (unsigned long long)g.World().stepIndex(), g.BurnTime(), PhaseNameW(g.GetPhase()), g.PlacedCount());
            check(gid != 0 && rr.rackSpares == 11 && rr.reseated == 11 && rr.recycled == 0 && rr.keptHearth == 1 && rr.keptBurning == 0 &&
                  g.GetPhase() == Phase::Gathering && g.PlacedCount() == 1 && g.World().stepIndex() == stepBefore && g.BurnTime() == 0.0 && samePose(before, after),
                  "v02_R_in_gathering_keeps_the_placed_log_and_restacks_only_the_rack", buf);
            g.SettleAll(800);
            check(g.RackRemainingCount() == 11 && g.PlacedCount() == 1 && g.AsleepCount() == 15 && g.GetPhase() == Phase::Gathering && g.RackSpareIds().size() == 11,
                  "v02_refilled_rack_settles_and_the_hearth_log_stays_placed", "rack=" + std::to_string(g.RackRemainingCount()) + " placed=" + std::to_string(g.PlacedCount()) + " asleep=" + std::to_string(g.AsleepCount()));
        }

        // ---- (c) R while Burning with NO spent logs: nothing about the fire changes; rack stays 9 ----
        {
            GameSession b; b.SetSeed(7.0f); b.SettleAll(800);
            bool ign = PlayToIgnite(b);
            StepBurningTo(b, 300.0);
            const std::vector<SimBody> th0 = b.Thermal();
            const std::vector<LogPose> po0 = b.World().allPoses();
            const double bt0 = b.BurnTime();
            const uint64_t step0 = b.World().stepIndex();
            const RefillReport rr = b.RefillRack();
            bool sameT = true, sameP = true, sameMembers = true;
            for (int id = 1; id <= 15; ++id) {
                sameT = sameT && sameThermal(th0[(size_t)(id - 1)], b.Thermal()[(size_t)(id - 1)]);
                // racks 1..9 are deliberately re-seated to their canonical pose; the six firebox
                // logs (10..15) must keep their exact pose (10..12 burning, 13..15 cold hearth logs)
                if (id >= 10) sameP = sameP && samePose(po0[(size_t)(id - 1)], b.World().logPose((uint32_t)id));
                sameMembers = sameMembers && b.IsBurningMember((uint32_t)id) == (id == 10 || id == 11 || id == 12 || id == 13 || id == 14 || id == 15);
            }
            std::snprintf(buf, sizeof(buf), "rackSpares=%d reseated=%d recycled=%d keptBurning=%d keptHearth=%d | phase=%ls bt=%.6f step=%llu->%llu sameThermal=%d samePose=%d sameMembers=%d",
                          rr.rackSpares, rr.reseated, rr.recycled, rr.keptBurning, rr.keptHearth, PhaseNameW(b.GetPhase()), b.BurnTime(),
                          (unsigned long long)step0, (unsigned long long)b.World().stepIndex(), (int)sameT, (int)sameP, (int)sameMembers);
            check(ign && b.GetPhase() == Phase::Burning && b.BurningCount() == 6 && rr.rackSpares == 9 && rr.reseated == 9 && rr.recycled == 0 &&
                  rr.keptBurning == 3 && b.BurnTime() == bt0 && b.World().stepIndex() == step0 && sameT && sameP && sameMembers,
                  "v02_R_while_burning_keeps_all_six_members_clocks_and_poses", buf);
            // the fire keeps evolving normally after R
            const double btBeforeStep = b.BurnTime();
            const SimBody k0 = b.Thermal()[10];
            for (int i = 0; i < 120; ++i) b.StepFixed();
            const SimBody k1 = b.Thermal()[10];
            check(b.GetPhase() == Phase::Burning && b.BurningCount() == 6 && b.BurnTime() > btBeforeStep + 1.99 && k1.burnClock > k0.burnClock && k1.heat > 0.8 && !b.Flames().empty() && !b.FireRoots().empty(),
                  "v02_burning_continues_after_R_without_reset", "bt " + f6(btBeforeStep) + " -> " + f6(b.BurnTime()) + " clock id11 " + f6(k0.burnClock) + " -> " + f6(k1.burnClock));
        }

        // ---- (d) BurnedOut + R: spent rack logs are recycled into 12 fresh spares; embers/clocks stay ----
        {
            GameSession b; b.SetSeed(7.0f); b.SettleAll(800);
            float mass0[16] = {};
            for (int id = 1; id <= 15; ++id) mass0[id] = b.World().logPose((uint32_t)id).mass;
            const bool ign = PlayToIgnite(b);
            const double btOut = StepToBurnedOut(b);
            const std::vector<SimBody> thOut = b.Thermal();
            const uint64_t stepOut = b.World().stepIndex();
            float emberRemaining = 0.0f;
            for (int id = 13; id <= 15; ++id) emberRemaining = std::max(emberRemaining, (float)thOut[(size_t)(id - 1)].emberHeat);
            const RefillReport rr = b.RefillRack();
            bool ashIntact = true;
            for (int id = 13; id <= 15; ++id) ashIntact = ashIntact && sameThermal(thOut[(size_t)(id - 1)], b.Thermal()[(size_t)(id - 1)]) && b.IsConsumed((uint32_t)id);
            bool revivedFresh = true;
            for (int id = 10; id <= 12; ++id) {
                const SimBody& tb = b.Thermal()[(size_t)(id - 1)];
                const LogPose p = b.World().logPose((uint32_t)id);
                revivedFresh = revivedFresh && !tb.consumed && tb.burnClock == 0.0 && tb.burn == 0.0 && tb.bornAt < 0.0 && tb.emberHeat == 0.0 &&
                               !b.IsBurningMember((uint32_t)id) && b.IsRackSpare((uint32_t)id) && b.World().logBurnStage((uint32_t)id) == 0 &&
                               p.axialScale == 1.0f && p.radialScale == 1.0f && p.burnDeform == 0.0f && p.inWorld && !p.held && p.position.x > 0.7f &&
                               std::fabs(p.mass - mass0[id]) < 1.0e-6f && !b.World().logIsFused((uint32_t)id) && b.World().logShapeRevision((uint32_t)id) > 0;
            }
            std::snprintf(buf, sizeof(buf), "rackSpares=%d reseated=%d recycled=%d keptBurning=%d keptHearth=%d ashLeft=%d | phase=%ls bt=%.6f (out=%.6f) embers=%.6f (remaining-3 %.6f) consumed=%d step=%llu->%llu ashIntact=%d revivedFresh=%d",
                          rr.rackSpares, rr.reseated, rr.recycled, rr.keptBurning, rr.keptHearth, rr.ashLeft, PhaseNameW(b.GetPhase()), b.BurnTime(), btOut,
                          b.EmberHeat(), emberRemaining, b.ConsumedCount(), (unsigned long long)stepOut, (unsigned long long)b.World().stepIndex(), (int)ashIntact, (int)revivedFresh);
            check(ign && b.GetPhase() == Phase::BurnedOut && btOut > 600.0 && rr.rackSpares == 12 && rr.recycled == 3 && rr.reseated == 9 && rr.ashLeft == 0 &&
                  b.GetPhase() == Phase::BurnedOut && b.BurnTime() == btOut && b.World().stepIndex() == stepOut &&
                  b.EmberHeat() == emberRemaining && b.EmberHeat() > 0.8f && b.ConsumedCount() == 3 && ashIntact && revivedFresh && b.World().fusedLogCount() <= 3,
                  "v02_R_after_burnout_revives_spent_rack_logs_into_pristine_spares_and_keeps_embers", buf);
            const bool settled = b.SettleAll(1000);
            check(settled && b.AsleepCount() == 15 && b.RackRemainingCount() == 12 && b.GetPhase() == Phase::BurnedOut && b.ConsumedCount() == 3,
                  "v02_recycled_rack_pile_settles_asleep_and_stays_out_of_the_ash_bed", "settled=" + std::to_string((int)settled) + " asleep=" + std::to_string(b.AsleepCount()) + " rack=" + std::to_string(b.RackRemainingCount()) + " phase=" + std::to_string((int)b.GetPhase()));
            // The untouched warm embers still rekindle a freshly recycled spare.
            const bool rp = b.TryPickDefault();
            const uint32_t rid = b.HoldId();
            b.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
            b.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
            const bool rrel = b.Release(true);
            for (int i = 0; i < 240 && b.GetPhase() != Phase::Burning; ++i) b.StepFixed();
            check(rp && rrel && b.GetPhase() == Phase::Burning && b.IsBurningMember(rid) && b.ConsumedCount() == 3 && b.RackRemainingCount() == 11,
                  "v02_recycled_spare_can_be_thrown_back_and_rekindles_the_preserved_ember_bed", "rid=" + std::to_string(rid) + " phase=" + std::to_string((int)b.GetPhase()) + " burning=" + std::to_string(b.BurningCount()) + " consumed=" + std::to_string(b.ConsumedCount()));
        }

        // ---- (e) Burning, part of the original batch already ash, refuel log still alive:
        //          R tops up the rack while the live fire keeps burning ----
        {
            GameSession rf; rf.SetSeed(7.0f); rf.SettleAll(800);
            const bool ign = PlayToIgnite(rf);
            StepBurningTo(rf, 540.0);
            const bool rp = rf.TryPickDefault();
            const uint32_t rid = rf.HoldId();
            rf.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
            rf.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
            const bool rrel = rf.Release(true);
            const double bt606 = StepBurningTo(rf, 606.0);
            const SimBody fresh0 = rf.Thermal()[rid - 1];
            const std::vector<SimBody> thBefore = rf.Thermal();
            const double btBefore = rf.BurnTime();
            // Mass-sized timing: at 606 s four originals are already ash
            // (kindling 10, lighter ash 12, oak 11, ash 13); both half-split
            // logs (14, 15) still burn, and the refuelling piece rid is the
            // third live member.
            const bool pre = rp && rrel && rf.GetPhase() == Phase::Burning && rf.BurningCount() == 3 && rf.IsBurningMember(rid) && !fresh0.consumed &&
                             rf.ConsumedCount() == 4 && std::fabs(fresh0.burnDuration - expectedDur[rid]) < 1.0e-9;
            const RefillReport rr = rf.RefillRack();
            bool freshSame = sameThermal(fresh0, rf.Thermal()[rid - 1]);
            bool oldAshIntact = true;
            // id 13 is already terminal ash (kept as ash, thermal bit-equal);
            // ids 14 and 15 are still live burning members (thermal bit-equal,
            // pose and clocks untouched).  The three recycled rack-origin
            // ashes (10/11/12) no longer count as consumed.
            for (int id = 13; id <= 15; ++id) oldAshIntact = oldAshIntact && sameThermal(thBefore[(size_t)(id - 1)], rf.Thermal()[(size_t)(id - 1)]);
            oldAshIntact = oldAshIntact && rf.IsConsumed(13) && !rf.IsConsumed(14) && !rf.IsConsumed(15) && rf.IsBurningMember(14) && rf.IsBurningMember(15);
            std::snprintf(buf, sizeof(buf), "rid=%u rackSpares=%d reseated=%d recycled=%d keptBurning=%d ashLeft=%d | phase=%ls bt=%.6f (at606=%.6f) burning=%d consumed=%d freshSame=%d oldAshIntact=%d",
                          rid, rr.rackSpares, rr.reseated, rr.recycled, rr.keptBurning, rr.ashLeft, PhaseNameW(rf.GetPhase()), rf.BurnTime(), bt606, rf.BurningCount(), rf.ConsumedCount(), (int)freshSame, (int)oldAshIntact);
            check(pre && bt606 > 600.0 && rf.GetPhase() == Phase::Burning && rr.rackSpares == 11 && rr.recycled == 3 && rr.reseated == 8 && rr.keptBurning == 1 && rr.ashLeft == 0 &&
                  rf.BurnTime() == btBefore && rf.BurningCount() == 3 && rf.IsBurningMember(rid) && freshSame && oldAshIntact && rf.ConsumedCount() == 1,
                  "v02_R_mid_burning_tops_up_rack_from_spent_logs_and_keeps_the_live_log_intact", buf);
            for (int i = 0; i < 120; ++i) rf.StepFixed();
            const SimBody fresh1 = rf.Thermal()[rid - 1];
            check(rf.GetPhase() == Phase::Burning && rf.BurningCount() == 3 && fresh1.heat > 0.8 && fresh1.burnClock > fresh0.burnClock + 1.9 && !rf.Flames().empty() && !rf.FireRoots().empty(),
                  "v02_live_log_continues_burning_after_rack_topup", "clock " + f6(fresh0.burnClock) + " -> " + f6(fresh1.burnClock) + " heat=" + f6(fresh1.heat) + " roots=" + std::to_string(rf.FireRoots().size()));
            const double end = StepToBurnedOut(rf);
            // The refuelling log's own mass-sized horizon (bornAt + its
            // burnDuration) is now the latest deadline; the two half-split
            // originals end earlier, each at its own bornAt + duration.
            const double expectEnd = fresh1.bornAt + fresh1.burnDuration;
            check(rf.GetPhase() == Phase::BurnedOut && end >= expectEnd - 1.0e-6 && end - expectEnd <= 2.0 && rf.ConsumedCount() == 4 && rf.BurningCount() == 0 &&
                  std::fabs(fresh1.burnDuration - expectedDur[rid]) < 1.0e-9 && std::fabs(expectEnd - rf.FuelEndTime()) < 1.0e-6,
                  "v02_topup_does_not_alter_the_live_log_horizon", "end=" + f6(end) + " expected=" + f6(expectEnd) + " consumed=" + std::to_string(rf.ConsumedCount()));
            const RefillReport rr2 = rf.RefillRack();
            check(rr2.rackSpares == 12 && rr2.recycled == 1 && rf.ConsumedCount() == 3, "v02_second_refill_recycles_the_last_rack_origin_ash_too", "spares=" + std::to_string(rr2.rackSpares) + " recycled=" + std::to_string(rr2.recycled) + " consumed=" + std::to_string(rf.ConsumedCount()));
        }

        // ---- (f) indefinite play: 5 full batches in a row through the real
        //          refill -> throw -> ignite/rekindle -> burn out cycle on ONE world.
        {
            GameSession cyc; cyc.SetSeed(7.0f); cyc.SettleAll(800);
            float mass0[16] = {};
            for (int id = 1; id <= 15; ++id) mass0[id] = cyc.World().logPose((uint32_t)id).mass;
            bool okAll = PlayToIgnite(cyc);
            std::string trace;
            int batches = 0, totalRecycled = 0, totalThrows = 0;
            double lastOut = 0.0;
            for (int batch = 1; batch <= 5 && okAll; ++batch) {
                const double bornFirst = cyc.Thermal()[(size_t)(cyc.BurningCount() > 0 ? 10 : 0)].bornAt;
                (void)bornFirst;
                const double btOut = StepToBurnedOut(cyc, 60 * 4000);
                bool ok = cyc.GetPhase() == Phase::BurnedOut && cyc.BurningCount() == 0 && cyc.ConsumedCount() == 6;
                if (!ok) { trace += " b" + std::to_string(batch) + ":burnout-fail(phase=" + std::to_string((int)cyc.GetPhase()) + ",cons=" + std::to_string(cyc.ConsumedCount()) + ",asleep=" + std::to_string(cyc.AsleepCount()) + ")"; okAll = false; break; }
                lastOut = btOut;
                // R: rack reload only
                const double btR = cyc.BurnTime();
                const RefillReport rr = cyc.RefillRack();
                ok = rr.rackSpares == 12 && rr.recycled == 3 && rr.keptBurning == 0 && rr.ashLeft == 0 && cyc.GetPhase() == Phase::BurnedOut &&
                     cyc.BurnTime() == btR && cyc.ConsumedCount() == 3 && cyc.RackSpareIds().size() == 12;
                if (!ok) { trace += " b" + std::to_string(batch) + ":refill-fail(rack=" + std::to_string(rr.rackSpares) + ",rec=" + std::to_string(rr.recycled) + ")"; okAll = false; break; }
                for (int id = 1; id <= 15; ++id) {
                    const SimBody& tb = cyc.Thermal()[(size_t)(id - 1)];
                    const LogPose p = cyc.World().logPose((uint32_t)id);
                    if (id >= 13) {
                        ok = ok && tb.consumed && cyc.IsConsumed((uint32_t)id) && !cyc.IsBurningMember((uint32_t)id) && !cyc.IsRackSpare((uint32_t)id);
                    } else if (cyc.IsRackSpare((uint32_t)id)) {
                        ok = ok && !tb.consumed && tb.burnClock == 0.0 && tb.bornAt < 0.0 && tb.heat == 0.0 && tb.emberHeat == 0.0 &&
                             cyc.World().logBurnStage((uint32_t)id) == 0 && p.axialScale == 1.0f && p.radialScale == 1.0f && p.inWorld && !p.held &&
                             std::fabs(p.mass - mass0[id]) < 1.0e-6f && !cyc.World().logIsFused((uint32_t)id);
                    }
                }
                totalRecycled += rr.recycled;
                if (!ok) { trace += " b" + std::to_string(batch) + ":fresh-state-fail"; okAll = false; break; }
                // let the reloaded pile settle, then take three spares by the default top-first pick
                if (!cyc.SettleAll(1200)) { trace += " b" + std::to_string(batch) + ":settle-fail"; okAll = false; break; }
                if (cyc.RackRemainingCount() != 12 || cyc.AsleepCount() != 15) { trace += " b" + std::to_string(batch) + ":settle-state(rack=" + std::to_string(cyc.RackRemainingCount()) + ",asleep=" + std::to_string(cyc.AsleepCount()) + ")"; okAll = false; break; }
                for (int k = 0; k < 3 && okAll; ++k) {
                    if (!cyc.TryPickDefault()) { trace += " b" + std::to_string(batch) + ":pick-fail"; okAll = false; break; }
                    const uint32_t id = cyc.HoldId();
                    cyc.SetAimOrientationDeg(kRefuelThrow.yawDeg, kRefuelThrow.pitchDeg);
                    cyc.SetAimFromPlane(kRefuelThrow.aimX, kRefuelThrow.aimZ);
                    if (!cyc.Release(true)) { trace += " b" + std::to_string(batch) + ":release-fail"; okAll = false; break; }
                    int st = 0;
                    for (; st < 1800; ++st) { cyc.StepFixed(); if (cyc.World().logPose(id).sleeping) break; }
                    ++totalThrows;
                    if (st >= 1800 || !GameSession::InHearth(cyc.World().logPose(id).position)) { trace += " b" + std::to_string(batch) + ":throw" + std::to_string(k) + "-not-in-hearth(id=" + std::to_string(id) + ",pose=" + f6(cyc.World().logPose(id).position.x) + "/" + f6(cyc.World().logPose(id).position.y) + "/" + f6(cyc.World().logPose(id).position.z) + ")"; okAll = false; break; }
                }
                if (!okAll) break;
                for (int i = 0; i < 900 && cyc.GetPhase() == Phase::Gathering; ++i) cyc.StepFixed();
                if (cyc.GetPhase() == Phase::ReadyToIgnite && !cyc.TryIgnite()) { trace += " b" + std::to_string(batch) + ":ignite-fail"; okAll = false; break; }
                if (cyc.GetPhase() != Phase::Burning || cyc.BurningCount() != 3) {
                    trace += " b" + std::to_string(batch) + ":restart-fail(phase=" + std::to_string((int)cyc.GetPhase()) + ",burning=" + std::to_string(cyc.BurningCount()) + ")"; okAll = false; break;
                }
                if (cyc.ConsumedCount() != 3 || !cyc.IsConsumed(13) || !cyc.IsConsumed(14) || !cyc.IsConsumed(15) ||
                    cyc.IsBurningMember(13) || cyc.IsBurningMember(14) || cyc.IsBurningMember(15)) {
                    trace += " b" + std::to_string(batch) + ":ash-resurrected(consumed=" + std::to_string(cyc.ConsumedCount()) + ")"; okAll = false; break;
                }
                ++batches;
                trace += " b" + std::to_string(batch) + ":out=" + f6(btOut) + ",recycled=" + std::to_string(rr.recycled) + ",burning=" + std::to_string(cyc.BurningCount());
            }
            check(okAll && batches == 5 && totalRecycled == 15 && totalThrows == 15 && cyc.GetPhase() == Phase::Burning,
                  "v02_five_consecutive_batches_on_one_world_through_R_refill_and_burnout", "batches=" + std::to_string(batches) + " recycled=" + std::to_string(totalRecycled) + " throws=" + std::to_string(totalThrows) + " lastOut=" + f6(lastOut) + " |" + trace);
            // and the 6th batch can still burn out cleanly after another R
            const double btFinal = StepToBurnedOut(cyc, 60 * 4000);
            const RefillReport rr6 = cyc.RefillRack();
            check(cyc.GetPhase() == Phase::BurnedOut && cyc.BurningCount() == 0 && cyc.ConsumedCount() == 3 && rr6.rackSpares == 12 && rr6.recycled == 3 && cyc.RackSpareIds().size() == 12,
                  "v02_sixth_batch_also_completes_and_reloads_rack_to_12", "bt=" + f6(btFinal) + " consumed=" + std::to_string(cyc.ConsumedCount()) + " rack=" + std::to_string(rr6.rackSpares) + " recycled=" + std::to_string(rr6.recycled));
            g_json << "\"v02Play\":{\"batches\":" << batches << ",\"recycled\":" << totalRecycled << ",\"throws\":" << totalThrows << ",\"lastBurnOut\":" << f6(lastOut) << "},\n";
        }
    }
    g_json << "\"checks\":[";
    for (size_t i = 0; i < g_checks.size(); ++i) g_json << (i ? "," : "") << g_checks[i];
    g_json << "],\"pass\":" << g_pass << ",\"fail\":" << g_fail << "}\n";
    std::printf("\nRESULT pass=%d fail=%d\n", g_pass, g_fail);
    if (!outPath.empty()) { std::ofstream f(outPath, std::ios::binary); f << g_json.str(); }
    return g_fail == 0 ? 0 : 1;
}

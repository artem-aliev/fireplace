// Firelight gameplay single-exe game host (D3D11 + JoltPhysics 5.3.0).
//
//   Win32 input (posted WM_* messages work)
//     -> finalgame::GameSession -> firelight::world::World (JoltPhysics)
//       15 real 3D rigid-body logs: 12 in the right-hand rack + 3 in the hearth
//     -> D3D11 instanced log.obj PBR from the quaternion poses + rack boards
//        + linear-HDR env / fire (legacy final-v13 anchored to the hearth logs)
//     -> CPU readback -> GDI+ HUD over the D3D frame
//     -> BitBlt to the window / F12 PNG / deterministic --capture PNG.
//
// No Python, no swap chain, no external DLLs beyond Windows system libraries.

#include "final_hud.h"
#include "backend_probe.h"
#include "embedded_assets.h"
#include "i18n.h"
#include "splash_screen.h"
#include "startup_progress.h"

#include <windowsx.h>
#include <shellapi.h>
#include <objbase.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cwchar>
#include <cfloat>
#include <xmmintrin.h>
#include <fstream>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
using finalgame::GameSession;
using finalgame::Hud;
using finalgame::Phase;
using finalgame::RefillReport;
using Microsoft::WRL::ComPtr;
namespace i18n = firelight::i18n;

std::ofstream g_logFile;
std::mutex g_logMutex;
double g_entrySeconds = 0.0;

void LogA(const std::string& s) {
    std::lock_guard<std::mutex> lock(g_logMutex);
    if (g_logFile) { g_logFile << s << "\n"; g_logFile.flush(); }
    OutputDebugStringA((s + "\n").c_str());
}

void LogF(const char* fmt, ...) {
    char buf[4096];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    LogA(buf);
}

// [portable] --diagnose echoes the same lines to stdout when a console /
// pipe is available (the exe is a GUI-subsystem binary, so stdout may be absent).
void EchoDiagnostics(const std::string& s) {
    static HANDLE h = []() -> HANDLE {
        HANDLE x = GetStdHandle(STD_OUTPUT_HANDLE);
        if (x != nullptr && x != INVALID_HANDLE_VALUE) return x;
        if (AttachConsole(ATTACH_PARENT_PROCESS)) return GetStdHandle(STD_OUTPUT_HANDLE);
        return nullptr;
    }();
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD wrote = 0;
    WriteFile(h, s.data(), (DWORD)s.size(), &wrote, nullptr);
}

double NowSeconds() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)freq.QuadPart;
}

double EntryMs() { return (NowSeconds() - g_entrySeconds) * 1000.0; }

// [final] D3D11 / shader compilation on this driver leaves MXCSR = 0x1FA0
// (DAZ, denormals-are-zero) instead of the CRT default 0x1F80.  Jolt's fixed
// step is only bit-reproducible against the native selftest when the FP
// environment is the default one, so every physics/gameplay entry restores it.
inline void PhysicsFpEnv() { _mm_setcsr(0x1F80u); }

std::string Narrow(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

std::wstring WidenUtf8(const std::string& s) {
    if (s.empty()) return {};
    UINT cp = CP_UTF8;
    int n = MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) { cp = CP_ACP; n = MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), nullptr, 0); }
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(cp, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

// [i18n] Resolve and log the ONE language used for every user-facing string in
// this process (see src/i18n.h for the precedence: --lang ru|en, then
// FIRELIGHT_LANG=ru|en, then the Windows user UI language; --lang auto follows
// the env override, then Windows).  Called once on the UI thread, right after
// the command line was parsed and the log file is open, before the splash,
// any worker thread, the renderer or the HUD is created.
void SelectAndLogLanguage(const std::wstring& request) {
    std::wstring envStorage;
    const DWORD envLen = GetEnvironmentVariableW(L"FIRELIGHT_LANG", nullptr, 0);
    if (envLen > 0) {
        envStorage.resize((size_t)envLen);
        const DWORD got = GetEnvironmentVariableW(L"FIRELIGHT_LANG", envStorage.data(), envLen);
        if (got == 0 || got >= envLen) envStorage.clear();
        else envStorage.resize((size_t)got);
    }
    const i18n::WindowsLanguageInfo win = i18n::DetectWindowsLanguage();
    const i18n::Selection sel = i18n::SelectLanguage(request.c_str(), envStorage.empty() ? nullptr : envStorage.c_str(), win);
    i18n::SetCurrent(sel.language);
    LogA(Narrow(i18n::FormatSelectionLog(sel, win)));
    if (sel.envInvalid) {
        LogF("lang: ignored unsupported FIRELIGHT_LANG=\"%s\" (expected auto|ru|en)", Narrow(envStorage).c_str());
    }
}

// [shell] COM + GDI+ are needed by the splash, the HUD and WIC.  For an
// interactive launch they now start BEFORE the embedded-asset extraction so
// the splash can appear before any expensive preparation.  Headless
// --diagnose/--help/--jitter-audit paths do not construct this runtime.
struct GraphicsRuntime {
    bool comReady = false;
    bool gdipReady = false;
    ULONG_PTR gdipToken = 0;

    bool Init() {
        const HRESULT coHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (FAILED(coHr) && coHr != RPC_E_CHANGED_MODE) {
            LogF("CoInitializeEx failed 0x%08X", (unsigned)coHr);
            return false;
        }
        comReady = (coHr == S_OK || coHr == S_FALSE);
        Gdiplus::GdiplusStartupInput input{};
        if (Gdiplus::GdiplusStartup(&gdipToken, &input, nullptr) != Gdiplus::Ok) {
            LogF("GdiplusStartup failed");
            if (comReady) CoUninitialize();
            comReady = false;
            return false;
        }
        gdipReady = true;
        return true;
    }

    ~GraphicsRuntime() {
        if (gdipReady) Gdiplus::GdiplusShutdown(gdipToken);
        if (comReady) CoUninitialize();
    }
};

// Logs every milestone with a monotonic process-entry timestamp and forwards
// the visual state to the splash.  OnProgress is called from the shader
// compiler worker during HLSL compilation; LogF is mutex-protected and
// SplashScreen::OnProgress marshals itself onto the UI thread.
struct SplashProgressSink final : firelight::startup::ProgressSink {
    SplashScreen* splash = nullptr;
    void OnProgress(float fraction, const wchar_t* status, const wchar_t* detail) override {
        const std::wstring s = status ? status : L"";
        const std::wstring d = detail ? detail : L"";
        LogF("splash: progress %5.1f%% t=%.1fms status=\"%s\" detail=\"%s\"",
             (double)fraction * 100.0, EntryMs(), Narrow(s).c_str(), Narrow(d).c_str());
        if (splash) splash->OnProgress(fraction, s.c_str(), d.c_str());
    }
};

void ShowStartupError(SplashScreen* splash, const std::wstring& message) {
    LogF("splash: startup error: %s", Narrow(message).c_str());
    if (splash && splash->IsOpen()) {
        splash->SetError(i18n::T(i18n::StrId::SplashErrorDefaultTitle), i18n::T(i18n::StrId::SplashErrorSplashDetail));
        LogF("splash: error dialog shown t=%.1fms", EntryMs());
        MessageBoxW(splash->hwnd(), message.c_str(), i18n::T(i18n::StrId::ErrorDialogTitleWithSplash),
                    MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        LogF("splash: error dialog dismissed t=%.1fms", EntryMs());
    } else {
        MessageBoxW(nullptr, message.c_str(), i18n::T(i18n::StrId::ErrorDialogTitle), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
    }
}

const wchar_t* PhaseName(Phase phase) { return finalgame::PhaseNameW(phase); }

struct Paths {
    fs::path projectDir;
    fs::path obj, shader, charTex, ashTex;
    fs::path splitwoodDir;   // [splitwood] assets/splitwood/models
};

// [portable] Asset paths are now derived ONLY from the embedded asset root
// (the verified cache directory, or FIRELIGHT_ASSET_DIR when explicitly set).
// There is no probing next to the executable and no cwd-dependent lookup.
Paths ResolvePaths(const std::wstring& assetRoot) {
    Paths p;
    const fs::path root(assetRoot);
    p.projectDir = root;
    p.obj = root / L"assets" / L"log_model" / L"log.obj";
    p.shader = root / L"src" / L"firelight_render.hlsl";
    p.splitwoodDir = root / L"assets" / L"splitwood" / L"models";
    p.charTex = root / L"assets" / L"log_model" / L"textures" / L"charred_wood" / L"japanese_wooden_wall_diff_2k.jpg";
    p.ashTex = root / L"assets" / L"log_model" / L"textures" / L"ash_burned_ground" / L"burned_ground_01_diff_2k.jpg";
    return p;
}

struct Options {
    int width = 0, height = 0;
    // [shell] Interactive default: borderless fullscreen on the primary
    // monitor. --windowed [WxH], --fullscreen and explicit --width/--height
    // select the windowed test/desktop mode.  --width/--height still mean the
    // output size for --capture (where there is no window).
    bool fullscreen = true;
    bool splash = true;
    fs::path f12Path;
    fs::path capturePath;
    std::string captureState = "ready";   // empty | held | flight | ready | burning | burned | refuel | rekindle
    double burnTime = 2.5;
    bool burnTimeSet = false;             // [burn] --burn-time was given explicitly
    double refuelTime = 540.0;            // [burn] --refuel-at (combustion-clock seconds)
    // [throw] --state held/flight defaults now match scripted throw 1:
    // sideways hold over the firebox, gentle zero-spin drop (was 0.50,0.22,14,-6).
    float aimX = 0.10f, aimZ = 0.05f, aimYaw = 96.0f, aimPitch = -8.0f;
    int flightSteps = 5;
    float seed = 7.0f;
    float exposure = 1.0f;
    float ember = 1.0f;
    float relief = 1.0f;
    fs::path logPath;
    bool help = false;
    bool uncapped = false;   // [perf] live only: Present(0[, ALLOW_TEARING]) instead of vsync
    // [hi-res adaptive rendering] --render-scale fixed:F | dynamic[:MIN[:MAX]] | native.
    bool renderScaleSet = false;
    bool renderScaleDynamic = false;
    float renderScale = 1.0f;
    float renderScaleMin = 0.25f;
    float renderScaleMax = 1.0f;
    float renderSharpen = 0.30f;   // light unsharp strength when upscaling (0 = bilinear)
    bool diagnose = false;   // [portable] report assets/backends to --log/stdout and exit (no D3D init)
    bool forceWarp = false;  // [portable] --software-render: use the D3D11 WARP software rasterizer
    fs::path jitterAuditPath; // [jitter audit] --jitter-audit <csv>: deterministic per-step sleep/motion audit (no D3D)
    std::wstring langRequest = L"auto";   // [i18n] --lang auto|ru|en (default auto: Windows UI language, env override)
};

bool ParseIntW(const wchar_t* t, int& out) {
    if (!t || !*t) return false;
    wchar_t* end = nullptr;
    long v = std::wcstol(t, &end, 10);
    if (!end || *end != L'\0') return false;
    out = (int)v; return true;
}
bool ParseSizeW(const wchar_t* t, int& w, int& h) {
    if (!t || !*t) return false;
    const wchar_t* x = t;
    while (*x && *x != L'x' && *x != L'X') ++x;
    if (*x != L'x' && *x != L'X') return false;
    std::wstring first(t, (size_t)(x - t));
    if (first.empty() || !x[1]) return false;
    int a = 0, b = 0;
    if (!ParseIntW(first.c_str(), a) || !ParseIntW(x + 1, b)) return false;
    if (a < 320 || a > 3840 || b < 240 || b > 2160) return false;
    w = a; h = b; return true;
}
bool ParseFloatW(const wchar_t* t, float& out) {
    if (!t || !*t) return false;
    wchar_t* end = nullptr;
    double v = std::wcstod(t, &end);
    if (!end || *end != L'\0' || !std::isfinite(v)) return false;
    out = (float)v; return true;
}

// [hi-res adaptive rendering] Interactive high-resolution surfaces may render
// the 3D scene into a smaller internal target that is upscaled to native
// output (HUD stays native, deterministic captures stay native).  Only
// surfaces at or above 2560x1440 pixels take part in the automatic policy;
// 1440x810 and smaller stay full native.  The controller budgets GPU frame
// time under a 60 Hz vblank (16.67 ms): it lowers the scale when a 0.5 s GPU
// average exceeds the down threshold, and raises it only after several
// consecutive 0.5 s evaluations with clear headroom, a 60 fps observation and
// a lockout period (hysteresis).  See EvaluateAdaptive() in TickLive.
constexpr double kHiResAutoMinPixels = 2560.0 * 1440.0;
// The safety floor is 0.25: the ignition/peak-fire spike measured 16-18 ms
// GPU at a 0.30 floor on the RTX 3060, so 0.25 is needed to keep those
// transient 1 s chunks under the 16.67 ms vblank.  In steady Burning the
// controller climbs back toward ~0.30 (see EvaluateAdaptive).
constexpr float kHiResDefaultFloor = 0.25f;
constexpr float kHiResDefaultCeil = 1.0f;
constexpr float kHiResTargetGpuMs = 12.5f;
constexpr float kHiResDownGpuMs = 14.0f;
constexpr float kHiResUpGpuMs = 10.0f;
constexpr int kHiResUpEvals = 6;          // 6 x 0.5 s evaluations = 3 s of continuous headroom
constexpr double kHiResUpLockoutSec = 4.0;
constexpr double kHiResEvalPeriodSec = 0.5;
constexpr double kHiResWarmupSec = 3.0;

bool HiResAutoEligible(int w, int h) {
    return w > 0 && h > 0 && (double)w * (double)h >= kHiResAutoMinPixels;
}
float HiResInitialAutoScale(int w, int h) {
    return (double)w * (double)h >= 0.8 * 3840.0 * 2160.0 ? 0.50f : 0.85f;
}

bool ParseOptions(int argc, wchar_t** argv, Options& o, std::wstring& error) {
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        auto need = [&](const wchar_t* name) -> const wchar_t* {
            if (i + 1 >= argc) { error = std::wstring(L"missing value after ") + name; return nullptr; }
            return argv[++i];
        };
        auto num = [&](const wchar_t* name, float& dst) -> bool {
            const wchar_t* v = need(name); if (!v) return false;
            if (!ParseFloatW(v, dst)) { error = std::wstring(L"bad number for ") + name; return false; }
            return true;
        };
        if (a == L"--width") {
            const wchar_t* v = need(L"--width"); if (!v) return false;
            int x = 0; if (!ParseIntW(v, x) || x < 320 || x > 3840) { error = L"--width must be 320..3840"; return false; } o.width = x; o.fullscreen = false;
        } else if (a == L"--height") {
            const wchar_t* v = need(L"--height"); if (!v) return false;
            int x = 0; if (!ParseIntW(v, x) || x < 240 || x > 2160) { error = L"--height must be 240..2160"; return false; } o.height = x; o.fullscreen = false;
        } else if (a == L"--windowed") {
            // --windowed [WxH]  (optional size; otherwise --width/--height or 1440x810)
            o.fullscreen = false;
            if (i + 1 < argc) {
                const std::wstring next = argv[i + 1];
                if (!next.empty() && next.rfind(L"--", 0) != 0) {
                    int sw = 0, sh = 0;
                    if (!ParseSizeW(next.c_str(), sw, sh)) { error = L"--windowed expects WxH, e.g. 1440x810"; return false; }
                    ++i; o.width = sw; o.height = sh;
                }
            }
        } else if (a == L"--fullscreen") {
            o.fullscreen = true;
        } else if (a == L"--no-splash") {
            o.splash = false;
        } else if (a == L"--f12") {
            const wchar_t* v = need(L"--f12"); if (!v) return false; o.f12Path = v;
        } else if (a == L"--capture") {
            const wchar_t* v = need(L"--capture"); if (!v) return false; o.capturePath = v;
        } else if (a == L"--state") {
            const wchar_t* v = need(L"--state"); if (!v) return false;
            std::string s = Narrow(v);
            if (s != "empty" && s != "held" && s != "flight" && s != "ready" && s != "burning" && s != "burned" && s != "refuel" && s != "rekindle" && s != "refuelmulti") {
                error = L"--state must be empty|held|flight|ready|burning|burned|refuel|rekindle|refuelmulti"; return false;
            }
            o.captureState = s;
        } else if (a == L"--burn-time") {
            // [burn] the default burn is 600 s; allow captures anywhere in one full horizon (+ refuel headroom)
            float x = 0; if (!num(L"--burn-time", x) || x < 0.0f || x > 1800.0f) { error = L"--burn-time must be 0..1800"; return false; } o.burnTime = x; o.burnTimeSet = true;
        } else if (a == L"--refuel-at") {
            float x = 0; if (!num(L"--refuel-at", x) || x < 1.0f || x > 1799.0f) { error = L"--refuel-at must be 1..1799"; return false; } o.refuelTime = x;
        } else if (a == L"--aim-x") {
            if (!num(L"--aim-x", o.aimX)) return false;
        } else if (a == L"--aim-z") {
            if (!num(L"--aim-z", o.aimZ)) return false;
        } else if (a == L"--aim-yaw") {
            if (!num(L"--aim-yaw", o.aimYaw)) return false;
        } else if (a == L"--aim-pitch") {
            if (!num(L"--aim-pitch", o.aimPitch)) return false;
        } else if (a == L"--flight-steps") {
            const wchar_t* v = need(L"--flight-steps"); if (!v) return false; int x = 0; if (!ParseIntW(v, x) || x < 0 || x > 600) { error = L"bad --flight-steps"; return false; } o.flightSteps = x;
        } else if (a == L"--seed") {
            if (!num(L"--seed", o.seed)) return false;
        } else if (a == L"--exposure") {
            if (!num(L"--exposure", o.exposure) || o.exposure <= 0.0f || o.exposure > 8.0f) { error = L"bad --exposure"; return false; }
        } else if (a == L"--ember") {
            if (!num(L"--ember", o.ember) || o.ember < 0.0f || o.ember > 4.0f) { error = L"bad --ember"; return false; }
        } else if (a == L"--relief") {
            if (!num(L"--relief", o.relief) || o.relief < 0.0f || o.relief > 2.0f) { error = L"bad --relief"; return false; }
        } else if (a == L"--log") {
            const wchar_t* v = need(L"--log"); if (!v) return false; o.logPath = v;
        } else if (a == L"--jitter-audit") {
            const wchar_t* v = need(L"--jitter-audit"); if (!v) return false; o.jitterAuditPath = v;
        } else if (a == L"--uncapped") {
            o.uncapped = true;
        } else if (a == L"--render-scale") {
            // [hi-res] fixed:F (0.25..1.0) | dynamic[:MIN[:MAX]] | native (also bare F = fixed)
            const wchar_t* v = need(L"--render-scale"); if (!v) return false;
            const std::wstring spec = v;
            if (spec == L"native") {
                o.renderScaleSet = true; o.renderScaleDynamic = false; o.renderScale = 1.0f;
            } else if (spec == L"dynamic" || spec.rfind(L"dynamic:", 0) == 0) {
                std::vector<std::wstring> parts;
                size_t pos = 0;
                while (true) {
                    const size_t next = spec.find(L':', pos);
                    parts.push_back(spec.substr(pos, next == std::wstring::npos ? std::wstring::npos : next - pos));
                    if (next == std::wstring::npos) break;
                    pos = next + 1;
                }
                if (parts.size() > 3) { error = L"--render-scale dynamic[:MIN[:MAX]] takes at most two numbers"; return false; }
                float mn = kHiResDefaultFloor, mx = kHiResDefaultCeil;
                if (parts.size() >= 2 && !ParseFloatW(parts[1].c_str(), mn)) { error = L"bad minimum for --render-scale dynamic"; return false; }
                if (parts.size() >= 3 && !ParseFloatW(parts[2].c_str(), mx)) { error = L"bad maximum for --render-scale dynamic"; return false; }
                if (mn < 0.25f || mx > 1.0f || mn > mx) { error = L"--render-scale dynamic needs 0.25 <= MIN <= MAX <= 1.0"; return false; }
                o.renderScaleSet = true; o.renderScaleDynamic = true; o.renderScaleMin = mn; o.renderScaleMax = mx;
            } else {
                std::wstring numText = spec;
                if (numText.rfind(L"fixed:", 0) == 0) numText = numText.substr(6);
                float f = 1.0f;
                if (!ParseFloatW(numText.c_str(), f) || f < 0.25f || f > 1.0f) {
                    error = L"--render-scale expects fixed:F (0.25..1.0), dynamic[:MIN[:MAX]] or native"; return false;
                }
                o.renderScaleSet = true; o.renderScaleDynamic = false; o.renderScale = f;
            }
        } else if (a == L"--render-sharpen") {
            if (!num(L"--render-sharpen", o.renderSharpen) || o.renderSharpen < 0.0f || o.renderSharpen > 1.0f) {
                error = L"--render-sharpen must be 0..1"; return false;
            }
        } else if (a == L"--software-render") {
            o.forceWarp = true;
        } else if (a == L"--lang") {
            // [i18n] --lang auto (default; env override, then Windows UI language) | ru | en
            const wchar_t* v = need(L"--lang"); if (!v) return false;
            i18n::Lang parsedLang = i18n::Lang::En;
            bool isAuto = true;
            if (!i18n::ParseRequest(v, parsedLang, isAuto)) { error = L"--lang must be auto, ru or en"; return false; }
            o.langRequest = v;
        } else if (a == L"--diagnose") {
            o.diagnose = true;
        } else if (a == L"--help" || a == L"-h" || a == L"/?") {
            o.help = true;
        } else {
            error = std::wstring(L"unknown argument: ") + a; return false;
        }
    }
    return true;
}

// The deterministic throw script shared by --capture and the native selftest.
// yaw/pitch are multiples of the 8-degree arrow-key step.
// [throw] The logs are now HELD SIDEWAYS across the firebox (yaw 96 = 12
// RIGHT presses, tip along +X) and dropped gently, so they fall flat and lie
// across the view.  The old script (yaw 176, aim z 0.16/0.22) held them along
// the viewing axis and relied on a 6.25 rad/s yaw spin to twist them sideways;
// that forced spin was the screen-parallel twirl this stage removes.
struct ScriptThrow { float aimX, aimZ, yawDeg, pitchDeg; };
const ScriptThrow kScriptThrows[3] = {
    { 0.10f, 0.05f, 96.0f, -8.0f },
    { -0.08f, 0.05f, 96.0f, 16.0f },
    { -0.08f, 0.05f, 96.0f, 24.0f },
};

bool ScriptedThrow(GameSession& s, const ScriptThrow& t, int index) {
    if (!s.TryPickDefault()) { LogF("script throw %d: pickup FAILED (no spare rack log)", index); return false; }
    const uint32_t id = s.HoldId();
    s.SetAimOrientationDeg(t.yawDeg, t.pitchDeg);
    s.SetAimFromPlane(t.aimX, t.aimZ);
    if (!s.Release(true)) { LogF("script throw %d: release FAILED: %s", index, s.World().lastError().c_str()); return false; }
    const auto ai = s.LastAction();
    int steps = 0;
    for (; steps < 1200; ++steps) {
        s.StepFixed();
        if (s.World().logPose(id).sleeping) break;
    }
    const auto p = s.World().logPose(id);
    LogF("script throw %d: id=%u aim=(%.3f,%.3f) yaw=%.0f pitch=%.0f v=(%.3f,%.3f,%.3f) w=(%.3f,%.3f,%.3f) -> rest=(%.4f,%.4f,%.4f) steps=%d asleep=%d inHearth=%d placed=%d settled=%d phase=%ls",
         index, id, t.aimX, t.aimZ, t.yawDeg, t.pitchDeg, ai.velocity.x, ai.velocity.y, ai.velocity.z, ai.angularVelocity.x, ai.angularVelocity.y, ai.angularVelocity.z,
         p.position.x, p.position.y, p.position.z, steps, (int)p.sleeping, (int)GameSession::InHearth(p.position), s.PlacedCount(), s.PlacedSettledCount(), PhaseName(s.GetPhase()));
    return p.sleeping && GameSession::InHearth(p.position);
}

bool ScriptReady(GameSession& s) {
    for (int k = 0; k < 3; ++k) if (!ScriptedThrow(s, kScriptThrows[k], k + 1)) return false;
    for (int i = 0; i < 240 && s.GetPhase() != Phase::ReadyToIgnite; ++i) s.StepFixed();
    return s.GetPhase() == Phase::ReadyToIgnite;
}

bool BuildCaptureState(GameSession& s, const Options& o) {
    PhysicsFpEnv();
    const double t0 = NowSeconds();
    const bool settled = s.SettleAll(800);
    LogF("capture: initial settle all=%d steps=%llu time=%.3f asleep=%d placed=%d contacts=%zu", (int)settled, (unsigned long long)s.World().stepIndex(), s.World().timeSeconds(), s.AsleepCount(), s.PlacedCount(), s.World().contacts().size());
    if (!settled) return false;
    const std::string& st = o.captureState;
    if (st == "empty") return true;
    if (st == "held" || st == "flight") {
        if (!s.TryPickDefault()) return false;
        s.SetAimOrientationDeg(o.aimYaw, o.aimPitch);
        s.SetAimFromPlane(o.aimX, o.aimZ);
        const auto ai = s.LastAction();
        const auto hp = s.World().logPose(s.HoldId());
        LogF("capture: pick id=%u jitterYaw=%.5f deg heldPos=(%.4f,%.4f,%.4f) quat=(%.5f,%.5f,%.5f,%.5f)", s.HoldId(), s.World().heldJitterYaw(s.HoldId()) * 57.29578f, hp.position.x, hp.position.y, hp.position.z, hp.orientation.x, hp.orientation.y, hp.orientation.z, hp.orientation.w);
        (void)ai;
        if (st == "held") return true;
        if (!s.Release(true)) return false;
        const auto r = s.LastAction();
        LogF("capture: release id=%u v=(%.4f,%.4f,%.4f) w=(%.4f,%.4f,%.4f)", r.logId, r.velocity.x, r.velocity.y, r.velocity.z, r.angularVelocity.x, r.angularVelocity.y, r.angularVelocity.z);
        for (int i = 0; i < o.flightSteps; ++i) s.StepFixed();
        const auto p = s.World().logPose(r.logId);
        LogF("capture: flight after %d steps pos=(%.4f,%.4f,%.4f) v=(%.3f,%.3f,%.3f) sleeping=%d contacts=%zu", o.flightSteps, p.position.x, p.position.y, p.position.z, p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, (int)p.sleeping, s.World().contacts().size());
        return true;
    }
    if (!ScriptReady(s)) { LogF("capture: could not reach ReadyToIgnite"); return false; }
    if (st == "ready") return true;
    if (!s.TryIgnite()) { LogF("capture: ignite FAILED"); return false; }
    {
        float ax = 0, ay = 0, az = 0; s.FireAnchor(ax, ay, az);
        LogF("capture: ignite phase=%ls burnTime=%.3f flames=%zu anchor=(%.4f,%.4f,%.4f)", PhaseName(s.GetPhase()), s.BurnTime(), s.Flames().size(), ax, ay, az);
    }
    // [burn] combustion-clock helpers for the 600 s burn and its refuel states
    auto logBurnState = [&](const char* what) {
        LogF("capture[%s]: burnClock=%.3f phase=%ls burning=%d consumed=%d embers=%d emberHeat=%.4f fuelEnd=%.2f meanHeat=%.4f meanBurn=%.4f flames=%zu roots=%zu rootEmission=%.4f",
             what, s.BurnTime(), PhaseName(s.GetPhase()), s.BurningCount(), s.ConsumedCount(), s.EmberCount(), s.EmberHeat(), s.FuelEndTime(), s.MeanHeat(), s.MeanBurn(), s.Flames().size(), s.FireRoots().size(), s.FireRootEmissionSum());
    };
    auto advanceBurningTo = [&](double target, int maxSteps) {
        int n = 0;
        while (s.GetPhase() == Phase::Burning && s.BurnTime() < target && n++ < maxSteps) s.StepFixed();
        return n;
    };
    if (st == "burned") {
        int guard = 0;
        while (s.GetPhase() == Phase::Burning && guard++ < 60 * 1800) s.StepFixed();
        logBurnState("burned out");
        if (s.GetPhase() != Phase::BurnedOut) return false;
        // [gameplay] --state burned --burn-time T with T beyond the paused
        // burn clock keeps stepping in BurnedOut for (T - burnClock) seconds of
        // ember cooling (e.g. 780 = 180 s after the last log was consumed, 960 =
        // 360 s).  Capture-only: the session clock/mechanics are untouched.
        if (o.burnTimeSet && o.burnTime > s.BurnTime() + 1.0e-6) {
            const double extra = o.burnTime - s.BurnTime();
            const double tStart = s.World().timeSeconds();
            int g2 = 0;
            while (s.GetPhase() == Phase::BurnedOut && (s.World().timeSeconds() - tStart) < extra - 1.0e-9 && g2++ < 60 * 1800) s.StepFixed();
            logBurnState("burned out + ember cooling");
        }
        return s.GetPhase() == Phase::BurnedOut;
    }
    if (st == "refuel") {
        // [burn] Ten-minute mechanics demo: feed one spare from the rack at
        // --refuel-at (default 540 s) into the already Burning hearth, then stop at
        // --burn-time (default 620 s: past the original 600 s deadline, still Burning).
        advanceBurningTo(o.refuelTime, 60 * 1800);
        logBurnState("before refuel");
        if (s.GetPhase() != Phase::Burning) { LogF("capture: refuel requested but phase=%ls before %.1f s", PhaseName(s.GetPhase()), o.refuelTime); return false; }
        if (!ScriptedThrow(s, kScriptThrows[0], 4)) { LogF("capture: refuel throw 4 did not settle in the hearth"); return false; }
        logBurnState("refuel landed");
        const double target = o.burnTimeSet ? o.burnTime : 620.0;
        advanceBurningTo(target, 60 * 1800);
        logBurnState("refuel");
        (void)t0;
        return s.GetPhase() == Phase::Burning;
    }
    if (st == "rekindle") {
        // [burn] Burn out completely, then add one spare log onto the hot
        // embers from BurnedOut and stop at --burn-time (default: +30 s after the bed
        // returns to Burning).  BurnTime() resumes where it stopped; it is not reset.
        { int guard = 0; while (s.GetPhase() == Phase::Burning && guard++ < 60 * 1800) s.StepFixed(); }
        logBurnState("burned out before rekindle");
        if (s.GetPhase() != Phase::BurnedOut) { LogF("capture: rekindle requested but phase=%ls", PhaseName(s.GetPhase())); return false; }
        if (!ScriptedThrow(s, kScriptThrows[0], 4)) { LogF("capture: rekindle throw 4 did not settle in the hearth"); return false; }
        logBurnState("rekindled");
        const double target = o.burnTimeSet ? o.burnTime : s.BurnTime() + 30.0;
        advanceBurningTo(target, 60 * 1800);
        logBurnState("rekindle");
        (void)t0;
        return s.GetPhase() == Phase::Burning;
    }
    if (st == "refuelmulti") {
        // [burn geometry] Multiple refuels at different combustion-clock times:
        // five fresh spares land on the hearth at 120/220/320/420/520 s while the
        // original batch is burning down; the capture stops at --burn-time.
        // Different aim points spread the refuels across the hearth so each one
        // really lands (and visibly rests) on the evolving pile.
        struct RefuelSlot { double at; ScriptThrow t; };
        const RefuelSlot slots[5] = {
            { 120.0, {  0.10f,  0.03f, 96.0f, -8.0f } },
            { 220.0, { -0.12f,  0.04f, 96.0f,  8.0f } },
            { 320.0, {  0.02f, -0.02f, 96.0f,  0.0f } },
            { 420.0, {  0.22f,  0.04f, 96.0f,  6.0f } },
            { 520.0, { -0.22f,  0.05f, 96.0f, -4.0f } },
        };
        const double target = o.burnTimeSet ? o.burnTime : 620.0;
        for (int k = 0; k < 5; ++k) {
            if (slots[k].at >= target) break;
            advanceBurningTo(slots[k].at, 60 * 1800);
            if (s.GetPhase() != Phase::Burning) { LogF("capture: refuelmulti requested but phase=%ls before %.1f s", PhaseName(s.GetPhase()), slots[k].at); return false; }
            logBurnState("before refuelmulti");
            if (!ScriptedThrow(s, slots[k].t, 4 + k)) { LogF("capture: refuelmulti throw %d did not settle in the hearth", 4 + k); return false; }
            logBurnState("refuelmulti landed");
        }
        advanceBurningTo(target, 60 * 1800);
        logBurnState("refuelmulti");
        return s.GetPhase() == Phase::Burning;
    }
    // burning
    int guard = advanceBurningTo(o.burnTime, 60 * 1800);
    logBurnState("burning");
    (void)t0; (void)guard;
    return s.GetPhase() == Phase::Burning;
}

// [jitter audit] Deterministic burn-jitter audit (no D3D, no window).
// Replays exactly the scripted capture burn (3 throws -> ignite -> Burning until
// the last mass-sized log is consumed) in the SHIPPED exe and writes one CSV row
// per fixed 1/60 s step: stage rebuilds, wake transitions, fuel-log awake/asleep
// counts and the largest per-step translation/rotation of an awake log.  It
// exists as reproducible evidence that the real single exe runs the
// staged/hysteretic collapse: the pile must sleep between stage rebuilds instead
// of being woken every few fixed steps.  [mass-sized burn] the CSV also carries
// rebuildsThisStep / wakesThisStep per timestamp so simultaneous collapse waves
// can be counted directly; the summary/log lines carry the wave counters and
// each log's mass, duration and consumption clock.
int RunJitterAudit(const Options& o) {
    PhysicsFpEnv();
    GameSession s;
    s.SetSeed(o.seed);
    const std::string csvPath = o.jitterAuditPath.string();
    LogF("jitter-audit: seed=%.2f burnScale=%.4f csv=%s", o.seed, s.BurnScale(), csvPath.c_str());
    const bool settled = s.SettleAll(1200);
    const bool ready = ScriptReady(s);
    const bool ignited = ready && s.TryIgnite();
    std::ofstream csv(o.jitterAuditPath, std::ios::out | std::ios::trunc);
    if (!csv) { LogF("jitter-audit: cannot write csv"); return 4; }
    csv << "step,bt,phase,fuelAsleep,fuelAwake,rebuildsThisStep,wakesThisStep,revTotal,asleepNoContacts,maxAwakeStepDposMm,maxAwakeStepDangDeg\n";
    struct Tr { firelight::world::Vec3 pos{}; firelight::world::Quat q{ 0, 0, 0, 1 }; bool asleep = false, usable = false; std::uint64_t rev = 0; };
    Tr tr[16];
    for (int id = 1; id <= 15; ++id) {
        const auto p = s.World().logPose((std::uint32_t)id);
        tr[id].pos = p.position; tr[id].q = p.orientation; tr[id].asleep = p.sleeping; tr[id].usable = p.inWorld && !p.held;
        tr[id].rev = s.World().logShapeRevision((std::uint32_t)id);
    }
    long long step = 0, rebuilds = 0, wakeBursts = 0, stepsAnyAwake = 0;
    long long multiRebuildSteps = 0, multiWakeSteps = 0;
    int maxRebuildsInStep = 0, maxWakesInStep = 0;
    long long asleepNoContacts = 0, awakeAwayFromRebuild = 0, unattributedWakes = 0, sinceRebuild = 1000000;
    double fuelPathMm = 0.0, maxAwakeStepDpos = 0.0, maxAwakeStepDang = 0.0;
    long long lRebuilds[16] = {}, lWakes[16] = {}, lAwake[16] = {}, lAsleep[16] = {};
    double lPath[16] = {}, lMaxD[16] = {}, lMaxA[16] = {}, lConsumedAt[16] = {};
    auto angleDeg = [](const firelight::world::Quat& a, const firelight::world::Quat& b) {
        double d = (double)a.x * b.x + (double)a.y * b.y + (double)a.z * b.z + (double)a.w * b.w;
        if (d < 0.0) d = -d;
        if (d > 1.0) d = 1.0;
        return (float)(2.0 * std::acos(d) * 57.29577951308232);
    };
    // 60*1400: ample guard above the heaviest shipped log's mass-sized horizon
    // (~823.6 s) plus contact-gate lag; the loop normally ends at the last
    // log's actual consumption step.
    while (step < 60 * 1400 && s.GetPhase() == Phase::Burning) {
        s.StepFixed();
        ++step;
        firelight::world::LogPose cur[16];
        int reb = 0;
        std::uint64_t revTotal = 0;
        for (int id = 1; id <= 15; ++id) {
            const std::uint32_t uid = (std::uint32_t)id;
            cur[id] = s.World().logPose(uid);
            const std::uint64_t rev = s.World().logShapeRevision(uid);
            if (rev != tr[id].rev) { reb += (int)(rev - tr[id].rev); lRebuilds[id] += (long long)(rev - tr[id].rev); }
            revTotal += rev;
        }
        sinceRebuild = reb > 0 ? 0 : sinceRebuild + 1;
        int fAwake = 0, fAsleep = 0, wakes = 0, noC = 0;
        double stepMaxD = 0.0, stepMaxA = 0.0;
        for (int id = 1; id <= 15; ++id) {
            const std::uint32_t uid = (std::uint32_t)id;
            const auto& tb = s.Thermal()[(size_t)(id - 1)];
            const bool fuel = tb.bornAt >= 0.0 || tb.consumed;
            if (tb.consumed && lConsumedAt[id] == 0.0) lConsumedAt[id] = s.BurnTime();
            const firelight::world::LogPose& p = cur[id];
            const bool usable = p.inWorld && !p.held;
            if (fuel && usable) {
                double dMm = 0.0; float aDeg = 0.0f;
                if (tr[id].usable) {
                    const double dx = (double)p.position.x - tr[id].pos.x, dy = (double)p.position.y - tr[id].pos.y, dz = (double)p.position.z - tr[id].pos.z;
                    dMm = std::sqrt(dx * dx + dy * dy + dz * dz) * 1000.0;
                    aDeg = angleDeg(p.orientation, tr[id].q);
                }
                if (p.sleeping) {
                    ++fAsleep; ++lAsleep[id];
                    if (s.LogContactSources(uid).empty()) { ++noC; ++asleepNoContacts; }
                } else {
                    ++fAwake; ++lAwake[id];
                    fuelPathMm += dMm; lPath[id] += dMm;
                    maxAwakeStepDpos = std::max(maxAwakeStepDpos, dMm); lMaxD[id] = std::max(lMaxD[id], dMm);
                    maxAwakeStepDang = std::max(maxAwakeStepDang, (double)aDeg); lMaxA[id] = std::max(lMaxA[id], (double)aDeg);
                    stepMaxD = std::max(stepMaxD, dMm); stepMaxA = std::max(stepMaxA, (double)aDeg);
                    if (sinceRebuild > 120) ++awakeAwayFromRebuild;
                }
                if (tr[id].usable && tr[id].asleep && !p.sleeping) {
                    ++wakes; ++wakeBursts; ++lWakes[id];
                    if (sinceRebuild > 120) ++unattributedWakes;
                }
            }
            tr[id].pos = p.position; tr[id].q = p.orientation; tr[id].asleep = p.sleeping; tr[id].usable = usable;
            tr[id].rev = s.World().logShapeRevision(uid);
        }
        if (fAwake > 0) ++stepsAnyAwake;
        rebuilds += reb;
        if (reb > 1) ++multiRebuildSteps;
        if (wakes > 1) ++multiWakeSteps;
        maxRebuildsInStep = std::max(maxRebuildsInStep, reb);
        maxWakesInStep = std::max(maxWakesInStep, wakes);
        csv << step << ',' << s.BurnTime() << ',' << (int)s.GetPhase() << ',' << fAsleep << ',' << fAwake << ',' << reb << ',' << wakes << ','
            << revTotal << ',' << noC << ',' << stepMaxD << ',' << stepMaxA << '\n';
    }
    csv.close();
    long long totals = 0, awakeSum = 0, asleepSum = 0;
    for (int id = 1; id <= 15; ++id) { totals += lAwake[id] + lAsleep[id]; awakeSum += lAwake[id]; asleepSum += lAsleep[id]; }
    const double awakeFrac = totals > 0 ? (double)awakeSum / (double)totals : 1.0;
    const double quiescent = step > 0 ? 1.0 - (double)stepsAnyAwake / (double)step : 0.0;
    LogF("jitter-audit summary: settled=%d ready=%d ignited=%d phase=%ls burnClock=%.3f steps=%lld realSeconds=%.3f rebuilds=%lld wakeBursts=%lld multiRebuildSteps=%lld multiWakeSteps=%lld maxRebuildsInStep=%d maxWakesInStep=%d fuelAwakeSteps=%lld fuelAsleepSteps=%lld awakeFrac=%.6f quiescent=%.6f unattributedWakes=%lld awakeAwayFromRebuild=%lld asleepNoContacts=%lld maxAwakeStepDposMm=%.5f maxAwakeStepDangDeg=%.5f fuelPathMm=%.3f",
         (int)settled, (int)ready, (int)ignited, PhaseName(s.GetPhase()), s.BurnTime(), step, (double)step / 60.0, rebuilds, wakeBursts,
         multiRebuildSteps, multiWakeSteps, maxRebuildsInStep, maxWakesInStep, awakeSum, asleepSum,
         awakeFrac, quiescent, unattributedWakes, awakeAwayFromRebuild, asleepNoContacts, maxAwakeStepDpos, maxAwakeStepDang, fuelPathMm);
    for (int id = 1; id <= 15; ++id) {
        if (lAwake[id] + lAsleep[id] == 0) continue;
        const auto& tb = s.Thermal()[(size_t)(id - 1)];
        LogF("jitter-audit log: id=%d rebuilds=%lld wakeBursts=%lld awakeSteps=%lld asleepSteps=%lld pathMm=%.4f maxAwakeStepDposMm=%.5f maxAwakeStepDangDeg=%.5f burnLevelEnd=%d burnMassKg=%.6f burnDurationSec=%.4f consumedAtSec=%.4f",
             id, lRebuilds[id], lWakes[id], lAwake[id], lAsleep[id], lPath[id], lMaxD[id], lMaxA[id], s.World().logBurnStage((std::uint32_t)id),
             tb.burnMassKg, tb.burnDuration, lConsumedAt[id]);
    }
    return (ignited && s.GetPhase() == Phase::BurnedOut) ? 0 : 3;
}

// One fully composed frame: D3D scene -> GDI+ HUD over it.
bool RenderAndCompose(FinalRenderer& r, const Hud& hud, GameSession& s, const Options& o,
                      std::vector<uint8_t>& out, bool logRawHash = false,
                      double* renderMsOut = nullptr, double* hudMsOut = nullptr, double* postMsOut = nullptr) {
    GameRenderState rs;
    rs.exposure = o.exposure; rs.ember = o.ember; rs.relief = o.relief;
    const double tA = NowSeconds();
    s.BuildRenderState(rs);
    r.render(rs);
    out = r.pixels();
    const double tB = NowSeconds();
    if (renderMsOut) *renderMsOut = (tB - tA) * 1000.0;
    if (logRawHash) {
        uint64_t h = 1469598103934665603ull;
        for (uint8_t byte : out) { h ^= byte; h *= 1099511628211ull; }
        LogF("raw D3D frame before HUD: fnv1a64=%016llX bytes=%zu flameCount=%d bodyCount=%d rackBoxes=%d", (unsigned long long)h, out.size(), rs.flameCount, rs.bodyCount, rs.rackBoxCount);
    }
    const int w = r.width(), h = r.height();
    if (out.size() != (size_t)w * h * 4) return false;
    const double tC = NowSeconds();
    {
        Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppPARGB, out.data());
        Gdiplus::Graphics g(&bmp);
        const float scale = r.logicalScale();
        Gdiplus::Matrix m(scale, 0.0f, 0.0f, scale, r.logicalOffsetX(), r.logicalOffsetY());
        g.SetTransform(&m);
        hud.Draw(g, s, r);
        g.Flush(Gdiplus::FlushIntentionSync);
    }
    const double tD = NowSeconds();
    for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
    const double tE = NowSeconds();
    if (hudMsOut) *hudMsOut = (tD - tC) * 1000.0;
    if (postMsOut) *postMsOut = (tE - tD) * 1000.0;
    return true;
}

void LogSessionState(const GameSession& s, const char* where) {
    float ax = 0, az = 0; s.AimPoint(ax, az);
    float yaw = 0, pitch = 0; s.AimAngles(yaw, pitch);
    LogF("%s: phase=%ls placed=%d settled=%d asleep=%d active=%d held=%u aim=(%.3f,%.3f) yaw=%.1f pitch=%.1f step=%llu time=%.3f bt=%.3f heat=%.3f burn=%.3f flames=%zu contacts=%zu burning=%d consumed=%d emberHeat=%.4f fuelEnd=%.2f",
         where, PhaseName(s.GetPhase()), s.PlacedCount(), s.PlacedSettledCount(), s.AsleepCount(), s.ActiveCount(), s.HoldId(), ax, az, yaw, pitch,
         (unsigned long long)s.World().stepIndex(), s.World().timeSeconds(), s.BurnTime(), s.MeanHeat(), s.MeanBurn(), s.Flames().size(), s.World().contacts().size(),
         s.BurningCount(), s.ConsumedCount(), s.EmberHeat(), s.FuelEndTime());
}

int RunCapture(const Options& o, IWICImagingFactory* wic, const Paths& paths) {
    const int w = o.width > 0 ? o.width : 1600;
    const int h = o.height > 0 ? o.height : 900;
    if (w > 4096 || h > 4096) { LogF("capture: bad size %dx%d", w, h); return 2; }
    std::vector<uint8_t> frame;
    {
        Hud hud;
        if (!hud.Valid()) { LogF("capture: GDI+ HUD fonts unavailable"); return 3; }
        FinalRenderer r;
        FinalRendererConfig cfg;
        cfg.objPath = paths.obj; cfg.splitwoodDir = paths.splitwoodDir; cfg.shaderPath = paths.shader; cfg.charPath = paths.charTex; cfg.ashPath = paths.ashTex;
        cfg.width = w; cfg.height = h;
        cfg.forceWarp = o.forceWarp;
        // [hi-res] deterministic captures stay native unless the test explicitly
        // passes --render-scale fixed:F (then the 3D passes run at F and the
        // native-output composite upscales). "dynamic" only applies to the live loop.
        const bool scaledCapture = o.renderScaleSet && !o.renderScaleDynamic;
        cfg.renderScale = scaledCapture ? o.renderScale : 1.0f;
        cfg.sharpenStrength = o.renderSharpen;
        r.init(wic, cfg);
        LogA(r.initLog);
        LogF("capture render resolution policy: native=%dx%d mode=%s requestedScale=%.3f sharpen=%.2f%s", w, h,
             scaledCapture && o.renderScale < 0.9999f ? "scaled-test" : "native", cfg.renderScale, o.renderSharpen,
             o.renderScaleSet && o.renderScaleDynamic ? " (dynamic is live-only; this capture uses native)" : "");
        LogF("renderer: backend=%s software=%d forced=%d gpu=%s", r.softwareRenderer ? "warp" : "hardware", (int)r.softwareRenderer, (int)r.softwareForced, r.gpuName.c_str());
        LogF("fp env after renderer init: mxcsr=0x%04X controlfp=0x%04X", (unsigned)_mm_getcsr(), (unsigned)_controlfp(0, 0));
        PhysicsFpEnv();
        LogF("fp env restored for physics: mxcsr=0x%04X", (unsigned)_mm_getcsr());
        float crx = 1, cry = 0, crz = 0; r.cameraRight(crx, cry, crz);
        float ex = 0, ey = 0, ez = 0; r.cameraEye(ex, ey, ez);
        LogF("camera(world): eye=(%.4f,%.4f,%.4f) right=(%.5f,%.3f,%.5f) holdPlaneY=%.3f", ex, ey, ez, crx, cry, crz, finalgame::kHoldPlaneY);
        GameSession session;
        session.SetSeed(o.seed);
        session.SetCameraRight(crx, cry, crz);
        LogF("capture: state=%s size=%dx%d seed=%.2f burnTime=%.2f exposure=%.2f ember=%.2f relief=%.2f", o.captureState.c_str(), w, h, o.seed, o.burnTime, o.exposure, o.ember, o.relief);
        if (!BuildCaptureState(session, o)) { LogF("capture: could not build state"); return 4; }
        LogSessionState(session, "capture state");
        for (const auto& p : session.World().allPoses()) {
            LogF("  pose id=%2u pos=(%.4f,%.4f,%.4f) quat=(%.5f,%.5f,%.5f,%.5f) vel=(%.3f,%.3f,%.3f) held=%d inWorld=%d sleeping=%d",
                 p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                 p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, (int)p.held, (int)p.inWorld, (int)p.sleeping);
        }
        // [burn] full per-log combustion state (original batch, refueled logs, ash)
        for (int id = 1; id <= 15; ++id) {
            const auto& tb = session.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0 && !tb.consumed && tb.heat <= 0.0) continue;
            LogF("  thermal id=%d heat=%.4f burn=%.4f weight=%.3f src=%d member=%d consumed=%d ember=%.4f clock=%.3f age=%.3f born=%.3f ashAge=%.3f",
                 id, tb.heat, tb.burn, tb.total, tb.nsrc, (int)session.IsBurningMember((std::uint32_t)id), (int)tb.consumed, tb.emberHeat, tb.burnClock, tb.age,
                 tb.bornAt < 0.0 ? -1.0 : tb.bornAt, tb.ashAge);
        }
        // [burn geometry] burn-deformation telemetry: the applied shrink that
        // BOTH the Jolt convex hull and the rendered mesh use, the remaining
        // hull mass/volume and the tight world-space collider bounds.
        for (int id = 1; id <= 15; ++id) {
            const firelight::world::LogPose p = session.World().logPose((std::uint32_t)id);
            if (p.burnDeform <= 0.0f && p.axialScale >= 0.99999f && p.radialScale >= 0.99999f) continue;
            firelight::world::Vec3 mn{}, mx{};
            const bool ok = session.World().logColliderBounds((std::uint32_t)id, mn, mx);
            LogF("  deform id=%d appliedBurn=%.4f axial=%.5f radial=%.5f mass=%.5f volume=%.6f boundsOk=%d min=(%.4f,%.4f,%.4f) max=(%.4f,%.4f,%.4f)",
                 id, p.burnDeform, p.axialScale, p.radialScale, p.mass, p.volume, (int)ok, mn.x, mn.y, mn.z, mx.x, mx.y, mx.z);
        }
        // [burn geometry] per-log support contacts of every non-pristine log:
        // real Jolt patches (world metres) with the partner body id.
        for (int id = 1; id <= 15; ++id) {
            const auto& tb = session.Thermal()[(size_t)(id - 1)];
            if (tb.bornAt < 0.0 && !tb.consumed) continue;
            const auto cs = session.LogContactSources((std::uint32_t)id);
            std::string line;
            char sub[160];
            for (const auto& c : cs) {
                std::snprintf(sub, sizeof(sub), " [other=%u w=%.2f p=(%.4f,%.4f,%.4f)]", c.other, c.w, c.x, c.y, c.z);
                line += sub;
            }
            LogF("  support id=%d patches=%zu%s", id, cs.size(), line.c_str());
        }
        for (int j = 0; j < (int)session.Flames().size() && j < 3; ++j) {
            const auto& f = session.Flames()[(size_t)j];
            float lx = 0, ly = 0;
            r.projectWorldToLogical(f.x, f.y, f.z, lx, ly);
            LogF("  flame[%d] pos=(%.4f,%.4f,%.4f) vel=(%.3f,%.3f,%.3f) age=%.3f/%.3f halfW=%.4f height=%.4f -> logical=(%.1f,%.1f)", j, f.x, f.y, f.z, f.vx, f.vy, f.vz, f.age, f.life, f.halfWidth, f.height, lx, ly);
        }
        // [contact fire] dump the contact-rooted flame tongues: every foot is a real Jolt contact
        {
            const auto& roots = session.FireRoots();
            LogF("  fireroots total=%zu patches=%d candidates=%d", roots.size(), session.FireRootPatchCount(), session.FireRootCandCount());
            for (int j = 0; j < (int)roots.size(); ++j) {
                const auto& fr = roots[(size_t)j];
                LogF("  fireroot[%d] kind=%d main=%d a=%u b=%u pos=(%.4f,%.4f,%.4f) W=%.4f H=%.4f hot=%.3f I=%.3f seed=%.1f",
                     j, (int)fr.kind, (int)fr.main, fr.a, fr.b, fr.x, fr.y, fr.z, fr.W, fr.H, fr.hot, fr.intensity, fr.seed);
            }
        }
        if (!RenderAndCompose(r, hud, session, o, frame, true)) { LogF("capture: render failed"); return 5; }
        // diagnostic: projected screen rectangle of the rack (collider bounds) on the logical canvas
        {
            const auto& boxes = session.World().staticBoxes();
            float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
            for (const auto& b : boxes) {
                if (b.label.rfind("rack_", 0) != 0) continue;
                for (int c = 0; c < 8; ++c) {
                    const float px = (c & 1) ? b.max.x : b.min.x, py = (c & 2) ? b.max.y : b.min.y, pz = (c & 4) ? b.max.z : b.min.z;
                    float lx = 0, ly = 0;
                    if (r.projectWorldToLogical(px, py, pz, lx, ly)) { x0 = std::min(x0, lx); x1 = std::max(x1, lx); y0 = std::min(y0, ly); y1 = std::max(y1, ly); }
                }
            }
            LogF("rack projected logical rect: [%.1f,%.1f .. %.1f,%.1f]", x0, y0, x1, y1);
        }
    }
    fs::path out = o.capturePath;
    finalSavePngWic(wic, out, frame, w, h);
    LogF("capture saved: %s (%dx%d, %zu bytes)", out.string().c_str(), w, h, frame.size());
    return 0;
}

// -----------------------------------------------------------------------------
// Live window
// -----------------------------------------------------------------------------
constexpr wchar_t kWindowClass[] = L"FirelightV04Game";
constexpr UINT_PTR kTimerId = 1;
constexpr UINT kTimerMs = 16;

struct App {
    Options opt;
    Paths paths;
    HWND hwnd = nullptr;
    ComPtr<IWICImagingFactory> wic;
    std::unique_ptr<FinalRenderer> renderer;
    std::unique_ptr<Hud> hud;
    std::unique_ptr<GameSession> session;

    HDC memDC = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    void* dibBits = nullptr;
    int dibW = 0, dibH = 0;

    int clientW = 1440, clientH = 810;
    // [shell] display mode: borderless fullscreen by default; F11 or
    // Alt+Enter toggles back to this saved windowed client size/rect.
    bool fullscreen = true;
    int windowedClientW = 1440, windowedClientH = 810;
    RECT windowedRect{ 80, 60, 1520, 900 };
    double lastTick = 0.0;
    double startedAt = 0.0;
    bool haveFrame = false;
    wchar_t lastTitle[768] = {};
    long long frames = 0;
    double fps = 0.0;
    double fpsWindowStart = 0.0;
    int fpsWindowFrames = 0;
    Phase lastPhase = Phase::Gathering;
    float rackRect[4] = { 1070.0f, 460.0f, 1560.0f, 705.0f };   // logical x0,y0,x1,y1 (recomputed at startup)
    // mouse-move log throttle
    double lastMoveLog = 0.0;
    float loggedAimX = 0.0f, loggedAimZ = 0.0f;
    // [gameplay] point-select hover state (logical canvas coords of the last mouse message)
    float mouseLx = 0.0f, mouseLy = 0.0f;
    bool mouseInside = false;
    double lastMouseMoveAt = 0.0;   // time of the last WM_MOUSEMOVE message
    std::uint32_t loggedHover = 0;
    bool rackFocus = false;         // live: pointer reached for the rack while the hero framing was active
    // [hi-res adaptive rendering] live 3D render-scale policy state.
    bool adaptiveDynamic = false;   // dynamic GPU-driven controller active
    float adaptiveScale = 1.0f;     // requested live 3D scale; renderer reports the actual internal size
    float adaptiveFloor = kHiResDefaultFloor, adaptiveCeil = kHiResDefaultCeil;
    int adaptiveUpStreak = 0;
    double adaptiveNextEval = 0.0;  // next 0.5 s GPU chunk evaluation
    double adaptiveLockoutUntil = 0.0;
    // [perf] GPU samples gathered in 0.5 s chunks for the 2 s profile-live line.
    double pfGpuChunkSum[7] = {};
    int pfGpuChunkSamples = 0;

    // [perf] CPU/GPU profiling accumulators (FIRELIGHT_PROFILE=1 only; microseconds).
    bool profile = false;
    double pfRenderUs = 0.0, pfHudUs = 0.0, pfPostUs = 0.0, pfDibUs = 0.0;
    double pfAdvanceUs = 0.0, pfTimerUs = 0.0, pfPaintUs = 0.0, pfPaintMaxUs = 0.0;
    double pfGpuUs[7] = {};
    int pfFrames = 0, pfPaintCount = 0;

    // [perf] Live presentation state: flip-model swap chain + cached GDI+ HUD layer.
    bool live = false;
    std::vector<uint8_t> hudLayer;          // base layer: wordmark/status/rack caption/hint strip
    std::vector<uint8_t> hudOverlayLayer;   // held-log overlay layer (below the base layer)
    std::string hudKey;                     // base values the cached base layer was drawn for
    std::string hudOverlayKey;              // held pose/aim values the overlay layer was drawn for
    bool hudOverlayActive = false;          // overlay layer currently holds a held-log drawing
    double lastHudRedrawTime = 0.0;     // [perf] burning HUD refresh throttle (10 Hz)
    // live-only profiling accumulators
    double pfGdiUs = 0.0, pfGdiMaxUs = 0.0, pfSubmitUs = 0.0, pfPresentUs = 0.0, pfLoopUs = 0.0;
    double pfLiveGpuMs[7] = {};
    int pfGdiRedraws = 0, pfGpuSamples = 0;
    int pfOverlayRedraws = 0, pfBaseRedraws = 0;
};

// [hi-res adaptive rendering] One controller evaluation from a ~0.5 s GPU
// timestamp average (values from the FIRELIGHT_PROFILE timestamp ring).
// The control signal is GPU WORK = whole GPU frame interval minus the composite
// interval (gpuTotalMs - compMs): the composite is the first pass that writes
// the flip-model back buffer, so when the true GPU work is far below the vsync
// period the wait for a free back buffer is charged to that interval (measured:
// at 1600x900 forced-dynamic, total 16.65 ms with comp 11.85 ms while all other
// passes summed to ~4.8 ms).  Subtracting it gives a stable work estimate that
// does not pin to the 16.67 ms frame period, so a fast GPU / low-load frame is
// correctly seen as headroom instead of being ratcheted down to the floor.
//   * over budget (work > 14.0 ms): lower the internal scale proportionally to
//     sqrt(target/work), at least 2 % per step, clamped to the floor;
//   * headroom (work < 10.0 ms for 6 consecutive 0.5 s evaluations = 3 s,
//     fps >= 59, past the lockout): raise by at most +6 % scale per step,
//     clamped to the ceiling;
//   * between the thresholds: hold (hysteresis band 10.0 .. 14.0 ms GPU work).
// 12.5 ms GPU-work budget leaves CPU/HUD/present headroom inside a 16.67 ms frame.
void EvaluateAdaptive(App* a, double gpuWorkMs, double gpuTotalMs, double compMs, int samples, double now) {
    if (!a || !a->renderer || samples <= 0) return;
    if (now - a->startedAt < kHiResWarmupSec) return;
    const float s = a->adaptiveScale;
    const float total = (float)gpuWorkMs;
    float ns = s;
    const char* why = nullptr;
    if (total > kHiResDownGpuMs) {
        ns = std::max(a->adaptiveFloor, s * std::sqrt(kHiResTargetGpuMs / total));
        ns = std::min(ns, s * 0.98f);
        ns = std::max(ns, a->adaptiveFloor);
        why = "over-budget";
        a->adaptiveUpStreak = 0;
    } else if (total < kHiResUpGpuMs && s < a->adaptiveCeil - 1.0e-4f && now >= a->adaptiveLockoutUntil && a->fps >= 59.0) {
        if (++a->adaptiveUpStreak >= kHiResUpEvals) {
            float up = std::min(a->adaptiveCeil, s * std::sqrt(kHiResTargetGpuMs / std::max(total, 1.0f)));
            up = std::min(up, s + 0.06f);
            ns = std::min(a->adaptiveCeil, std::max(s * 1.03f, up));
            why = "headroom";
        }
    } else {
        a->adaptiveUpStreak = 0;
    }
    if (why && std::fabs(ns - s) >= 0.003f) {
        a->adaptiveScale = ns;
        a->adaptiveUpStreak = 0;
        a->adaptiveLockoutUntil = now + kHiResUpLockoutSec;
        a->renderer->setLiveRenderScale(ns);
        const int iw = std::max(1, (int)std::lround((double)a->renderer->width() * (double)ns));
        const int ih = std::max(1, (int)std::lround((double)a->renderer->height() * (double)ns));
        LogF("render scale: %.3f -> %.3f (%s: work=%.2fms total=%.2fms comp=%.2fms n=%d fps=%.1f targetWork=%.1fms down=%.1f up=%.1f; internal %dx%d native %dx%d)",
             s, ns, why, total, gpuTotalMs, compMs, samples, a->fps, kHiResTargetGpuMs, kHiResDownGpuMs, kHiResUpGpuMs, iw, ih,
             a->renderer->width(), a->renderer->height());
    }
}

// [hi-res adaptive rendering] Re-evaluate the live policy after the window
// (and therefore the native surface) changed size: F11/Alt+Enter fullscreen
// <-> windowed, or a drag-resize.  No --render-scale flag: only surfaces at or
// above kHiResAutoMinPixels use the adaptive path, everything smaller is native.
void ApplyAdaptivePolicyForSize(App* a) {
    if (!a || !a->renderer) return;
    const int w = a->renderer->width(), h = a->renderer->height();
    if (a->opt.renderScaleSet && !a->opt.renderScaleDynamic) {
        a->adaptiveDynamic = false;
        a->renderer->setLiveAdaptiveComposite(false);
        a->renderer->setLiveRenderScale(a->opt.renderScale);
        LogF("render resolution policy: native=%dx%d mode=%s scale=%.3f (fixed --render-scale)", w, h,
             a->opt.renderScale >= 0.9999f ? "native" : "fixed", a->opt.renderScale);
        return;
    }
    const bool forced = a->opt.renderScaleSet && a->opt.renderScaleDynamic;
    const bool dyn = forced || HiResAutoEligible(w, h);
    a->adaptiveFloor = forced ? a->opt.renderScaleMin : kHiResDefaultFloor;
    a->adaptiveCeil = forced ? a->opt.renderScaleMax : kHiResDefaultCeil;
    a->adaptiveDynamic = dyn;
    a->renderer->setLiveAdaptiveComposite(dyn);
    if (dyn) {
        a->adaptiveScale = std::clamp(HiResInitialAutoScale(w, h), a->adaptiveFloor, a->adaptiveCeil);
        LogF("render resolution policy: native=%dx%d mode=adaptive policy=%s initialScale=%.3f floor=%.3f ceil=%.3f targetGpuMs=%.1f downGpuMs=%.1f upGpuMs=%.1f upEvals=%d lockoutSec=%.1f",
             w, h, forced ? "forced" : "auto", a->adaptiveScale, a->adaptiveFloor, a->adaptiveCeil, kHiResTargetGpuMs, kHiResDownGpuMs, kHiResUpGpuMs, kHiResUpEvals, kHiResUpLockoutSec);
    } else {
        a->adaptiveScale = 1.0f;
        LogF("render resolution policy: native=%dx%d mode=native (below hi-res threshold %.0fx%.0f)", w, h, 2560.0, 1440.0);
    }
    a->renderer->setLiveRenderScale(a->adaptiveScale);
    a->adaptiveUpStreak = 0;
    a->adaptiveLockoutUntil = NowSeconds() + kHiResUpLockoutSec;
    a->adaptiveNextEval = NowSeconds() + kHiResEvalPeriodSec;
}

bool ComputeRackRect(App* a) {
    const auto& boxes = a->session->World().staticBoxes();
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const auto& b : boxes) {
        if (b.label.rfind("rack_", 0) != 0) continue;
        for (int c = 0; c < 8; ++c) {
            const float px = (c & 1) ? b.max.x : b.min.x, py = (c & 2) ? b.max.y : b.min.y, pz = (c & 4) ? b.max.z : b.min.z;
            float lx = 0, ly = 0;
            if (a->renderer->projectWorldToLogical(px, py, pz, lx, ly)) { x0 = std::min(x0, lx); x1 = std::max(x1, lx); y0 = std::min(y0, ly); y1 = std::max(y1, ly); }
        }
    }
    if (x1 > x0 && y1 > y0) { a->rackRect[0] = x0; a->rackRect[1] = y0; a->rackRect[2] = x1; a->rackRect[3] = y1; return true; }
    return false;
}
void RefreshTitle(App* a) {
    const GameSession& s = *a->session;
    float ax = 0, az = 0; s.AimPoint(ax, az);
    float yaw = 0, pitch = 0; s.AimAngles(yaw, pitch);
    float jit = s.IsHolding() ? s.World().heldJitterYaw(s.HoldId()) * 57.29578f : 0.0f;
    wchar_t buf[768] = {};
    swprintf_s(buf, L"Firelight v0.4 | placed=%d/3 | settled=%d | asleep=%d/15 | phase=%ls | held=%u | hover=%u | rack=%d | aim=(%.3f,%.3f) | yaw=%d | pitch=%d | jitter=%d | bt=%.2f | burning=%d | ash=%d | end=%.2f | embers=%.3f",
               s.FreshPlacedCount(), s.FreshPlacedSettledCount(), s.AsleepCount(), PhaseName(s.GetPhase()), s.HoldId(), s.HoverId(), s.RackRemainingCount(), ax, az,
               (int)std::lround(yaw), (int)std::lround(pitch), (int)std::lround(jit), s.BurnTime(), s.BurningCount(), s.ConsumedCount(), s.FuelEndTime(), s.EmberHeat());
    if (wcscmp(a->lastTitle, buf) != 0) {
        wcscpy_s(a->lastTitle, buf);
        SetWindowTextW(a->hwnd, buf);
    }
}

void ReleaseSurface(App* a) {
    if (a->memDC) {
        if (a->oldBmp) SelectObject(a->memDC, a->oldBmp);
        a->oldBmp = nullptr;
        if (a->dib) DeleteObject(a->dib);
        a->dib = nullptr;
        DeleteDC(a->memDC);
        a->memDC = nullptr;
    }
    a->dibBits = nullptr;
}

bool CreateSurface(App* a, int w, int h) {
    ReleaseSurface(a);
    a->renderer->resize(w, h);
    a->dibW = w; a->dibH = h;
    a->clientW = w; a->clientH = h;
    a->memDC = CreateCompatibleDC(nullptr);
    if (!a->memDC) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    a->dib = CreateDIBSection(a->memDC, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!a->dib || !bits) { ReleaseSurface(a); return false; }
    a->oldBmp = SelectObject(a->memDC, a->dib);
    a->dibBits = bits;
    memset(bits, 0, (size_t)w * h * 4);
    a->haveFrame = false;
    return true;
}

bool RenderFrame(App* a) {
    if (!a->renderer || !a->hud || !a->dibBits) return false;
    try {
        std::vector<uint8_t> frame;
        double renderMs = 0.0, hudMs = 0.0, postMs = 0.0;
        const double t0 = NowSeconds();
        if (!RenderAndCompose(*a->renderer, *a->hud, *a->session, a->opt, frame, false, &renderMs, &hudMs, &postMs)) return false;
        if ((int)frame.size() != a->dibW * a->dibH * 4) return false;
        memcpy(a->dibBits, frame.data(), frame.size());
        const double t1 = NowSeconds();
        a->haveFrame = true;
        ++a->frames;
        if (a->profile) {
            const double totalUs = (t1 - t0) * 1.0e6;
            const double renderUs = renderMs * 1000.0, hudUs = hudMs * 1000.0, postUs = postMs * 1000.0;
            a->pfRenderUs += renderUs; a->pfHudUs += hudUs; a->pfPostUs += postUs;
            a->pfDibUs += totalUs - renderUs - hudUs - postUs;
            ++a->pfFrames;
            if (a->renderer->profileGpu) for (int i = 0; i < 7; ++i) a->pfGpuUs[i] += a->renderer->gpuMs[i] * 1000.0;
        }
        return true;
    } catch (const std::exception& e) {
        LogF("render error: %s", e.what());
        return false;
    }
}

void SaveInteractiveScreenshot(App* a) {
    if (!RenderFrame(a)) { LogF("F12: render failed"); return; }
    GameSession& s = *a->session;
    fs::path path = a->opt.f12Path;
    try {
        std::vector<uint8_t> bytes((size_t)a->dibW * a->dibH * 4);
        memcpy(bytes.data(), a->dibBits, bytes.size());
        for (size_t i = 3; i < bytes.size(); i += 4) bytes[i] = 255;
        finalSavePngWic(a->wic.Get(), path, bytes, a->dibW, a->dibH);
        LogF("F12 saved: %s (%dx%d, %zu bytes) frames=%lld", path.string().c_str(), a->dibW, a->dibH, bytes.size(), a->frames);
        LogSessionState(s, "F12 state");
        for (const auto& p : s.World().allPoses()) {
            // [throw] angVel appended AFTER sleeping so the existing
            // live-e2e pose regex (вЂ¦ vel=(вЂ¦) held=вЂ¦ sleeping=вЂ¦) still matches.
            LogF("  F12 pose id=%2u pos=(%.4f,%.4f,%.4f) quat=(%.5f,%.5f,%.5f,%.5f) vel=(%.3f,%.3f,%.3f) held=%d inWorld=%d sleeping=%d angVel=(%.3f,%.3f,%.3f)",
                 p.id, p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w,
                 p.linearVelocity.x, p.linearVelocity.y, p.linearVelocity.z, (int)p.held, (int)p.inWorld, (int)p.sleeping,
                 p.angularVelocity.x, p.angularVelocity.y, p.angularVelocity.z);
        }
        for (int id = 1; id <= 15; ++id) {
            const auto& tb = s.Thermal()[(size_t)(id - 1)];
            if (tb.heat > 0.0 || tb.burn > 0.0 || tb.nsrc > 0 || tb.consumed)
                LogF("  F12 thermal id=%d heat=%.4f burn=%.4f weight=%.3f src=%d member=%d consumed=%d ember=%.4f clock=%.3f age=%.3f born=%.3f",
                     id, tb.heat, tb.burn, tb.total, tb.nsrc, (int)s.IsBurningMember((std::uint32_t)id), (int)tb.consumed, tb.emberHeat, tb.burnClock, tb.age, tb.bornAt < 0.0 ? -1.0 : tb.bornAt);
        }
        LogF("  F12 fire: burning=%d meanHeat=%.4f meanBurn=%.4f flames=%zu consumed=%d embers=%d emberHeat=%.4f burnClock=%.3f fuelEnd=%.3f roots=%zu",
             s.BurningCount(), s.MeanHeat(), s.MeanBurn(), s.Flames().size(), s.ConsumedCount(), s.EmberCount(), s.EmberHeat(), s.BurnTime(), s.FuelEndTime(), s.FireRoots().size());
    } catch (const std::exception& e) {
        LogF("F12 FAILED: %s", e.what());
    }
}

void ClientToLogical(const App* a, int px, int py, float& lx, float& ly) {
    const float scale = std::min((float)a->dibW / 1600.0f, (float)a->dibH / 900.0f);
    const float ox = ((float)a->dibW - 1600.0f * scale) * 0.5f;
    const float oy = ((float)a->dibH - 900.0f * scale) * 0.5f;
    lx = ((float)px - ox) / scale;
    ly = ((float)py - oy) / scale;
}

// [gameplay] Point-select helper: the pointer ray was already resolved to a
// specific spare id by GameSession::TryPickAtRay.  Logs keep the historical
// "pick: id=.." prefix so existing tools/tests can still parse them.
void DoPickId(App* a, std::uint32_t id, const char* how, float dist) {
    PhysicsFpEnv();
    GameSession& s = *a->session;
    if (!s.TryPickSpare(id)) {
        LogF("pick: refused how=%s id=%u phase=%ls held=%u error=%s", how, id, PhaseName(s.GetPhase()), s.HoldId(), s.World().lastError().c_str());
        return;
    }
    const uint32_t pickedId = s.HoldId();
    const auto p = s.World().logPose(pickedId);
    LogF("pick: id=%u jitterYaw=%.5f deg (serial=%llu) pose=(%.4f,%.4f,%.4f) quat=(%.5f,%.5f,%.5f,%.5f) inWorld=%d how=%s rayDist=%.4f", pickedId,
         s.World().heldJitterYaw(pickedId) * 57.29578f, (unsigned long long)s.World().pickupSerial(), p.position.x, p.position.y, p.position.z,
         p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w, (int)p.inWorld, how, dist);
    LogSessionState(s, "after pick");
}

// Cast the mouse ray (logical canvas pixel) through the CURRENT camera and
// store/refresh the hovered spare.  Logs only when the hovered id changes.
void UpdateHover(App* a) {
    GameSession& s = *a->session;
    std::uint32_t hit = 0;
    float dist = 0.0f;
    if (!s.IsHolding() && a->mouseInside && a->renderer) {
        float ox = 0, oy = 0, oz = 0, fx = 0, fy = 0, fz = 0;
        if (a->renderer->screenToWorldRay(a->mouseLx, a->mouseLy, ox, oy, oz, fx, fy, fz)) {
            const firelight::world::Vec3 origin{ ox, oy, oz };
            const firelight::world::Vec3 ray{ fx - ox, fy - oy, fz - oz };
            hit = s.SpareAtRay(origin, ray, &dist);
        }
    }
    s.SetHoverId(hit);
    const std::uint32_t now = s.HoverId();
    if (now != a->loggedHover) {
        a->loggedHover = now;
        if (now != 0) LogF("hover: spare id=%u logical=(%.1f,%.1f) rayDist=%.4f phase=%ls held=%u", now, a->mouseLx, a->mouseLy, dist, PhaseName(s.GetPhase()), s.HoldId());
        else LogF("hover: none logical=(%.1f,%.1f) phase=%ls held=%u", a->mouseLx, a->mouseLy, PhaseName(s.GetPhase()), s.HoldId());
    }
}

// [gameplay] Live framing for point-select: during Burning/BurnedOut the
// fire-hero close-up is the default presentation (the rack is cropped to its
// right-edge sliver).  Reaching for the rack with the pointer focuses it: the
// live view zooms out to the wide framing so EVERY spare hull can be pointed
// at; moving back toward the hearth (or picking a log) returns to the hero
// view.  Offscreen --capture / F12 keep the session-driven framing unchanged.
int EffectiveViewMode(const App* a) {
    const GameSession& s = *a->session;
    const bool hero = (s.GetPhase() == Phase::Burning || s.GetPhase() == Phase::BurnedOut) && !s.IsHolding();
    return (hero && !a->rackFocus) ? 1 : 0;
}
void UpdateRackFocus(App* a) {
    const GameSession& s = *a->session;
    const Phase ph = s.GetPhase();
    bool focus = false;
    if ((ph == Phase::Burning || ph == Phase::BurnedOut) && !s.IsHolding() && a->mouseInside) {
        // [gameplay] Reaching for the rack during the hero close-up must be
        // reliable, not a hit-test on the exact few-pixel sliver that happens
        // to remain visible.  Enter rack-focus from the whole right-edge band
        // (any pointer path toward the rack crosses it), then use a wider
        // hysteresis zone while the wide framing is active so every spare
        // can be aimed at without the view flipping back to hero.  Moving
        // back toward the hearth, holding a log, leaving the window or the
        // phase ending resets the focus.
        if (a->rackFocus) {
            // Wide-framing rack zone: the rack spans logical x ~1000..1430, so
            // keep the wide view across the firebox right side while aiming.
            focus = a->mouseLx >= 880.0f && a->mouseLx <= 1600.0f && a->mouseLy >= 100.0f && a->mouseLy <= 850.0f;
        } else {
            // Hero framing: generous right-edge trigger (the visible sliver is
            // inside it; so is the whole path from the fire toward the rack).
            focus = a->mouseLx >= 980.0f && a->mouseLx <= 1600.0f && a->mouseLy >= 150.0f && a->mouseLy <= 820.0f;
        }
    }
    a->rackFocus = focus;
}
void RefreshHoverForCurrentCamera(App* a) {
    UpdateRackFocus(a);
    if (a->renderer) a->renderer->prepareCameraForFrame(EffectiveViewMode(a));
    UpdateHover(a);
}

void DoRelease(App* a, bool throwIt, const char* how) {
    PhysicsFpEnv();
    GameSession& s = *a->session;
    if (!s.IsHolding()) return;
    if (!s.Release(throwIt)) { LogF("release(%s): FAILED %s", how, s.World().lastError().c_str()); return; }
    const auto r = s.LastAction();
    LogF("release(%s): id=%u v=(%.4f,%.4f,%.4f) w=(%.4f,%.4f,%.4f) from=(%.4f,%.4f,%.4f) yaw=%.2f pitch=%.2f deg -> back in Jolt (inWorld=1)",
         how, r.logId, r.velocity.x, r.velocity.y, r.velocity.z, r.angularVelocity.x, r.angularVelocity.y, r.angularVelocity.z, r.x, r.y, r.z, r.yawDeg, r.pitchDeg);
    LogSessionState(s, "after release");
}

void HandleLeftClick(App* a, float lx, float ly) {
    PhysicsFpEnv();
    GameSession& s = *a->session;
    const Phase phase = s.GetPhase();
    if (s.IsHolding()) { DoRelease(a, true, "click"); return; }
    // [gameplay] Point-select: the click is resolved by casting the mouse
    // ray through the active camera (wide framing, or the hero close-up while
    // Burning/BurnedOut) against the LIVE convex hull of every pickable spare;
    // the nearest hit is the piece the player pointed at.  Works in EVERY phase.
    {
        float ox = 0, oy = 0, oz = 0, fx = 0, fy = 0, fz = 0;
        float dist = 0.0f;
        std::uint32_t id = 0;
        if (a->renderer && a->renderer->screenToWorldRay(lx, ly, ox, oy, oz, fx, fy, fz)) {
            // resolve the pointed piece first; DoPickId() performs the actual pickup
            id = s.SpareAtRay(firelight::world::Vec3{ ox, oy, oz }, firelight::world::Vec3{ fx - ox, fy - oy, fz - oz }, &dist);
        }
        if (id != 0) {
            DoPickId(a, id, "point", dist);
            return;
        }
        LogF("click: no spare rack hull under pointer logical=(%.1f,%.1f) phase=%ls held=%u", lx, ly, PhaseName(phase), s.HoldId());
    }
    if (phase == Phase::ReadyToIgnite) {
        if (s.TryIgnite()) {
            float ax = 0, ay = 0, az = 0; s.FireAnchor(ax, ay, az);
            LogF("ignite: input=click anchor=(%.4f,%.4f,%.4f)", ax, ay, az);
            LogSessionState(s, "after ignite");
        }
        return;
    }
    LogF("click: ignored at logical=(%.1f,%.1f) phase=%ls", lx, ly, PhaseName(phase));
}

void UpdateCursorForPosition(App* a, HWND hwnd) {
    POINT p{};
    if (!GetCursorPos(&p)) return;
    ScreenToClient(hwnd, &p);
    float lx = 0.0f, ly = 0.0f;
    ClientToLogical(a, (int)p.x, (int)p.y, lx, ly);
    const GameSession& s = *a->session;
    if (s.IsHolding()) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return; }
    // [gameplay] hand cursor only over a real pickable spare hull
    if (a->renderer) {
        float ox = 0, oy = 0, oz = 0, fx = 0, fy = 0, fz = 0;
        if (a->renderer->screenToWorldRay(lx, ly, ox, oy, oz, fx, fy, fz) &&
            s.SpareAtRay(firelight::world::Vec3{ ox, oy, oz }, firelight::world::Vec3{ fx - ox, fy - oy, fz - oz }) != 0) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return;
        }
    }
    SetCursor(LoadCursorW(nullptr, IDC_ARROW));
}

// [portable] Real-time catch-up for slow renderers (WARP software rasterizer).
// GameSession::Advance clamps a single call to kMaxFrameDt = 0.05 s, so below 20 fps
// the burn clock and rigid-body settling would run in slow motion.  Split a slow
// frame into <= 0.05 s calls (hard cap 2.0 s of simulation per rendered frame, which
// also absorbs the blocking offscreen F12 render/PNG save on WARP) so
// gameplay keeps wall-clock pace.  Fast hardware frames take exactly one Advance()
// call with the same dt as before -> hardware behaviour/pixels are unchanged.
void AdvanceSessionRealtime(GameSession& s, double dtWall) {
    double remaining = std::min(std::max(dtWall, 0.0), 2.0);
    int guard = 0;
    while (remaining > 1.0e-9 && guard++ < 40) {
        const float chunk = (float)std::min(remaining, 0.05);
        s.Advance(chunk);
        remaining -= (double)chunk;
    }
}

void OnTimer(App* a) {
    PhysicsFpEnv();          // D3D/GDI+ may have set DAZ during the last frame
    const double tTimer0 = NowSeconds();
    const double now = NowSeconds();
    float dt = (float)(now - a->lastTick);
    a->lastTick = now;
    if (!(dt >= 0.0f)) dt = 0.0f;
    if (dt > 2.0f) dt = 2.0f;   // [portable] slow-renderer catch-up cap
    const double tAdv0 = NowSeconds();
    AdvanceSessionRealtime(*a->session, (double)dt);
    const double tAdv1 = NowSeconds();
    if (a->session->GetPhase() != a->lastPhase) {
        a->lastPhase = a->session->GetPhase();
        LogSessionState(*a->session, "phase change");
    }
    RenderFrame(a);
    ComputeRackRect(a);      // [burn] keep the rack hit-rect in sync with the active camera (wide / hero / wide-while-holding)
    RefreshTitle(a);
    InvalidateRect(a->hwnd, nullptr, FALSE);
    const double tTimer1 = NowSeconds();
    if (a->profile) { a->pfAdvanceUs += (tAdv1 - tAdv0) * 1.0e6; a->pfTimerUs += (tTimer1 - tTimer0) * 1.0e6; }
    ++a->fpsWindowFrames;
    if (now - a->fpsWindowStart >= 2.0) {
        const double win = now - a->fpsWindowStart;
        a->fps = (double)a->fpsWindowFrames / (now - a->fpsWindowStart);
        if (a->profile) {
            const double n = (double)std::max(1, a->pfFrames);
            const double paintAvg = a->pfPaintCount > 0 ? a->pfPaintUs / (double)a->pfPaintCount : 0.0;
            LogF("profile: frames=%d period=%.2fms | cpu ms/frame: advance=%.3f renderWall=%.3f hudGdi=%.3f alphaFix=%.3f dibCopy=%.3f timerWork=%.3f paintBitBlt=%.3f(max %.3f,n=%d) | gpu ms/frame(n=%d): env=%.3f logs=%.3f fire=%.3f bloom=%.3f comp=%.3f copy=%.3f total=%.3f",
                 a->pfFrames, win * 1000.0 / n, a->pfAdvanceUs / n / 1000.0, a->pfRenderUs / n / 1000.0, a->pfHudUs / n / 1000.0,
                 a->pfPostUs / n / 1000.0, a->pfDibUs / n / 1000.0, a->pfTimerUs / n / 1000.0, paintAvg / 1000.0, a->pfPaintMaxUs / 1000.0, a->pfPaintCount,
                 a->pfFrames,
                 a->pfGpuUs[0] / n / 1000.0, a->pfGpuUs[1] / n / 1000.0, a->pfGpuUs[2] / n / 1000.0, a->pfGpuUs[3] / n / 1000.0,
                 a->pfGpuUs[4] / n / 1000.0, a->pfGpuUs[5] / n / 1000.0, a->pfGpuUs[6] / n / 1000.0);
            a->pfRenderUs = a->pfHudUs = a->pfPostUs = a->pfDibUs = 0.0;
            a->pfAdvanceUs = a->pfTimerUs = a->pfPaintUs = a->pfPaintMaxUs = 0.0;
            for (double& v : a->pfGpuUs) v = 0.0;
            a->pfFrames = 0; a->pfPaintCount = 0;
        }
        a->fpsWindowStart = now;
        a->fpsWindowFrames = 0;
        LogF("heartbeat: t=%.2fs frames=%lld fps=%.1f", now - a->startedAt, a->frames, a->fps);
        LogSessionState(*a->session, "heartbeat");
    }
}

// =============================================================================
// [perf] Live presentation: flip-model Present + cached GDI+ HUD layer.
// The offscreen capture/F12 composition above (RenderAndCompose) is untouched.
// =============================================================================

// Key of every value Hud::Draw prints, plus the projected held-log geometry while
// a log is held.  The GDI+ layer is re-rendered only when this key changes.
std::string HudBaseKey(const GameSession& s) {
    char buf[384];
    const long heatPct = std::lround((double)s.MeanHeat() * 100.0);
    const long burnQ = std::lround((double)std::clamp(s.MeanBurn(), 0.0f, 1.0f) * 4096.0);
    // [burn] every value Hud::DrawBase prints (combustion clock, projected
    // fuel end, ember warmth, consumed count) is part of the cache key.
    int n = snprintf(buf, sizeof(buf), "p%d|pl%d|st%d|h%d|id%u|sl%d|br%d|bt%.1f|heat%ld|bq%ld|end%.1f|em%ld|warm%d|cn%d|rack%d|fbox%d",
                     (int)s.GetPhase(), s.PlacedCount(), s.PlacedSettledCount(), s.IsHolding() ? 1 : 0, s.HoldId(), s.AsleepCount(), s.BurningCount(),
                     (double)s.BurnTime(), heatPct, burnQ, s.FuelEndTime(), std::lround((double)s.EmberHeat() * 100.0), s.EmbersWarm() ? 1 : 0, s.ConsumedCount(),
                     s.RackRemainingCount(), s.FireboxLogCount());
    return std::string(buf, n > 0 ? (size_t)n : 0);
}

// Input-driven overlay key: the held-log marker (projected axis, ticks, drop
// line, tag) while holding, or the point-select hover hint for the spare hull
// under the pointer.  An empty key means "no overlay".
std::string HudOverlayKey(const GameSession& s, const FinalRenderer& r) {
    if (!s.IsHolding()) {
        const std::uint32_t hoverId = s.HoverId();
        if (hoverId == 0) return std::string();
        const firelight::world::LogPose hp = s.World().logPose(hoverId);
        const firelight::world::Vec3 axis = GameSession::QRotate(hp.orientation, { 0.0f, 1.0f, 0.0f });
        const float hs = std::max(0.02f, (float)hp.halfLength * hp.axialScale * 0.90f);
        float pax = 0, pay = 0, pbx = 0, pby = 0;
        const int okA = r.projectWorldToLogical(hp.position.x - axis.x * hs, hp.position.y - axis.y * hs, hp.position.z - axis.z * hs, pax, pay) ? 1 : 0;
        const int okB = r.projectWorldToLogical(hp.position.x + axis.x * hs, hp.position.y + axis.y * hs, hp.position.z + axis.z * hs, pbx, pby) ? 1 : 0;
        char hbuf[192];
        int n = snprintf(hbuf, sizeof(hbuf), "hover%u,%d%d,%ld,%ld,%ld,%ld", hoverId, okA, okB,
                         std::lround(pax * 64.0f), std::lround(pay * 64.0f), std::lround(pbx * 64.0f), std::lround(pby * 64.0f));
        return std::string(hbuf, n > 0 ? (size_t)n : 0);
    }
    char buf[512];
    const firelight::world::LogPose hp = s.World().logPose(s.HoldId());
    const firelight::world::Vec3 axis = GameSession::QRotate(hp.orientation, { 0.0f, 1.0f, 0.0f });
    const float ex = 0.5f * (float)hp.halfLength + 0.02f;
    float pax = 0, pay = 0, pbx = 0, pby = 0, pcx = 0, pcy = 0, pfx = 0, pfy = 0, aimX = 0.0f, aimZ = 0.0f;
    s.AimPoint(aimX, aimZ);
    const int okA = r.projectWorldToLogical(hp.position.x - axis.x * ex, hp.position.y - axis.y * ex, hp.position.z - axis.z * ex, pax, pay) ? 1 : 0;
    const int okB = r.projectWorldToLogical(hp.position.x + axis.x * ex, hp.position.y + axis.y * ex, hp.position.z + axis.z * ex, pbx, pby) ? 1 : 0;
    const int okC = r.projectWorldToLogical(hp.position.x, hp.position.y, hp.position.z, pcx, pcy) ? 1 : 0;
    const int okF = r.projectWorldToLogical(aimX, 0.001f, aimZ, pfx, pfy) ? 1 : 0;
    const float yawDeg = std::atan2(axis.x, axis.z) * (180.0f / 3.14159265358979323846f);
    const float pitchDeg = std::asin(std::clamp(axis.y, -1.0f, 1.0f)) * (180.0f / 3.14159265358979323846f);
    const float jitDeg = s.World().heldJitterYaw(s.HoldId()) * (180.0f / 3.14159265358979323846f);
    int n = snprintf(buf, sizeof(buf), "a%d%d%d%d,%ld,%ld,%ld,%ld,%ld,%ld,%ld,%ld|ang%ld,%ld,%ld", okA, okB, okC, okF,
                     std::lround(pax * 64.0f), std::lround(pay * 64.0f), std::lround(pbx * 64.0f), std::lround(pby * 64.0f),
                     std::lround(pcx * 64.0f), std::lround(pcy * 64.0f), std::lround(pfx * 64.0f), std::lround(pfy * 64.0f),
                     std::lround(yawDeg), std::lround(pitchDeg), std::lround(jitDeg));
    return std::string(buf, n > 0 ? (size_t)n : 0);
}

// Renders one HUD layer (base = wordmark/status/rack caption/hint strip, otherwise
// the held-log overlay) into a transparent premultiplied BGRA8 buffer.
bool RenderHudLayerImpl(const Hud& hud, GameSession& s, FinalRenderer& r, std::vector<uint8_t>& layer, bool base) {
    const int w = r.width(), h = r.height();
    if (w < 1 || h < 1) return false;
    layer.assign((size_t)w * (size_t)h * 4u, 0);
    Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppPARGB, layer.data());
    Gdiplus::Graphics g(&bmp);
    const float scale = r.logicalScale();
    Gdiplus::Matrix m(scale, 0.0f, 0.0f, scale, r.logicalOffsetX(), r.logicalOffsetY());
    g.SetTransform(&m);
    if (base) hud.DrawBase(g, s, r);
    else hud.DrawHeldOverlay(g, s, r);
    g.Flush(Gdiplus::FlushIntentionSync);
    return true;
}

bool RenderLiveFrame(App* a) {
    FinalRenderer& r = *a->renderer;
    try {
        GameRenderState rs;
        rs.exposure = a->opt.exposure; rs.ember = a->opt.ember; rs.relief = a->opt.relief;
        a->session->BuildRenderState(rs);
        if (a->rackFocus && rs.viewMode == 1) rs.viewMode = 0;   // [gameplay] rack-focus wide framing
        const size_t need = (size_t)r.width() * (size_t)r.height() * 4u;
        bool overlayChanged = false, baseChanged = false;
        const double tg0 = NowSeconds();
        // ---- held-log overlay layer (drawn first, below the base layer) ----
        // Repainted only while holding and only when the projected pose/aim/tag changed;
        // cleared once after the log is released (or after a resize).
        if (a->session->IsHolding() || a->session->HoverId() != 0) {
            const std::string okey = HudOverlayKey(*a->session, r);
            if (!a->hudOverlayActive || a->hudOverlayLayer.size() != need || okey != a->hudOverlayKey) {
                RenderHudLayerImpl(*a->hud, *a->session, r, a->hudOverlayLayer, false);
                a->hudOverlayActive = true;
                a->hudOverlayKey = okey;
                overlayChanged = true;
            }
        } else if (a->hudOverlayActive || a->hudOverlayLayer.size() != need) {
            a->hudOverlayLayer.assign(need, 0);
            a->hudOverlayActive = false;
            a->hudOverlayKey.clear();
            overlayChanged = true;
        }
        // ---- base layer: wordmark + status + rack caption + hint strip ----
        // Cached while static.  While Burning (not holding) its 0.1 s clock, integer heat %
        // and ember bar change continuously, so repaint at most every 100 ms instead of every
        // frame.  Phase/counter changes and all held-overlay updates are immediate.
        // F12 / --capture do not use these layers (direct GDI+ on the opaque frame).
        const std::string key = HudBaseKey(*a->session);
        const bool baseSizeOk = a->hudLayer.size() == need;
        const bool changed = !baseSizeOk || key != a->hudKey;
        const bool burningIdle = baseSizeOk ? (a->session->GetPhase() == Phase::Burning && !a->session->IsHolding()) : false;
        const bool allowRedraw = !changed || !burningIdle || (NowSeconds() - a->lastHudRedrawTime >= 0.10);
        const bool redraw = changed && allowRedraw;
        if (redraw) {
            RenderHudLayerImpl(*a->hud, *a->session, r, a->hudLayer, true);
            a->hudKey = key;
            a->lastHudRedrawTime = tg0;
            baseChanged = true;
        }
        const double tg1 = NowSeconds();
        if (a->profile && (overlayChanged || baseChanged)) {
            const double us = (tg1 - tg0) * 1.0e6;
            a->pfGdiUs += us;
            if (us > a->pfGdiMaxUs) a->pfGdiMaxUs = us;
            ++a->pfGdiRedraws;
            if (overlayChanged) ++a->pfOverlayRedraws;
            if (baseChanged) ++a->pfBaseRedraws;
        }
        r.renderLive(rs, overlayChanged ? &a->hudOverlayLayer : nullptr, baseChanged ? &a->hudLayer : nullptr);
        a->haveFrame = true;
        ++a->frames;
        return true;
    } catch (const std::exception& e) {
        LogF("live render error: %s", e.what());
        return false;
    }
}

void ActivateAppWindow(App* a, const char* why);   // [shell] defined with the display helpers below

void TickLive(App* a) {
    PhysicsFpEnv();
    const double t0 = NowSeconds();
    float dt = (float)(t0 - a->lastTick);
    a->lastTick = t0;
    if (!(dt >= 0.0f)) dt = 0.0f;
    if (dt > 2.0f) dt = 2.0f;   // [portable] slow-renderer catch-up cap
    const double tA0 = NowSeconds();
    AdvanceSessionRealtime(*a->session, (double)dt);
    const double tA1 = NowSeconds();
    if (a->session->GetPhase() != a->lastPhase) {
        a->lastPhase = a->session->GetPhase();
        LogSessionState(*a->session, "phase change");
    }
    // [gameplay] refresh the hovered spare from the last mouse position
    // (camera matrices of the last presented frame; corrected next tick).
    // Posted/injected WM_MOUSEMOVE messages do not move the physical cursor,
    // so only fall back to the real-cursor-outside check after a grace period
    // without any mouse message (0.75 s).  This keeps synthetic pointer sweeps
    // responsive while still clearing hover/rack-focus when a real pointer
    // leaves the window.  A pointer that rests still inside keeps its hover.
    if (a->mouseInside && NowSeconds() - a->lastMouseMoveAt > 0.75) {
        POINT p{};
        if (GetCursorPos(&p) && ScreenToClient(a->hwnd, &p)) {
            RECT rc{};
            GetClientRect(a->hwnd, &rc);
            if (!PtInRect(&rc, p)) {
                a->mouseInside = false;
                a->rackFocus = false;     // reset rack-focus when the pointer leaves
            }
        }
    }
    RefreshHoverForCurrentCamera(a);
    const double tR0 = NowSeconds();
    const bool rendered = RenderLiveFrame(a);
    if (rendered && a->frames == 1) ActivateAppWindow(a, "first-frame");   // [shell] settle focus after the first presented frame
    ComputeRackRect(a);      // [burn] rack hit-rect must follow the camera actually just presented
    const double tR1 = NowSeconds();
    RefreshTitle(a);
    ++a->fpsWindowFrames;
    const double now = NowSeconds();
    if (a->profile) {
        const double presentUs = a->renderer->lastPresentMs * 1000.0;
        a->pfAdvanceUs += (tA1 - tA0) * 1.0e6;
        a->pfSubmitUs += std::max(0.0, (tR1 - tR0) * 1.0e6 - presentUs);
        a->pfPresentUs += presentUs;
        a->pfLoopUs += (now - t0) * 1.0e6;
        if (rendered) ++a->pfFrames;
    }
    // [hi-res adaptive rendering] GPU samples arrive in 0.5 s chunks: they feed
    // the profiler totals of the next 2 s profile-live line and, on scheduled
    // ticks, the adaptive controller (EvaluateAdaptive).
    auto consumeGpuChunk = [&](bool allowAdaptive) {
        double chunk[7] = {};
        int chunkN = 0;
        if (!a->renderer->profileGpu || !a->renderer->consumeGpuProfile(chunk, chunkN) || chunkN <= 0) return;
        if (a->profile) {
            for (int gi = 0; gi < 7; ++gi) a->pfGpuChunkSum[gi] += chunk[gi] * (double)chunkN;
            a->pfGpuChunkSamples += chunkN;
        }
        if (allowAdaptive && a->adaptiveDynamic) {
            // GPU work = whole frame interval minus the composite interval
            // (see EvaluateAdaptive: the composite may absorb the flip wait).
            EvaluateAdaptive(a, std::max(0.0, chunk[6] - chunk[4]), chunk[6], chunk[4], chunkN, now);
        }
    };
    if ((a->adaptiveDynamic || a->profile) && a->renderer->profileGpu && now >= a->adaptiveNextEval) {
        a->adaptiveNextEval = now + kHiResEvalPeriodSec;
        consumeGpuChunk(true);
    }
    if (now - a->fpsWindowStart >= 2.0) {
        const double win = now - a->fpsWindowStart;
        a->fps = (double)a->fpsWindowFrames / win;
        if (a->profile || a->adaptiveDynamic) consumeGpuChunk(false);   // flush the partial chunk into the 2 s profile totals
        if (a->profile) {
            const double n = (double)std::max(1, a->pfFrames);
            const int samples = a->pfGpuChunkSamples;
            double gpu[7] = {};
            for (int gi = 0; gi < 7; ++gi) gpu[gi] = samples > 0 ? a->pfGpuChunkSum[gi] / (double)samples : 0.0;
            LogF("profile-live: frames=%d period=%.2fms fps=%.1f | cpu ms/frame: advance=%.3f submit(noPresent)=%.3f presentWait=%.3f loop=%.3f | hud GDI+ redraws=%d (overlay=%d base=%d; %.2f/frame) avgRedrawMs=%.3f amortizedMs=%.3f max=%.3f | gpu ms/frame(n=%d): env=%.3f logs=%.3f fire=%.3f bloom=%.3f comp=%.3f hudOverlay=%.3f total=%.3f | presentMode=%d tearingSupported=%d | render=%dx%d scale=%.3f adaptive=%d",
                 a->pfFrames, win * 1000.0 / n, a->fps, a->pfAdvanceUs / n / 1000.0, a->pfSubmitUs / n / 1000.0, a->pfPresentUs / n / 1000.0, a->pfLoopUs / n / 1000.0,
                 a->pfGdiRedraws, a->pfOverlayRedraws, a->pfBaseRedraws, a->pfGdiRedraws / n, a->pfGdiRedraws ? a->pfGdiUs / (double)a->pfGdiRedraws / 1000.0 : 0.0,
                 a->pfGdiUs / n / 1000.0, a->pfGdiMaxUs / 1000.0,
                 samples, gpu[0], gpu[1], gpu[2], gpu[3], gpu[4], gpu[5], gpu[6], a->renderer->presentMode, (int)a->renderer->tearingSupported,
                 a->renderer->renderWidth(), a->renderer->renderHeight(), a->renderer->liveRenderScale(), (int)a->adaptiveDynamic);
            a->pfAdvanceUs = a->pfSubmitUs = a->pfPresentUs = a->pfLoopUs = a->pfGdiUs = a->pfGdiMaxUs = 0.0;
            a->pfGdiRedraws = a->pfOverlayRedraws = a->pfBaseRedraws = 0;
            a->pfFrames = 0;
            for (double& v : a->pfGpuChunkSum) v = 0.0;
            a->pfGpuChunkSamples = 0;
        }
        a->fpsWindowStart = now;
        a->fpsWindowFrames = 0;
        LogF("heartbeat: t=%.2fs frames=%lld fps=%.1f", now - a->startedAt, a->frames, a->fps);
    LogSessionState(*a->session, "heartbeat");
    }
}

void LogDisplayState(const char* event, const App* a) {
    if (!a || !a->hwnd) return;
    RECT wr{}, cr{};
    GetWindowRect(a->hwnd, &wr);
    GetClientRect(a->hwnd, &cr);
    const LONG_PTR style = GetWindowLongPtrW(a->hwnd, GWL_STYLE);
    const LONG_PTR ex = GetWindowLongPtrW(a->hwnd, GWL_EXSTYLE);
    LogF("display: %s mode=%s fullscreen=%d client=%ldx%ld window=(%ld,%ld)-(%ld,%ld) style=0x%08llX popup=%d caption=%d thickframe=%d topmost=%d foreground=%d t=%.1fms",
         event, a->fullscreen ? "fullscreen-borderless" : "windowed", (int)a->fullscreen,
         (long)cr.right, (long)cr.bottom, (long)wr.left, (long)wr.top, (long)wr.right, (long)wr.bottom,
         (unsigned long long)style, (int)((style & WS_POPUP) != 0), (int)((style & WS_CAPTION) == WS_CAPTION),
         (int)((style & WS_THICKFRAME) != 0), (int)((ex & WS_EX_TOPMOST) != 0),
         (int)(GetForegroundWindow() == a->hwnd), EntryMs());
}

// [shell] Foreground handoff from the topmost splash to the game window.  A
// plain SetForegroundWindow from a process that has just lost its last visible
// window is commonly refused by the Windows foreground lock.  The calling
// thread owns the splash, so it can (a) explicitly allow the handoff while
// still foreground, (b) attach to the current foreground thread's input queue
// for the duration of the call, and (c) bring the shown game window to the top
// and give it keyboard focus.  Called right after the splash is closed, from a
// posted startup message, and once after the first presented live frame.
void ActivateAppWindow(App* a, const char* why) {
    if (!a || !a->hwnd || !IsWindow(a->hwnd)) return;
    HWND hwnd = a->hwnd;
    const DWORD selfThread = GetCurrentThreadId();
    HWND fgBefore = GetForegroundWindow();
    if (fgBefore == hwnd) {
        // Already foreground: just make sure keyboard focus is inside it.
        if (GetFocus() == nullptr) SetFocus(hwnd);
        LogF("focus: %s foreground=1 hwnd=%p fg=%p already=1", why, (void*)hwnd, (void*)fgBefore);
        return;
    }
    const DWORD fgThread = fgBefore ? GetWindowThreadProcessId(fgBefore, nullptr) : 0;
    const bool attached = fgThread != 0 && fgThread != selfThread && AttachThreadInput(fgThread, selfThread, TRUE);
    AllowSetForegroundWindow(ASFW_ANY);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    // Windows foreground lock: a freshly launched process may be refused even
    // after AllowSetForegroundWindow if it no longer owns the foreground (the
    // splash was its last visible window).  Two standard fallbacks:
    //  1) a synthetic ALT key event marks this process as the last input
    //     source, which unlocks SetForegroundWindow;
    //  2) a momentary TOPMOST -> NOTOPMOST flip raises and activates the
    //     window, after which the normal z-order and topmost=0 state are kept.
    if (GetForegroundWindow() != hwnd) {
        keybd_event(VK_MENU, 0, 0, 0);
        keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        SetActiveWindow(hwnd);
        SetFocus(hwnd);
    }
    if (GetForegroundWindow() != hwnd) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetForegroundWindow(hwnd);
        SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
        SetActiveWindow(hwnd);
        SetFocus(hwnd);
        if (GetForegroundWindow() != hwnd) SwitchToThisWindow(hwnd, TRUE);
    }
    if (attached) AttachThreadInput(fgThread, selfThread, FALSE);
    HWND fgAfter = GetForegroundWindow();
    const bool active = fgAfter == hwnd;
    LogF("focus: %s foreground=%d hwnd=%p fg=%p topmost=%d", why, (int)active, (void*)hwnd, (void*)fgAfter,
         (int)((GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0));
}

// F11 / Alt+Enter: flip between borderless fullscreen on the current monitor
// and the saved WS_OVERLAPPEDWINDOW rectangle.  No title-bar controls are
// needed for the default mode; Esc always exits and F11/Alt+Enter gets back
// to a normal desktop window.
void ToggleBorderlessFullscreen(App* a) {
    if (!a || !a->hwnd) return;
    HWND hwnd = a->hwnd;
    if (a->fullscreen) {
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        style &= ~(LONG_PTR)(WS_POPUP | WS_CHILD);
        style |= WS_OVERLAPPEDWINDOW;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        RECT wr = a->windowedRect;
        a->fullscreen = false;
        SetWindowPos(hwnd, HWND_TOP, wr.left, wr.top, wr.right - wr.left, wr.bottom - wr.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        RECT current{};
        if (GetWindowRect(hwnd, &current)) a->windowedRect = current;
        HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        RECT target{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
        if (mon && GetMonitorInfoW(mon, &mi)) target = mi.rcMonitor;
        LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        style &= ~(LONG_PTR)(WS_OVERLAPPEDWINDOW | WS_CHILD);
        style |= WS_POPUP;
        SetWindowLongPtrW(hwnd, GWL_STYLE, style);
        a->fullscreen = true;
        SetWindowPos(hwnd, HWND_TOP, target.left, target.top, target.right - target.left, target.bottom - target.top,
                     SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    LogDisplayState("toggled", a);
    UpdateWindow(hwnd);
}

void OnKeyDown(App* a, WPARAM vk) {
    PhysicsFpEnv();
    GameSession& s = *a->session;
    float ax = 0, az = 0; s.AimPoint(ax, az);
    float yaw = 0, pitch = 0; s.AimAngles(yaw, pitch);
    switch (vk) {
    case VK_ESCAPE:
        PostMessageW(a->hwnd, WM_CLOSE, 0, 0);
        break;
    case VK_LEFT:
        if (s.TurnYaw(-finalgame::kAimStepDeg)) {
            s.AimAngles(yaw, pitch);
            LogF("yaw(left): aimYaw=%.2f pitch=%.2f deg held=%u aim=(%.3f,%.3f) holderPose=(%.4f,%.4f,%.4f)", yaw, pitch, s.HoldId(), ax, az, s.World().logPose(s.HoldId()).position.x, s.World().logPose(s.HoldId()).position.y, s.World().logPose(s.HoldId()).position.z);
        }
        break;
    case VK_RIGHT:
        if (s.TurnYaw(+finalgame::kAimStepDeg)) {
            s.AimAngles(yaw, pitch);
            LogF("yaw(right): aimYaw=%.2f pitch=%.2f deg held=%u aim=(%.3f,%.3f)", yaw, pitch, s.HoldId(), ax, az);
        }
        break;
    case VK_UP:
        if (s.TiltPitch(+finalgame::kAimStepDeg)) {
            s.AimAngles(yaw, pitch);
            LogF("pitch(up): aimYaw=%.2f pitch=%.2f deg held=%u poseQuat=(%.5f,%.5f,%.5f,%.5f)", yaw, pitch, s.HoldId(), s.World().logPose(s.HoldId()).orientation.x, s.World().logPose(s.HoldId()).orientation.y, s.World().logPose(s.HoldId()).orientation.z, s.World().logPose(s.HoldId()).orientation.w);
        }
        break;
    case VK_DOWN:
        if (s.TiltPitch(-finalgame::kAimStepDeg)) {
            s.AimAngles(yaw, pitch);
            LogF("pitch(down): aimYaw=%.2f pitch=%.2f deg held=%u poseQuat=(%.5f,%.5f,%.5f,%.5f)", yaw, pitch, s.HoldId(), s.World().logPose(s.HoldId()).orientation.x, s.World().logPose(s.HoldId()).orientation.y, s.World().logPose(s.HoldId()).orientation.z, s.World().logPose(s.HoldId()).orientation.w);
        }
        break;
    case VK_SPACE:
    case VK_RETURN:
        if (s.IsHolding()) DoRelease(a, true, vk == VK_SPACE ? "space" : "enter");
        else if (s.GetPhase() == Phase::ReadyToIgnite && s.TryIgnite()) {
            float fx = 0, fy = 0, fz = 0; s.FireAnchor(fx, fy, fz);
            LogF("ignite: input=%ls anchor=(%.4f,%.4f,%.4f)", vk == VK_SPACE ? L"space" : L"enter", fx, fy, fz);
            LogSessionState(s, "after ignite");
        } else {
            LogF("ignite refused: phase=%ls placed=%d settled=%d", PhaseName(s.GetPhase()), s.PlacedCount(), s.PlacedSettledCount());
        }
        break;
    case 'R': {
        // [gameplay] R reloads the RIGHT-HAND RACK only: fresh rack-origin
        // logs are re-seated and consumed ones are revived into the rack while
        // the burning hearth, embers, clocks and phase stay exactly as they are.
        const double btBefore = s.BurnTime();
        const RefillReport rr = s.RefillRack();
        LogF("refill: rackSpares=%d reseated=%d recycled=%d keptBurning=%d keptHearth=%d keptHeld=%d ashLeft=%d | phase=%ls bt=%.3f (unchanged=%d) burning=%d ash=%d embers=%.4f held=%u step=%llu",
             rr.rackSpares, rr.reseated, rr.recycled, rr.keptBurning, rr.keptHearth, rr.keptHeld, rr.ashLeft,
             PhaseName(s.GetPhase()), s.BurnTime(), (int)(s.BurnTime() == btBefore), s.BurningCount(), s.ConsumedCount(), s.EmberHeat(), s.HoldId(),
             (unsigned long long)s.World().stepIndex());
        LogSessionState(s, "after refill");
        a->lastPhase = s.GetPhase();
        break;
    }
    case VK_F12:
        SaveInteractiveScreenshot(a);
        break;
    default:
        break;
    }
    RefreshTitle(a);
    InvalidateRect(a->hwnd, nullptr, FALSE);
}

LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        auto* a = static_cast<App*>(cs->lpCreateParams);
        if (a) a->hwnd = hwnd;
        return TRUE;
    }
    auto* a = reinterpret_cast<App*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!a) return DefWindowProcW(hwnd, msg, wParam, lParam);

    switch (msg) {
    case WM_CREATE: {
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int w = std::max<int>(8, rc.right - rc.left), h = std::max<int>(8, rc.bottom - rc.top);
        if (!CreateSurface(a, w, h)) return -1;
        a->lastTick = NowSeconds();
        a->startedAt = a->lastTick;
        a->fpsWindowStart = a->lastTick;
        // [shell] The frame timer is armed only once the window is
        // actually shown (RunInteractive), so the hidden startup window cannot
        // re-enter OnTimer while the splash is being torn down.
        RefreshTitle(a);
        return 0;
    }
    case WM_SIZE: {
        const int w = (int)LOWORD(lParam), h = (int)HIWORD(lParam);
        if (wParam != SIZE_MINIMIZED && w >= 8 && h >= 8 && (w != a->dibW || h != a->dibH)) {
            if (CreateSurface(a, w, h)) {
                // [perf] live: the swap-chain buffers were resized inside CreateSurface;
                // the render loop presents the next frame (no synchronous offscreen render here).
                if (a->live) ApplyAdaptivePolicyForSize(a);   // [hi-res] re-evaluate auto policy for the new native size
                if (!a->live) {
                    RenderFrame(a);
                    InvalidateRect(hwnd, nullptr, FALSE);
                }
            }
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        if (a->live) { EndPaint(hwnd, &ps); return 0; }   // [perf] flip model: no GDI painting
        if (a->haveFrame && a->memDC && a->dib) {
            const double tp0 = NowSeconds();
            BitBlt(hdc, 0, 0, a->dibW, a->dibH, a->memDC, 0, 0, SRCCOPY);
            const double tp1 = NowSeconds();
            if (a->profile) { const double us = (tp1 - tp0) * 1.0e6; a->pfPaintUs += us; a->pfPaintMaxUs = std::max(a->pfPaintMaxUs, us); ++a->pfPaintCount; }
        } else {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            FillRect(hdc, &rc, (HBRUSH)GetStockObject(BLACK_BRUSH));
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wParam == kTimerId) { if (!a->live) OnTimer(a); return 0; }
        break;
    case WM_MOUSEMOVE: {
        PhysicsFpEnv();
        GameSession& s = *a->session;
        ClientToLogical(a, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), a->mouseLx, a->mouseLy);
        a->mouseInside = true;
        a->lastMouseMoveAt = NowSeconds();
        if (!s.IsHolding()) {
            // [gameplay] point-select hover: raycast the visible spare hulls
            RefreshHoverForCurrentCamera(a);
            RefreshTitle(a);
            return 0;
        }
        const float lx = a->mouseLx, ly = a->mouseLy;
        float wx = 0, wz = 0;
        if (!a->renderer->screenToWorldPlane(lx, ly, finalgame::kHoldPlaneY, wx, wz)) return 0;
        const float rawX = wx, rawZ = wz;
        s.SetAimFromPlane(wx, wz);
        float ax = 0, az = 0; s.AimPoint(ax, az);
        const double now = NowSeconds();
        if (now - a->lastMoveLog > 0.20 || std::fabs(ax - a->loggedAimX) + std::fabs(az - a->loggedAimZ) > 0.20f) {
            a->lastMoveLog = now; a->loggedAimX = ax; a->loggedAimZ = az;
            const auto hp = s.World().logPose(s.HoldId());
            LogF("aim(mouse): ptr=(%.1f,%.1f) rayPlaneHit=(%.4f,%.4f) clampedAim=(%.4f,%.4f) heldPos=(%.4f,%.4f,%.4f) inWorld=%d", lx, ly, rawX, rawZ, ax, az, hp.position.x, hp.position.y, hp.position.z, (int)hp.inWorld);
        }
        RefreshTitle(a);
        return 0;
    }
    case WM_LBUTTONDOWN: {
        float lx = 0.0f, ly = 0.0f;
        ClientToLogical(a, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), lx, ly);
        HandleLeftClick(a, lx, ly);
        RefreshTitle(a);
        return 0;
    }
    case WM_RBUTTONDOWN: {
        if (a->session->IsHolding()) { DoRelease(a, false, "right-click-drop"); RefreshTitle(a); }
        return 0;
    }
    case WM_KEYDOWN: {
        // [shell] F11 toggles borderless fullscreen <-> windowed.  Alt+Enter
        // usually arrives as WM_SYSKEYDOWN (handled below); also accept the plain
        // WM_KEYDOWN form some injected-input paths produce.
        if (wParam == VK_F11) {
            if ((lParam & (1LL << 30)) == 0) ToggleBorderlessFullscreen(a);
            return 0;
        }
        if (wParam == VK_RETURN && (GetKeyState(VK_MENU) & 0x8000)) {
            if ((lParam & (1LL << 30)) == 0) ToggleBorderlessFullscreen(a);
            return 0;
        }
        OnKeyDown(a, wParam);
        return 0;
    }
    case WM_SYSKEYDOWN: {
        if (wParam == VK_RETURN && (lParam & (1LL << 29))) {   // Alt+Enter: context bit 29
            if ((lParam & (1LL << 30)) == 0) ToggleBorderlessFullscreen(a);
            return 0;
        }
        break;
    }
    case WM_SETCURSOR:
        if (LOWORD(lParam) == HTCLIENT) { UpdateCursorForPosition(a, hwnd); return TRUE; }
        break;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_APP + 0x51:
        ActivateAppWindow(a, "posted-startup");   // [shell] one-shot foreground re-assert after ShowWindow
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, kTimerId);
        ReleaseSurface(a);
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

int RunInteractive(App* a, SplashScreen* splash, firelight::startup::ProgressSink* progress) {
    a->profile = (std::getenv("FIRELIGHT_PROFILE") != nullptr);
    auto report = [&](float fraction, const wchar_t* status, const wchar_t* detail) {
        if (progress) progress->OnProgress(fraction, status, detail);
    };
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc)) {
        LogF("RegisterClassExW failed: %lu", GetLastError());
        if (splash) ShowStartupError(splash, i18n::T(i18n::StrId::ErrRegisterWindow));
        return 3;
    }

    // ---- [shell] display mode ----------------------------------------
    // Default: a borderless WS_POPUP window covering the primary monitor's
    // rcMonitor (not merely the work area), no title bar, no WS_EX_TOPMOST.
    // `--windowed [WxH]` / explicit --width/--height select a normal resizable
    // window with a title bar.  The windowed size is fitted to the work area
    // exactly as before so small desktops and deterministic tests still work.
    RECT work{ 0, 0, 1920, 1080 };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    if (work.right - work.left < 320 || work.bottom - work.top < 240) work = { 0, 0, 1920, 1080 };
    const int workW = std::max(640, (int)(work.right - work.left));
    const int workH = std::max(480, (int)(work.bottom - work.top));
    int windowedClientW = a->opt.width > 0 ? a->opt.width : 1440;
    int windowedClientH = a->opt.height > 0 ? a->opt.height : 810;
    const int maxClientW = std::max(320, workW - 48);
    const int maxClientH = std::max(240, workH - 96);
    if (windowedClientW > maxClientW || windowedClientH > maxClientH) {
        const double k = std::min((double)maxClientW / windowedClientW, (double)maxClientH / windowedClientH);
        windowedClientW = std::max(320, (int)(windowedClientW * k));
        windowedClientH = std::max(240, (int)(windowedClientH * k));
    }
    RECT wwr{ 0, 0, windowedClientW, windowedClientH };
    AdjustWindowRectEx(&wwr, WS_OVERLAPPEDWINDOW, FALSE, 0);
    const int windowedOuterW = wwr.right - wwr.left, windowedOuterH = wwr.bottom - wwr.top;
    const int windowedX = work.left + std::max(0, (workW - windowedOuterW) / 2);
    const int windowedY = work.top + std::max(0, (workH - windowedOuterH) / 2);
    a->windowedClientW = windowedClientW;
    a->windowedClientH = windowedClientH;
    a->windowedRect = { windowedX, windowedY, windowedX + windowedOuterW, windowedY + windowedOuterH };

    RECT primary{ 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    {
        POINT origin{ 0, 0 };
        HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && GetMonitorInfoW(mon, &mi)) primary = mi.rcMonitor;
    }
    const int primaryW = primary.right - primary.left, primaryH = primary.bottom - primary.top;
    const bool startFullscreen = a->opt.fullscreen;
    a->fullscreen = startFullscreen;
    int clientW, clientH, winX, winY, winW, winH;
    DWORD mainStyle;
    DWORD mainExStyle;
    if (startFullscreen) {
        clientW = primaryW; clientH = primaryH;
        winX = primary.left; winY = primary.top; winW = primaryW; winH = primaryH;
        mainStyle = WS_POPUP;
        mainExStyle = WS_EX_APPWINDOW;
    } else {
        clientW = a->windowedClientW; clientH = a->windowedClientH;
        winX = a->windowedRect.left; winY = a->windowedRect.top;
        winW = a->windowedRect.right - a->windowedRect.left; winH = a->windowedRect.bottom - a->windowedRect.top;
        mainStyle = WS_OVERLAPPEDWINDOW;
        mainExStyle = 0;
    }

    float crx = 1, cry = 0, crz = 0;
    // [hi-res adaptive rendering] resolve the live render-scale policy for the
    // initial native surface.  No flag: automatic dynamic only at >= 2560x1440
    // pixels (1440x810 stays native).  --render-scale fixed:F -> fixed at any
    // size; dynamic[:MIN[:MAX]] -> forced dynamic (tests) at any size.
    {
        const bool forced = a->opt.renderScaleSet && a->opt.renderScaleDynamic;
        const bool autoPol = !a->opt.renderScaleSet && HiResAutoEligible(clientW, clientH);
        a->adaptiveDynamic = forced || autoPol;
        a->adaptiveFloor = forced ? a->opt.renderScaleMin : kHiResDefaultFloor;
        a->adaptiveCeil = forced ? a->opt.renderScaleMax : kHiResDefaultCeil;
        a->adaptiveScale = a->adaptiveDynamic ? std::clamp(HiResInitialAutoScale(clientW, clientH), a->adaptiveFloor, a->adaptiveCeil)
                          : (a->opt.renderScaleSet && !a->opt.renderScaleDynamic ? a->opt.renderScale : 1.0f);
    }
    a->renderer = std::make_unique<FinalRenderer>();
    try {
        FinalRendererConfig cfg;
        cfg.objPath = a->paths.obj; cfg.splitwoodDir = a->paths.splitwoodDir; cfg.shaderPath = a->paths.shader;
        cfg.charPath = a->paths.charTex; cfg.ashPath = a->paths.ashTex;
        cfg.width = clientW; cfg.height = clientH;
        cfg.forceWarp = a->opt.forceWarp;
        cfg.progress = progress;   // [shell] UI progress + async HLSL compile
        cfg.sharpenStrength = a->opt.renderSharpen;
        // GPU timing queries are needed by the adaptive controller; when no
        // fixed override was given also arm them for windowed starts because a
        // later F11 fullscreen toggle may enable the automatic policy.
        cfg.enableGpuTiming = a->adaptiveDynamic || !a->opt.renderScaleSet;
        a->renderer->init(a->wic.Get(), cfg);
        a->renderer->uncapped = a->opt.uncapped;
        a->renderer->setLiveRenderScale(a->adaptiveScale);
        a->renderer->setLiveAdaptiveComposite(a->adaptiveDynamic);
        LogA(a->renderer->initLog);
        LogF("fp env after renderer init: mxcsr=0x%04X controlfp=0x%04X", (unsigned)_mm_getcsr(), (unsigned)_controlfp(0, 0));
        PhysicsFpEnv();
        LogF("renderer ready: backend=%s software=%d forced=%d gpu=%s initMs=%.1f triangles/bodies=%d groups=%d", a->renderer->softwareRenderer ? "warp" : "hardware", (int)a->renderer->softwareRenderer, (int)a->renderer->softwareForced, a->renderer->gpuName.c_str(), a->renderer->initMs, a->renderer->meshTriangles, a->renderer->groupCount);
        LogF("render resolution policy: native=%dx%d mode=%s initialScale=%.3f internalRequested=%dx%d floor=%.3f ceil=%.3f targetGpuMs=%.1f downGpuMs=%.1f upGpuMs=%.1f upEvals=%d lockoutSec=%.1f sharpen=%.2f",
             clientW, clientH,
             a->adaptiveDynamic ? (a->opt.renderScaleSet && a->opt.renderScaleDynamic ? "adaptive-forced" : "adaptive-auto")
                                : (a->adaptiveScale < 0.9999f ? "fixed" : "native"),
             a->adaptiveScale,
             std::max(1, (int)std::lround((double)clientW * (double)a->adaptiveScale)),
             std::max(1, (int)std::lround((double)clientH * (double)a->adaptiveScale)),
             a->adaptiveFloor, a->adaptiveCeil, kHiResTargetGpuMs, kHiResDownGpuMs, kHiResUpGpuMs, kHiResUpEvals, kHiResUpLockoutSec, a->opt.renderSharpen);
        a->renderer->cameraRight(crx, cry, crz);
        float ex = 0, ey = 0, ez = 0; a->renderer->cameraEye(ex, ey, ez);
        LogF("camera(world): eye=(%.4f,%.4f,%.4f) right=(%.5f,%.3f,%.5f) holdPlaneY=%.3f", ex, ey, ez, crx, cry, crz, finalgame::kHoldPlaneY);
    } catch (const std::exception& e) {
        LogF("renderer init FAILED: %s", e.what());
        wchar_t msg[4096] = {};
        swprintf_s(msg, i18n::T(i18n::StrId::ErrDirect3DInit), WidenUtf8(e.what()).c_str());
        ShowStartupError(splash, msg);
        return 5;
    }
    report(0.892f, i18n::T(i18n::StrId::ProgPreparingInterface), i18n::T(i18n::StrId::ProgFontsAndHintsDetail));
    a->hud = std::make_unique<Hud>();
    if (!a->hud->Valid()) {
        LogF("GDI+ HUD fonts unavailable");
        ShowStartupError(splash, i18n::T(i18n::StrId::ErrInterfaceFonts));
        return 6;
    }
    report(0.902f, i18n::T(i18n::StrId::ProgArrangingLogs), i18n::T(i18n::StrId::ProgJoltWorldDetail));
    a->session = std::make_unique<GameSession>();
    a->session->SetSeed(a->opt.seed);
    a->session->SetCameraRight(crx, cry, crz);
    report(0.924f, i18n::T(i18n::StrId::ProgSettlingLogs), i18n::T(i18n::StrId::ProgSettlingDetail));
    {
        const double t0 = NowSeconds();
        const bool ok = a->session->SettleAll(800);
        LogF("session ready: JoltPhysics world valid=%d logs=%zu initialSettle=%d steps=%llu asleep=%d in %.0f ms", (int)a->session->World().valid(), a->session->World().logCount(), (int)ok,
             (unsigned long long)a->session->World().stepIndex(), a->session->AsleepCount(), (NowSeconds() - t0) * 1000.0);
        LogSessionState(*a->session, "initial");
    }
    a->lastPhase = a->session->GetPhase();
    ComputeRackRect(a);
    LogF("rack logical rect: [%.1f,%.1f .. %.1f,%.1f]", a->rackRect[0], a->rackRect[1], a->rackRect[2], a->rackRect[3]);
    report(0.966f, i18n::T(i18n::StrId::ProgCheckingScene), i18n::T(i18n::StrId::ProgWorldCameraDetail));

    // Minimum time on screen so a warm start never flashes the splash; all
    // waiting is message-driven, so close requests and paints are handled.
    if (splash && splash->IsOpen()) {
        const double deadline = splash->shownAtSeconds() + 0.8;
        const double remainMs = (deadline - NowSeconds()) * 1000.0;
        if (remainMs > 0.0) {
            LogF("splash: minimum dwell wait t=%.1fms remainingMs=%.1f", EntryMs(), remainMs);
            splash->WaitUntil(deadline);
        }
        LogF("splash: minimum dwell reached t=%.1fms visibleMs=%.1f", EntryMs(), (NowSeconds() - splash->shownAtSeconds()) * 1000.0);
    }

    report(0.978f, i18n::T(i18n::StrId::ProgAlmostReady), i18n::T(i18n::StrId::ProgSettingUpWindowDetail));
    HWND hwnd = CreateWindowExW(mainExStyle, kWindowClass, L"Firelight", mainStyle,
                                winX, winY, winW, winH, nullptr, nullptr, GetModuleHandleW(nullptr), a);
    if (!hwnd) {
        const DWORD e = GetLastError();
        LogF("CreateWindowExW failed: %lu", e);
        ShowStartupError(splash, i18n::T(i18n::StrId::ErrCreateMainWindow));
        return 4;
    }
    LogF("window ready: mode=%s borderless=%d topmost=0 client=%dx%d window=%dx%d at (%d,%d) primaryMonitor=%dx%d workArea=%dx%d",
         startFullscreen ? "fullscreen-borderless" : "windowed", (int)startFullscreen, clientW, clientH, winW, winH, winX, winY, primaryW, primaryH, workW, workH);
    LogDisplayState("created", a);
    report(0.990f, i18n::T(i18n::StrId::ProgLightingScreen), i18n::T(i18n::StrId::ProgToFireplaceDetail));
    report(1.0f, i18n::T(i18n::StrId::ProgReady), i18n::T(i18n::StrId::ProgFireWaitingDetail));

    // [shell] The splash is destroyed BEFORE the game window is shown.  While
    // this process still owns the foreground (topmost splash), explicitly
    // allow the foreground lock to be handed to the game window that follows.
    AllowSetForegroundWindow(ASFW_ANY);
    if (splash && (splash->IsOpen() || splash->shownAtSeconds() > 0.0)) {
        const double visibleMs = (NowSeconds() - splash->shownAtSeconds()) * 1000.0;
        splash->Close();
        LogF("splash: closed t=%.1fms visibleMs=%.1f", EntryMs(), visibleMs);
    }
    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    if (startFullscreen) SetWindowPos(hwnd, HWND_TOP, winX, winY, winW, winH, SWP_SHOWWINDOW);
    ActivateAppWindow(a, "after-show");
    LogF("window shown: t=%.1fms", EntryMs());
    LogDisplayState("shown", a);
    PostMessageW(hwnd, WM_APP + 0x51, 0, 0);   // one-shot re-assert from the message pump
    SetTimer(hwnd, kTimerId, kTimerMs, nullptr);

    // [perf] Switch the live window to the DXGI flip-model + cached-HUD-layer path when
    // available; fall back to the original WM_TIMER + readback + GDI+ + BitBlt host otherwise.
    if (a->renderer->initLive(hwnd)) {
        a->live = true;
        KillTimer(hwnd, kTimerId);
        LogA("live swapchain: created (DXGI flip-model, B8G8R8A8, 2 buffers)");
        LogF("live presentation: DXGI flip-model swapchain 2 buffers, cached GDI+ HUD layer, uncapped=%d tearingSupported=%d",
             (int)a->opt.uncapped, (int)a->renderer->tearingSupported);
        a->lastTick = NowSeconds();
        a->startedAt = a->lastTick;
        a->fpsWindowStart = a->lastTick;
        a->fpsWindowFrames = 0;
        a->adaptiveNextEval = a->lastTick + kHiResEvalPeriodSec;   // [hi-res] controller / GPU chunk cadence
        a->adaptiveLockoutUntil = a->lastTick + kHiResUpLockoutSec;
        bool running = true;
        while (running) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                if (msg.message == WM_QUIT) { running = false; break; }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (!running) break;
            if (!IsWindow(hwnd)) break;
            if (IsIconic(hwnd)) { Sleep(8); a->lastTick = NowSeconds(); continue; }
            TickLive(a);
        }
    } else {
        const size_t lp = a->renderer->initLog.rfind("[live]");
        const std::string why = lp == std::string::npos ? std::string("unknown") : a->renderer->initLog.substr(lp);
        LogF("live presentation unavailable (%s): using original WM_TIMER + readback + GDI+ + BitBlt path", why.c_str());
        MSG msg{};
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    LogF("exit: frames=%lld", a->frames);
    return 0;
}

void UsageToLog() {
    LogA("Firelight.exe [options]  (v0.4: portable single-file build; borderless-fullscreen GUI shell with startup splash; arched wood niche with three timber shelves and 12 pickable spares, R reloads the rack; per-log mass-sized burn with shared 32 s collapse waves; soft-ash landing; fire-root emission budget; refuel, rekindle; collider-synchronized shrink; contact-rooted char, fused ember bed and masonry)");
    LogA("  Live game (default): Win32 window + D3D11 (hardware GPU, else WARP software) + Jolt CPU physics + GDI+ HUD");
    LogA("    --fullscreen            default: borderless WS_POPUP fullscreen on the primary monitor (no title bar, not topmost)");
    LogA("    --windowed [WxH]        normal resizable window with title bar (client default 1440x810, fitted to the work area)");
    LogA("    --width N --height N    capture/output size; in the live GUI this also selects windowed mode with the given client size");
    LogA("    --no-splash             skip the startup splash (useful for automation/diagnostics)");
    LogA("    --uncapped              live only: uncapped presentation (tearing allowed) instead of 60 Hz vsync");
    LogA("    --render-scale SPEC     [hi-res] internal 3D scale: fixed:F (0.25..1.0), dynamic[:MIN[:MAX]] or native; output and HUD always stay native");
    LogA("                            default: automatic dynamic only on surfaces >= 2560x1440 pixels (60 fps GPU budget, floor 0.25); 1440x810 stays native; captures stay native unless fixed:F");
    LogA("    --render-sharpen F      [hi-res] light unsharp strength 0..1 (default 0.30) applied to the scene when the 3D target is upscaled; 0 = pure bilinear");
    LogA("    --f12 <png>             F12 screenshot path (default <asset-root>/captures/f12.png; embedded asset-root is the LocalAppData cache dir)");
    LogA("    --seed F --exposure F --ember F --relief F");
    LogA("    --log <file>            write diagnostics to a text file");
    LogA("    --software-render       force the D3D11 WARP software rasterizer (same as FIRELIGHT_FORCE_WARP=1)");
    LogA("    --lang auto|ru|en       UI language for splash, HUD, progress and startup errors (default auto: Windows user UI language; Russian -> ru, anything else -> en)");
    LogA("    env FIRELIGHT_LANG=auto|ru|en  test/QA UI language override when --lang is auto/absent (explicit --lang ru|en wins)");
    LogA("    --diagnose              verify embedded assets + print backend policy, report to --log/stdout, exit (no D3D init)");
    LogA("    --jitter-audit <csv>    [jitter audit / mass-sized burn] deterministic scripted-burn sleep/motion audit to the last log's mass-sized burnout (no D3D, no window): one CSV row per fixed 1/60 s step + 'jitter-audit summary:' in --log");
    LogA("    env FIRELIGHT_BURN_SCALE=F  test/capture acceleration of the combustion clock (default 1.0; physics dt unchanged)");
    LogA("  Controls (live):");
    LogA("    Hover a spare in the right-hand rack = it is highlighted (live hull raycast through the active camera)");
    LogA("    LMB on a rack spare = take THAT pointed log (body leaves Jolt; +-10 deg seeded yaw jitter); any of the spares can be chosen");
    LogA("    mouse = move the held log in the horizontal hold plane y=0.30 m (left/right + forward/back)");
    LogA("    ArrowLeft / ArrowRight = yaw about world +Y, 8 deg per press; ArrowUp / ArrowDown = pitch about the camera-right axis, 8 deg, clamped +-65 deg");
    LogA("    LMB / Space / Enter = throw the held log (velocity along its pointing direction + upward arc, real tumble, gravity, contacts, sleep)");
    LogA("    RMB while holding = put down (zero velocity)");
    LogA("    3 rack logs at rest inside the hearth -> ReadyToIgnite; Space / Enter / LMB (outside the rack) = ignite -> Burning");
    LogA("    Each log burns for its own mass-sized duration: 600 s for the 0.80 kg reference piece;");
    LogA("    shipped logs span 6:04 (kindling) .. 13:44 (half-split birch), so they finish one by one.");
    LogA("    The rack stays pickable while Burning and BurnedOut: throw a spare into the hearth to feed");
    LogA("    the fire (that piece adds its own bornAt + duration horizon; heat from real contacts).");
    LogA("    Consumed logs become ash/embers in place and never burn again.  BurnedOut with warm embers:");
    LogA("    throw a fresh log onto the ember bed to rekindle (combustion clock continues, not reset).");
    LogA("    BurnedOut with cold embers: R reloads the rack, then lay 3 fresh logs in the hearth and ignite them again (old ash stays ash).");
    LogA("    R = reload the RIGHT-HAND RACK only: untouched spares are re-stacked, spent rack logs are recycled into fresh logs");
    LogA("        (coldest ash first) until 12 spares are back; burning logs, embers, hearth logs and all clocks are NOT reset");
    LogA("    F11 or Alt+Enter = toggle borderless fullscreen <-> windowed; window defaults to borderless fullscreen");
    LogA("    F12 = save screenshot, Esc = quit");
    LogA("  Deterministic offscreen capture:");
    LogA("    --capture <png> --state empty|held|flight|ready|burning|burned|refuel|rekindle [--burn-time T] [--width W --height H] [--seed F]");
    LogA("    --burn-time T   combustion-clock seconds, 0..1800 (burning default 2.5, burned runs to BurnedOut when the last initial log is consumed: ~792 s for the scripted seed-7 batch)");
    LogA("    --state burned --burn-time T beyond that: keep cooling the ember bed for T - burnClock seconds (e.g. 980 = +188 s)");
    LogA("    --state refuel   add a spare log at --refuel-at (default 540 s), stop at --burn-time (default 620 s, still Burning)");
    LogA("    --state rekindle burn out, then add a spare log onto the hot embers; stop at --burn-time (default +30 s after rekindle)");
    LogA("    --state held|flight extras: --aim-x X --aim-z Z --aim-yaw DEG --aim-pitch DEG [--flight-steps N]");
    LogA("  Portability / backends:");
    LogA("    All shaders, models and textures are embedded in this exe and unpacked to %LOCALAPPDATA%\\Firelight\\cache\\<pack-hash>");
    LogA("    (temp fallback if LocalAppData is unavailable). Nothing is written next to the exe. No external DLLs beyond Windows.");
    LogA("    FIRELIGHT_ASSET_DIR=<dir>  explicit unpacked/modded asset root (layout: src\\*.hlsl, assets\\splitwood\\models, assets\\log_model).");
    LogA("    FIRELIGHT_CACHE_ROOT=<dir>  override the cache root for QA (cache goes to <dir>\\Firelight\\cache\\<pack-hash>).");
    LogA("    Rendering: hardware D3D11 GPU is tried first; on failure the app automatically falls back to WARP software rendering.");
    LogA("    Physics: JoltPhysics 5.3.0 static CPU solver, always active. Physics never runs on the GPU.");
    LogA("    WARP software rendering is slow and is intended for compatibility and testing, not smooth play.");
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    g_entrySeconds = NowSeconds();
    SetProcessDPIAware();

    int argc = 0;
    wchar_t** argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    Options opt;
    std::wstring parseError;
    bool parsed = false;
    if (argv) {
        parsed = ParseOptions(argc, argv, opt, parseError);
        LocalFree(argv);
    } else {
        parseError = L"CommandLineToArgvW failed";
    }
    if (!opt.logPath.empty()) g_logFile.open(opt.logPath, std::ios::out | std::ios::trunc);
    if (!parsed) { LogF("argument error: %s", Narrow(parseError).c_str()); return 2; }
    // [i18n] Select and log the process language before anything user-visible
    // (splash, progress lines, HUD, error dialogs) is created.
    SelectAndLogLanguage(opt.langRequest);
    if (opt.help) { UsageToLog(); return 0; }

    // [shell] COM + GDI+ come up first (a few milliseconds) so the splash
    // can be shown BEFORE the 94 MB embedded archive is verified/extracted, and
    // long before D3D, textures, shader compile or the Jolt world.  The same
    // runtime is then used by the HUD and WIC.  Pure headless paths skip it.
    const bool graphicsNeeded = opt.jitterAuditPath.empty() && !opt.diagnose;
    GraphicsRuntime graphics;
    if (graphicsNeeded && !graphics.Init()) {
        LogF("startup graphics runtime (COM/GDI+) failed t=%.1fms", EntryMs());
        return 1;
    }

    // Only the interactive GUI gets the splash. --capture, --diagnose,
    // --jitter-audit, --help and --no-splash never create its window.
    const bool wantSplash = opt.splash && opt.capturePath.empty() && !opt.diagnose && opt.jitterAuditPath.empty();
    std::unique_ptr<SplashScreen> splash;
    SplashProgressSink progressSink;
    if (wantSplash) {
        auto candidate = std::make_unique<SplashScreen>();
        LogF("splash: creating window t=%.1fms", EntryMs());
        if (candidate->Create()) {
            splash = std::move(candidate);
            progressSink.splash = splash.get();
            LogF("splash: shown at t=%.1fms window=%dx%d at (%d,%d) topmost=1 background=%s",
                 EntryMs(), splash->width(), splash->height(), splash->x(), splash->y(),
                 splash->backgroundDecoded() ? "embedded-jpeg-201" : "solid-gradient-fallback");
            LogF("splash: create timings %s", Narrow(splash->timing()).c_str());
            progressSink.OnProgress(0.003f, i18n::T(i18n::StrId::SplashDefaultStatus), i18n::T(i18n::StrId::ProgCheckingBuiltin));
        } else {
            LogF("splash: create FAILED t=%.1fms error=\"%s\"; continuing without splash",
                 EntryMs(), Narrow(candidate->lastError()).c_str());
        }
    } else {
        LogF("splash: disabled (headless capture/diagnose/jitter, --help, or --no-splash) t=%.1fms", EntryMs());
    }
    firelight::startup::ProgressSink* progress = splash ? static_cast<firelight::startup::ProgressSink*>(&progressSink) : nullptr;

    // ---- [portable] embedded runtime assets + static backend diagnostics ----
    // The renderer only ever receives paths inside the verified cache directory
    // (or the explicit FIRELIGHT_ASSET_DIR tree).  Progress callbacks repaint and
    // pump the splash throughout verification/extraction.
    const firelight::embedded::AssetPrepareResult assets = firelight::embedded::PrepareEmbeddedAssets(progress);
    const firelight::diag::BackendDiag backend = firelight::diag::DescribeBackend();
    const std::string backendText = firelight::diag::BackendReport(backend);
    std::string assetText;
    {
        const std::string mode = Narrow(assets.mode), sha = Narrow(assets.packSha256), state = Narrow(assets.cacheState);
        char buf[2048];
        snprintf(buf, sizeof(buf), "assets: mode=%s packSha256=%s files=%u payloadBytes=%llu cacheState=%s cacheReused=%d extracted=%d elapsedMs=%.1f",
                 mode.c_str(), sha.c_str(), assets.fileCount, assets.totalBytes, state.c_str(), (int)assets.cacheReused, (int)assets.extracted, assets.elapsedMs);
        assetText = buf; assetText += "\n";
        if (assets.ok) {
            const std::string root = Narrow(assets.assetRoot), base = Narrow(assets.cacheBase), cdir = Narrow(assets.cacheDir);
            snprintf(buf, sizeof(buf), "assets: root=%s cacheBase=%s cacheDir=%s override=%d", root.c_str(), base.c_str(), cdir.c_str(), (int)assets.overrideMode);
            assetText += buf; assetText += "\n";
            if (!assets.overrideMode) assetText += "assets: embedded single-file pack verified and available (no runtime asset files are read from beside the exe)\n";
        } else {
            assetText += "assets: FATAL " + Narrow(assets.failureReason) + "\n";
        }
    }
    LogA(assetText.substr(0, assetText.size() - 1));
    LogA(backendText);
    if (opt.diagnose) { EchoDiagnostics(assetText); EchoDiagnostics(backendText + "\n"); }
    if (!assets.ok) {
        LogA("FATAL: embedded runtime assets unavailable; D3D11 renderer not started; exit code 7.");
        if (splash) {
            ShowStartupError(splash.get(), assets.failureReason + i18n::T(i18n::StrId::ErrAssetsSplashSuffix));
        } else if (opt.logPath.empty() && !opt.diagnose) {
            MessageBoxW(nullptr, (assets.failureReason + i18n::T(i18n::StrId::ErrAssetsNoSplashSuffix)).c_str(),
                        i18n::T(i18n::StrId::ErrorDialogTitle), MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
        }
        if (splash && splash->IsOpen()) {
            const double visibleMs = (NowSeconds() - splash->shownAtSeconds()) * 1000.0;
            splash->Close();
            LogF("splash: closed after error t=%.1fms visibleMs=%.1f", EntryMs(), visibleMs);
        }
        LogF("exit code 7");
        return 7;
    }
    if (opt.diagnose) {
        const std::string diag = "diagnose: PASS assets=" + std::to_string(assets.fileCount) + " files " + std::to_string(assets.totalBytes) + " bytes mode=" + Narrow(assets.mode) + " cacheState=" + Narrow(assets.cacheState) + " physics-backend=" + backend.physicsBackend + " render-policy=" + backend.renderPolicy + " warp_forced=" + (opt.forceWarp ? "1" : "0");
        LogA(diag);
        EchoDiagnostics(diag + "\n");
        return 0;
    }
    if (!opt.jitterAuditPath.empty()) {
        // [jitter audit] deterministic no-render audit of the staged burn collapse
        PhysicsFpEnv();
        const int auditRc = RunJitterAudit(opt);
        LogF("exit code %d", auditRc);
        return auditRc;
    }
    if (progress) {
        progressSink.OnProgress(0.100f, i18n::T(i18n::StrId::ProgResourcesReady),
                                i18n::T(assets.extracted ? i18n::StrId::ProgFilesVerifiedDetail : i18n::StrId::ProgCachedVerifiedDetail));
    }

    int exitCode = 1;
    {
        Paths paths = ResolvePaths(assets.assetRoot);
        Options options = opt;
        if (options.f12Path.empty()) options.f12Path = paths.projectDir / L"captures" / L"f12.png";
        LogF("paths: project=%s obj=%s shader=%s splitwood=%s", Narrow(paths.projectDir.wstring()).c_str(), Narrow(paths.obj.wstring()).c_str(), Narrow(paths.shader.wstring()).c_str(), Narrow(paths.splitwoodDir.wstring()).c_str());
        bool missing = false;
        for (const fs::path& p : { paths.obj, paths.shader, paths.charTex, paths.ashTex, paths.splitwoodDir / L"splitwood.mtl" }) {
            if (!fs::exists(p)) { LogF("missing asset: %s", Narrow(p.wstring()).c_str()); missing = true; }
        }
        if (missing) {
            exitCode = 7;
            if (splash) ShowStartupError(splash.get(), i18n::T(i18n::StrId::ErrMissingResources));
        }
        else {
            if (progress) progressSink.OnProgress(0.104f, i18n::T(i18n::StrId::ProgCheckingGraphics), i18n::T(i18n::StrId::ProgWicDetail));
            ComPtr<IWICImagingFactory> wic;
            HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
            if (FAILED(hr)) {
                LogF("CoCreateInstance(WIC) failed 0x%08X", (unsigned)hr);
                exitCode = 8;
                if (splash) ShowStartupError(splash.get(), i18n::T(i18n::StrId::ErrWindowsImagingComponent));
            }
            else {
                try {
                    if (!options.capturePath.empty()) {
                        exitCode = RunCapture(options, wic.Get(), paths);
                    } else {
                        auto app = std::make_unique<App>();
                        app->opt = options;
                        app->paths = paths;
                        app->wic = wic;
                        exitCode = RunInteractive(app.get(), splash.get(), progress);
                    }
                } catch (const std::exception& e) {
                    LogF("FATAL exception: %s", e.what());
                    exitCode = 99;
                    if (splash) {
                        wchar_t msg[4096] = {};
                        swprintf_s(msg, i18n::T(i18n::StrId::ErrUnexpectedWithDetail), WidenUtf8(e.what()).c_str());
                        ShowStartupError(splash.get(), msg);
                    }
                } catch (...) {
                    LogF("FATAL unknown exception");
                    exitCode = 98;
                    if (splash) ShowStartupError(splash.get(), i18n::T(i18n::StrId::ErrUnexpected));
                }
            }
        }
    }
    // Error paths return from RunInteractive while the splash is still up (the
    // error message was shown above).  Close it explicitly so the log carries
    // the same visible-duration record as the normal startup transition.
    if (splash && splash->IsOpen()) {
        const double visibleMs = (NowSeconds() - splash->shownAtSeconds()) * 1000.0;
        splash->Close();
        LogF("splash: closed after error t=%.1fms visibleMs=%.1f", EntryMs(), visibleMs);
    }
    LogF("exit code %d", exitCode);
    return exitCode;
}

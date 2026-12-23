#pragma once

// [shell] GDI+ startup splash.  It is deliberately independent of
// Direct3D, WIC, the embedded asset pack and the renderer: it owns one plain
// Win32 popup and a 32-bit DIB, and its only asset is a small JPEG in RCDATA.
//
// The UI thread may block in synchronous work (file extraction, texture
// decoding, Jolt settle, shader compilation).  Progress calls repaint
// immediately and pump queued window messages; the renderer's long HLSL
// compile runs on a worker and posts its progress to this window.

#include "startup_progress.h"
#include "i18n.h"

#include <windows.h>

#include <array>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

struct GdiplusStartupOutput;
namespace Gdiplus { class Bitmap; }

class SplashScreen final : public firelight::startup::ProgressSink {
public:
    static constexpr UINT kProgressMessage = WM_APP + 0x51;
    static constexpr wchar_t kWindowClass[] = L"FirelightSplash";
    static constexpr int kBackgroundResourceId = 201;

    SplashScreen();
    ~SplashScreen() override;
    SplashScreen(const SplashScreen&) = delete;
    SplashScreen& operator=(const SplashScreen&) = delete;

    // Creates the topmost borderless window on the primary monitor, shows it
    // and paints the first frame.  GDI+ and COM must already be initialized.
    bool Create();
    // Destroys the splash window and releases its GDI+/GDI resources.  Does not
    // post WM_QUIT; the main game loop is independent.
    void Close();
    bool IsOpen() const { return hwnd_ != nullptr && IsWindow(hwnd_); }

    HWND hwnd() const { return hwnd_; }
    int x() const { return rect_.left; }
    int y() const { return rect_.top; }
    int width() const { return rect_.right - rect_.left; }
    int height() const { return rect_.bottom - rect_.top; }
    double shownAtSeconds() const { return shownAt_; }
    double closedAtSeconds() const { return closedAt_; }
    const std::wstring& lastError() const { return lastError_; }
    const std::wstring& timing() const { return timing_; }
    bool backgroundDecoded() const { return bgImage_ != nullptr; }

    // Thread-safe.  UI-thread calls repaint synchronously; worker calls coalesce
    // to the latest state and post kProgressMessage for the UI message pump.
    void OnProgress(float fraction, const wchar_t* status, const wchar_t* detail) override;
    void SetError(const wchar_t* headline, const wchar_t* detail = nullptr);

    // Drag the pending update onto the UI thread and pump queued messages.
    void Pump();
    // Pump messages (including paint/progress) until deadlineSeconds (QPC clock)
    // or until the splash is closed.  Used for the minimum visible dwell.
    void WaitUntil(double deadlineSeconds);

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);

    bool CreateSurfaces();
    void ReleaseSurfaces();
    void BuildStaticBackdrop();
    void RenderStaticForeground();
    void RenderDynamicGdi();
    void RenderNow();
    void ConsumePendingOnUi();
    void PumpQueueNoWait();
    void ShutdownWindow();
    void SetLastError(const std::wstring& text);

    HWND hwnd_ = nullptr;
    DWORD uiThreadId_ = 0;
    RECT rect_{};
    double shownAt_ = 0.0;
    double closedAt_ = 0.0;
    std::wstring lastError_;
    std::wstring timing_;
    double backdropDesignMs_ = 0.0;
    double backdropStretchMs_ = 0.0;

    HDC memDC_ = nullptr;
    HBITMAP dib_ = nullptr;
    HGDIOBJ oldDib_ = nullptr;
    uint8_t* dibBits_ = nullptr;
    std::vector<uint8_t> staticFrame_;
    bool staticReady_ = false;

    Gdiplus::Bitmap* bgImage_ = nullptr;
    IStream* bgStream_ = nullptr;

    std::mutex pendingMutex_;
    bool pendingDirty_ = false;
    float pendingFraction_ = 0.0f;
    std::wstring pendingStatus_;
    std::wstring pendingDetail_;

    float fraction_ = 0.0f;
    // [i18n] Localised defaults; see SplashDefaultStatus/SplashDefaultDetail.
    std::wstring status_ = firelight::i18n::T(firelight::i18n::StrId::SplashDefaultStatus);
    std::wstring detail_ = firelight::i18n::T(firelight::i18n::StrId::SplashDefaultDetail);
    bool error_ = false;
    bool renderedOnce_ = false;
};

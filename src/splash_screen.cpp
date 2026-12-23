// [shell] Startup splash — plain Win32/GDI+ so it is on screen before
// any expensive preparation starts.  No D3D, WIC, physics or asset-pack use.

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <algorithm>
using std::min;
using std::max;
#include <gdiplus.h>

#include "splash_screen.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace i18n = firelight::i18n;

namespace {

double QpcSeconds() {
    static LARGE_INTEGER freq{};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return freq.QuadPart ? (double)now.QuadPart / (double)freq.QuadPart : 0.0;
}

bool FamilyAvailable(const wchar_t* name) {
    Gdiplus::FontFamily f(name);
    return f.IsAvailable();
}

const wchar_t* HeadlineFamily() {
    static const wchar_t* family = FamilyAvailable(L"Georgia") ? L"Georgia" : L"Segoe UI";
    return family;
}

void BuildRoundedPath(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    const float d = std::min(std::min(w, h), r * 2.0f);
    if (d <= 0.0f) { path.AddRectangle(Gdiplus::RectF(x, y, w, h)); return; }
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

void DrawLine(Gdiplus::Graphics& g, const std::wstring& text, const wchar_t* family, float px, int style,
              const Gdiplus::Color& color, float x, float y, float width, float height) {
    if (text.empty()) return;
    Gdiplus::Font font(family, px, style, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(color);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
    fmt.SetTrimming(Gdiplus::StringTrimmingNone);
    g.DrawString(text.c_str(), (INT)text.size(), &font, Gdiplus::RectF(x, y, width, height), &fmt, &brush);
}

void DrawLineRight(Gdiplus::Graphics& g, const std::wstring& text, const wchar_t* family, float px, int style,
                   const Gdiplus::Color& color, float x, float y, float width, float height) {
    if (text.empty()) return;
    Gdiplus::Font font(family, px, style, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(color);
    Gdiplus::StringFormat fmt;
    fmt.SetAlignment(Gdiplus::StringAlignmentFar);
    fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
    fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
    fmt.SetTrimming(Gdiplus::StringTrimmingNone);
    g.DrawString(text.c_str(), (INT)text.size(), &font, Gdiplus::RectF(x, y, width, height), &fmt, &brush);
}

void DrawTracked(Gdiplus::Graphics& g, const std::wstring& text, const wchar_t* family, float px, int style,
                 const Gdiplus::Color& color, float x, float y, float tracking) {
    Gdiplus::Font font(family, px, style, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush brush(color);
    const Gdiplus::StringFormat* fmt = Gdiplus::StringFormat::GenericTypographic();
    for (size_t i = 0; i < text.size(); ++i) {
        const wchar_t one[2] = { text[i], 0 };
        Gdiplus::RectF bounds;
        g.MeasureString(one, 1, &font, Gdiplus::PointF(0.0f, 0.0f), fmt, &bounds);
        g.DrawString(one, 1, &font, Gdiplus::PointF(x, y), fmt, &brush);
        x += (bounds.Width > 0.0f ? bounds.Width : px * 0.55f) + tracking;
    }
}

void DrawFixedTipsRow(Gdiplus::Graphics& g, const wchar_t* number, const std::wstring& text, float y) {
    DrawLine(g, number, L"Georgia", 17.0f, Gdiplus::FontStyleBold, Gdiplus::Color(255, 242, 177, 111), 113.0f, y + 2.0f, 46.0f, 30.0f);
    DrawLine(g, text, L"Segoe UI", 20.5f, Gdiplus::FontStyleRegular, Gdiplus::Color(255, 246, 231, 211), 158.0f, y, 642.0f, 76.0f);
}

} // namespace

SplashScreen::SplashScreen() = default;

SplashScreen::~SplashScreen() {
    Close();
}

void SplashScreen::SetLastError(const std::wstring& text) {
    lastError_ = text;
}

bool SplashScreen::Create() {
    const double tStart = QpcSeconds();
    uiThreadId_ = GetCurrentThreadId();
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = SplashScreen::WindowProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        SetLastError(L"RegisterClassExW failed");
        return false;
    }

    POINT origin{ 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!mon || !GetMonitorInfoW(mon, &mi)) {
        rect_.left = 0; rect_.top = 0;
        rect_.right = GetSystemMetrics(SM_CXSCREEN);
        rect_.bottom = GetSystemMetrics(SM_CYSCREEN);
    } else {
        rect_ = mi.rcMonitor;
    }
    if (rect_.right - rect_.left < 320 || rect_.bottom - rect_.top < 240) {
        SetLastError(L"primary monitor has an invalid size");
        return false;
    }

    // Decode the 1600x900 JPEG before showing the window so the very first
    // visible frame already carries the fireplace artwork (no black flash).
    HRSRC hr = FindResourceW(instance, MAKEINTRESOURCEW(kBackgroundResourceId), RT_RCDATA);
    if (hr) {
        const DWORD bytes = SizeofResource(instance, hr);
        HGLOBAL loaded = LoadResource(instance, hr);
        const void* data = loaded ? LockResource(loaded) : nullptr;
        if (bytes > 0 && data) {
            HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (mem) {
                void* dst = GlobalLock(mem);
                if (dst) {
                    std::memcpy(dst, data, bytes);
                    GlobalUnlock(mem);
                    if (SUCCEEDED(CreateStreamOnHGlobal(mem, TRUE, &bgStream_))) {
                        bgImage_ = Gdiplus::Bitmap::FromStream(bgStream_, FALSE);
                        if (bgImage_ && bgImage_->GetLastStatus() != Gdiplus::Ok) {
                            delete bgImage_;
                            bgImage_ = nullptr;
                        }
                    } else {
                        GlobalFree(mem);
                    }
                } else {
                    GlobalFree(mem);
                }
            }
        }
    }
    const double tLoaded = QpcSeconds();

    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kWindowClass, i18n::T(i18n::StrId::SplashTitle), WS_POPUP,
                            rect_.left, rect_.top, rect_.right - rect_.left, rect_.bottom - rect_.top,
                            nullptr, nullptr, instance, this);
    if (!hwnd_) {
        SetLastError(L"CreateWindowExW failed");
        Close();
        return false;
    }
    SetWindowTextW(hwnd_, i18n::T(i18n::StrId::SplashTitle));
    const double tWindow = QpcSeconds();
    if (!CreateSurfaces()) {
        SetLastError(L"could not create the splash DIB");
        Close();
        return false;
    }
    const double tSurfaces = QpcSeconds();
    BuildStaticBackdrop();
    const double tBackdrop = QpcSeconds();
    RenderStaticForeground();
    {
        const size_t total = (size_t)width() * (size_t)height() * 4u;
        staticFrame_.assign(dibBits_, dibBits_ + total);
        staticReady_ = true;
    }
    RenderNow();
    const double tFrame = QpcSeconds();
    ShowWindow(hwnd_, SW_SHOWNORMAL);
    SetWindowPos(hwnd_, HWND_TOPMOST, rect_.left, rect_.top,
                 rect_.right - rect_.left, rect_.bottom - rect_.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    UpdateWindow(hwnd_);
    shownAt_ = QpcSeconds();
    {
        wchar_t buf[256];
        swprintf_s(buf, L"backdropLoad=%.1fms window=%.1fms surfaces=%.1fms designAndScale=%.1fms design=%.1fms stretch=%.1fms staticArt+firstFrame=%.1fms firstFrame=%.1fms show=%.1fms total=%.1fms",
                   (tLoaded - tStart) * 1000.0, (tWindow - tLoaded) * 1000.0, (tSurfaces - tWindow) * 1000.0,
                   (tBackdrop - tSurfaces) * 1000.0, backdropDesignMs_, backdropStretchMs_, (tFrame - tBackdrop) * 1000.0, (tFrame - tStart) * 1000.0,
                   (shownAt_ - tFrame) * 1000.0, (shownAt_ - tStart) * 1000.0);
        timing_ = buf;
    }
    PumpQueueNoWait();
    return true;
}

bool SplashScreen::CreateSurfaces() {
    ReleaseSurfaces();
    const int w = width(), h = height();
    if (w < 1 || h < 1) return false;
    memDC_ = CreateCompatibleDC(nullptr);
    if (!memDC_) return false;
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;   // top-down
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    dib_ = CreateDIBSection(memDC_, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!dib_ || !bits) { ReleaseSurfaces(); return false; }
    oldDib_ = SelectObject(memDC_, dib_);
    dibBits_ = static_cast<uint8_t*>(bits);
    std::memset(dibBits_, 0, (size_t)w * (size_t)h * 4u);
    return true;
}

void SplashScreen::ReleaseSurfaces() {
    if (memDC_ && oldDib_) SelectObject(memDC_, oldDib_);
    oldDib_ = nullptr;
    if (dib_) DeleteObject(dib_);
    dib_ = nullptr;
    if (memDC_) DeleteDC(memDC_);
    memDC_ = nullptr;
    dibBits_ = nullptr;
    staticFrame_.clear();
    staticReady_ = false;
}

void SplashScreen::BuildStaticBackdrop() {
    const double tBackdropStart = QpcSeconds();
    const int w = width(), h = height();
    if (w < 1 || h < 1) return;
    // Compose the dimmed fireplace at the 1600x900 design scale (expanded in
    // either direction for non-16:9 monitors), then let GDI StretchDIBits do the
    // single up-scale onto the monitor-sized DIB.  Doing GDI+ high-quality
    // gradients/bicubic directly at 3840x2160 took ~1.5 s on the test host;
    // composing at design scale and stretching takes only a few tens of ms.
    const float virtualScale = std::min((float)w / 1600.0f, (float)h / 900.0f);
    const int dw = std::max(1, (int)std::lround((float)w / virtualScale));
    const int dh = std::max(1, (int)std::lround((float)h / virtualScale));
    std::vector<uint8_t> design((size_t)dw * (size_t)dh * 4u, 0);
    Gdiplus::Bitmap canvas(dw, dh, dw * 4, PixelFormat32bppPARGB, design.data());
    Gdiplus::Graphics g(&canvas);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetInterpolationMode(Gdiplus::InterpolationModeBilinear);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeDefault);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighSpeed);
    const Gdiplus::Color nearBlack(255, 8, 6, 5);
    g.Clear(nearBlack);

    if (bgImage_) {
        const float iw = (float)bgImage_->GetWidth(), ih = (float)bgImage_->GetHeight();
        const float k = std::max((float)dw / iw, (float)dh / ih);
        const float bw = iw * k, bh = ih * k;
        Gdiplus::RectF dest(((float)dw - bw) * 0.5f, ((float)dh - bh) * 0.5f, bw, bh);
        g.DrawImage(bgImage_, dest, 0.0f, 0.0f, iw, ih, Gdiplus::UnitPixel);
    } else {
        // Extremely defensive fallback: a warm dark fireplace-toned gradient.
        Gdiplus::LinearGradientBrush warm(Gdiplus::PointF(0.0f, 0.0f), Gdiplus::PointF((float)dw, (float)dh),
                                          Gdiplus::Color(255, 38, 21, 13), Gdiplus::Color(255, 12, 8, 7));
        g.FillRectangle(&warm, 0, 0, dw, dh);
    }

    // Left-to-right reading shade: dark and quiet under the copy, clear fire on
    // the right.  Multi-stop so the transition has no visible band.
    const Gdiplus::Color leftColors[7] = {
        Gdiplus::Color(232, 6, 5, 4), Gdiplus::Color(225, 7, 5, 4), Gdiplus::Color(188, 8, 6, 4),
        Gdiplus::Color(112, 8, 6, 4), Gdiplus::Color(48, 7, 5, 4), Gdiplus::Color(17, 6, 4, 3),
        Gdiplus::Color(7, 5, 4, 3) };
    const Gdiplus::REAL leftPositions[7] = { 0.0f, 0.34f, 0.48f, 0.60f, 0.72f, 0.85f, 1.0f };
    Gdiplus::LinearGradientBrush left(Gdiplus::PointF(0.0f, 0.0f), Gdiplus::PointF((float)dw, 0.0f), leftColors[0], leftColors[6]);
    left.SetInterpolationColors(leftColors, leftPositions, 7);
    g.FillRectangle(&left, 0, 0, dw, dh);

    // Top shade hides the captured in-game HUD and keeps the wordmark calm.
    const Gdiplus::Color topColors[5] = {
        Gdiplus::Color(244, 6, 5, 4), Gdiplus::Color(230, 6, 5, 4), Gdiplus::Color(130, 6, 5, 4),
        Gdiplus::Color(24, 5, 4, 3), Gdiplus::Color(0, 5, 4, 3) };
    const Gdiplus::REAL topPositions[5] = { 0.0f, 0.085f, 0.19f, 0.36f, 0.50f };
    Gdiplus::LinearGradientBrush top(Gdiplus::PointF(0.0f, 0.0f), Gdiplus::PointF(0.0f, (float)dh), topColors[0], topColors[4]);
    top.SetInterpolationColors(topColors, topPositions, 5);
    g.FillRectangle(&top, 0, 0, dw, dh);

    // Bottom shade for the status/progress block.
    const Gdiplus::Color bottomColors[5] = {
        Gdiplus::Color(0, 5, 4, 3), Gdiplus::Color(36, 5, 4, 3), Gdiplus::Color(150, 5, 4, 3),
        Gdiplus::Color(226, 6, 5, 4), Gdiplus::Color(244, 6, 5, 4) };
    const Gdiplus::REAL bottomPositions[5] = { 0.0f, 0.64f, 0.78f, 0.90f, 1.0f };
    Gdiplus::LinearGradientBrush bottom(Gdiplus::PointF(0.0f, 0.0f), Gdiplus::PointF(0.0f, (float)dh), bottomColors[0], bottomColors[4]);
    bottom.SetInterpolationColors(bottomColors, bottomPositions, 5);
    g.FillRectangle(&bottom, 0, 0, dw, dh);
    g.Flush(Gdiplus::FlushIntentionSync);
    const double tDesignDone = QpcSeconds();

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = dw;
    bmi.bmiHeader.biHeight = -dh;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    // COLORONCOLOR is several times faster than HALFTONE for this 2.4x
    // up-scale; the foreground typography is drawn later at native resolution,
    // and the dimmed movie-like backdrop does not show meaningful aliasing.
    SetStretchBltMode(memDC_, COLORONCOLOR);
    StretchDIBits(memDC_, 0, 0, w, h, 0, 0, dw, dh, design.data(), &bmi, DIB_RGB_COLORS, SRCCOPY);
    GdiFlush();
    const double tStretchDone = QpcSeconds();
    backdropDesignMs_ = (tDesignDone - tBackdropStart) * 1000.0;
    backdropStretchMs_ = (tStretchDone - tDesignDone) * 1000.0;
}

void SplashScreen::RenderStaticForeground() {
    if (!dibBits_ || width() < 1 || height() < 1) return;
    const int w = width(), h = height();
    Gdiplus::Bitmap canvas(w, h, w * 4, PixelFormat32bppPARGB, dibBits_);
    Gdiplus::Graphics g(&canvas);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    g.SetCompositingQuality(Gdiplus::CompositingQualityHighQuality);

    // A 1600x900 virtual canvas, uniformly scaled and centred.  The backdrop
    // covers the whole monitor; the foreground stays in the safe area.
    const float s = std::min((float)w / 1600.0f, (float)h / 900.0f);
    const float ox = ((float)w - 1600.0f * s) * 0.5f;
    const float oy = ((float)h - 900.0f * s) * 0.5f;
    Gdiplus::Matrix transform(s, 0.0f, 0.0f, s, ox, oy);
    g.SetTransform(&transform);

    const Gdiplus::Color ivory(255, 247, 232, 212);
    const Gdiplus::Color ivorySoft(240, 233, 214, 194);
    const Gdiplus::Color amber(255, 243, 180, 112);
    const Gdiplus::Color amberSoft(225, 227, 185, 148);
    const Gdiplus::Color muted(218, 198, 178, 158);

    // ---- brand ----------------------------------------------------------------
    DrawTracked(g, L"FIRELIGHT", L"Segoe UI", 23.0f, Gdiplus::FontStyleBold, ivory, 88.0f, 62.0f, 4.2f);
    Gdiplus::Pen brandRule(Gdiplus::Color(105, 242, 183, 122), 1.2f);
    g.DrawLine(&brandRule, 286.0f, 80.0f, 314.0f, 80.0f);
    DrawTracked(g, i18n::T(i18n::StrId::SplashBrandSub), L"Segoe UI", 12.0f, Gdiplus::FontStyleRegular, amberSoft, 328.0f, 67.0f, 2.1f);

    // ---- headline -------------------------------------------------------------
    DrawLine(g, i18n::T(i18n::StrId::SplashHeadline1), HeadlineFamily(), 73.0f, Gdiplus::FontStyleRegular, ivory, 82.0f, 150.0f, 760.0f, 92.0f);
    {
        Gdiplus::LinearGradientBrush warmLine(Gdiplus::PointF(84.0f, 230.0f), Gdiplus::PointF(640.0f, 330.0f),
                                              Gdiplus::Color(255, 255, 228, 173), Gdiplus::Color(255, 244, 161, 91));
        Gdiplus::Font font(HeadlineFamily(), 73.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::StringFormat fmt;
        fmt.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap | Gdiplus::StringFormatFlagsNoClip);
        g.DrawString(i18n::T(i18n::StrId::SplashHeadline2), -1, &font, Gdiplus::RectF(82.0f, 232.0f, 760.0f, 96.0f), &fmt, &warmLine);
    }

    // ---- tagline --------------------------------------------------------------
    DrawLine(g, i18n::T(i18n::StrId::SplashTagline1), L"Segoe UI", 22.0f, Gdiplus::FontStyleRegular, ivorySoft, 88.0f, 348.0f, 720.0f, 34.0f);
    DrawLine(g, i18n::T(i18n::StrId::SplashTagline2), L"Segoe UI", 22.0f, Gdiplus::FontStyleRegular, muted, 88.0f, 382.0f, 720.0f, 34.0f);

    // ---- "how to make a fire" card --------------------------------------------
    {
        Gdiplus::GraphicsPath panel;
        BuildRoundedPath(panel, 84.0f, 448.0f, 748.0f, 296.0f, 20.0f);
        Gdiplus::LinearGradientBrush panelFill(Gdiplus::PointF(0.0f, 448.0f), Gdiplus::PointF(0.0f, 744.0f),
                                               Gdiplus::Color(174, 21, 15, 11), Gdiplus::Color(162, 9, 7, 5));
        g.FillPath(&panelFill, &panel);
        Gdiplus::Pen panelRim(Gdiplus::Color(78, 244, 191, 135), 1.25f);
        g.DrawPath(&panelRim, &panel);

        Gdiplus::GraphicsPath accent;
        BuildRoundedPath(accent, 113.0f, 474.0f, 42.0f, 3.2f, 1.6f);
        Gdiplus::SolidBrush accentBrush(amber);
        g.FillPath(&accentBrush, &accent);
        DrawTracked(g, i18n::T(i18n::StrId::SplashCardTitle), L"Segoe UI", 14.5f, Gdiplus::FontStyleBold, amber, 113.0f, 488.0f, 2.2f);

        DrawFixedTipsRow(g, L"01", i18n::T(i18n::StrId::SplashTip1), 522.0f);
        DrawFixedTipsRow(g, L"02", i18n::T(i18n::StrId::SplashTip2), 560.0f);
        DrawFixedTipsRow(g, L"03", i18n::T(i18n::StrId::SplashTip3a), 598.0f);
        DrawLine(g, i18n::T(i18n::StrId::SplashTip3b), L"Segoe UI", 20.5f, Gdiplus::FontStyleRegular,
                 Gdiplus::Color(255, 246, 231, 211), 158.0f, 628.0f, 642.0f, 34.0f);

        Gdiplus::Pen divider(Gdiplus::Color(38, 245, 220, 190), 1.0f);
        g.DrawLine(&divider, 113.0f, 672.0f, 803.0f, 672.0f);
        DrawLine(g, i18n::T(i18n::StrId::SplashTipAdvice), L"Segoe UI", 17.2f, Gdiplus::FontStyleRegular,
                 Gdiplus::Color(220, 211, 190, 164), 113.0f, 684.0f, 690.0f, 30.0f);
    }
    g.Flush(Gdiplus::FlushIntentionSync);
}


// Fast, native-resolution GDI painting for the changing footer.  The heavy
// static artwork stays cached in staticFrame_; a progress update only memcpy's
// that cache and paints these few lines/bars (well under 10 ms at 3840x2160,
// versus ~80 ms for a full GDI+ foreground redraw).
void GdiTextLine(HDC dc, const std::wstring& text, int px, int weight, COLORREF color,
                 int x, int y, int width, int height, UINT flags) {
    if (text.empty() || width < 1 || height < 1) return;
    HFONT font = CreateFontW(-std::max(1, px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                             DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
    if (!font) return;
    HGDIOBJ oldFont = SelectObject(dc, font);
    const int oldMode = SetBkMode(dc, TRANSPARENT);
    const COLORREF oldColor = SetTextColor(dc, color);
    RECT rc{ x, y, x + width, y + height };
    DrawTextW(dc, text.c_str(), (int)text.size(), &rc, flags | DT_NOPREFIX);
    SetTextColor(dc, oldColor);
    SetBkMode(dc, oldMode);
    SelectObject(dc, oldFont);
    DeleteObject(font);
}

void GdiRoundFill(HDC dc, int x, int y, int w, int h, COLORREF color, int ellipseDiameter) {
    if (w < 1 || h < 1) return;
    LOGBRUSH lb{ BS_SOLID, color, 0 };
    HBRUSH brush = CreateBrushIndirect(&lb);
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    if (!brush || !pen) {
        if (brush) DeleteObject(brush);
        if (pen) DeleteObject(pen);
        return;
    }
    HGDIOBJ oldBrush = SelectObject(dc, brush);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, x, y, x + w, y + h, ellipseDiameter, ellipseDiameter);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(brush);
    DeleteObject(pen);
}

void SplashScreen::RenderDynamicGdi() {
    if (!memDC_ || width() < 1 || height() < 1) return;
    HDC dc = memDC_;
    const int saved = SaveDC(dc);
    const float s = std::min((float)width() / 1600.0f, (float)height() / 900.0f);
    const float ox = ((float)width() - 1600.0f * s) * 0.5f;
    const float oy = ((float)height() - 900.0f * s) * 0.5f;
    auto X = [&](float v) { return (int)std::lround(ox + v * s); };
    auto Y = [&](float v) { return (int)std::lround(oy + v * s); };
    auto S = [&](float v) { return std::max(1, (int)std::lround(v * s)); };

    const COLORREF ink = error_ ? RGB(255, 166, 140) : RGB(247, 232, 212);
    const COLORREF accent = error_ ? RGB(255, 144, 118) : RGB(242, 183, 116);
    GdiTextLine(dc, status_, S(23.5f), FW_BOLD, ink, X(88), Y(780), S(1160), S(38),
                DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    wchar_t pct[32] = {};
    swprintf_s(pct, L"%d %%", (int)std::lround(std::clamp(fraction_, 0.0f, 1.0f) * 100.0f));
    GdiTextLine(dc, pct, S(26.0f), FW_BOLD, accent, X(1180), Y(777), S(334), S(44),
                DT_TOP | DT_RIGHT | DT_SINGLELINE);

    const int tx = X(88), ty = Y(824), tw = S(1424), th = S(7.0f);
    GdiRoundFill(dc, tx, ty, tw, th, RGB(57, 48, 40), th);
    const float fill = std::clamp(fraction_, 0.0f, 1.0f);
    const int fw = (int)std::lround((double)tw * (double)fill);
    if (fw > 0) {
        const COLORREF barColor = error_ ? RGB(236, 108, 86) : RGB(247, 182, 101);
        const int fh = th;
        GdiRoundFill(dc, tx, ty, std::max(fw, fh), fh, barColor, std::min(fh, std::max(2, std::max(fw, fh))));
        if (!error_ && fw > fh * 2) {
            GdiRoundFill(dc, tx + fh / 2, ty + std::max(1, fh / 4), std::max(1, fw - fh),
                         std::max(1, fh / 3), RGB(255, 218, 157), std::max(1, fh / 5));
        }
    }

    GdiTextLine(dc, detail_, S(16.2f), FW_NORMAL, RGB(207, 195, 177), X(88), Y(846), S(980), S(27),
                DT_TOP | DT_SINGLELINE | DT_END_ELLIPSIS);
    GdiTextLine(dc, i18n::T(i18n::StrId::SplashFooterKeys), S(15.5f), FW_NORMAL,
                RGB(185, 173, 155), X(900), Y(846), S(614), S(27),
                DT_TOP | DT_RIGHT | DT_SINGLELINE | DT_END_ELLIPSIS);
    RestoreDC(dc, saved);
    GdiFlush();
}

void SplashScreen::RenderNow() {
    if (!dibBits_ || !staticReady_ || staticFrame_.empty() || width() < 1 || height() < 1) return;
    const size_t total = (size_t)width() * (size_t)height() * 4u;
    std::memcpy(dibBits_, staticFrame_.data(), total);
    RenderDynamicGdi();
    renderedOnce_ = true;
    if (hwnd_) {
        InvalidateRect(hwnd_, nullptr, FALSE);
        UpdateWindow(hwnd_);
    }
}

void SplashScreen::PumpQueueNoWait() {
    if (!hwnd_) return;
    MSG msg{};
    int guard = 0;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) continue;   // the splash never quits the game
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (++guard > 4096) break;
    }
}

void SplashScreen::ConsumePendingOnUi() {
    float fraction = 0.0f;
    std::wstring status, detail;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        if (!pendingDirty_) return;
        pendingDirty_ = false;
        fraction = pendingFraction_;
        status = pendingStatus_;
        detail = pendingDetail_;
    }
    if (!hwnd_ || error_) return;
    // A cache-candidate retry may report a lower raw fraction; the visible bar
    // never runs backwards. (The diagnostic log still records raw values.)
    fraction = std::max(fraction_, std::clamp(fraction, 0.0f, 1.0f));
    if (renderedOnce_ && std::fabs(fraction - fraction_) < 0.0001f && status == status_ && detail == detail_) return;
    fraction_ = fraction;
    status_ = std::move(status);
    detail_ = std::move(detail);
    RenderNow();
}

void SplashScreen::OnProgress(float fraction, const wchar_t* status, const wchar_t* detail) {
    if (!hwnd_ || !IsWindow(hwnd_)) return;
    {
        std::lock_guard<std::mutex> lock(pendingMutex_);
        pendingFraction_ = fraction;
        pendingStatus_ = status ? status : L"";
        pendingDetail_ = detail ? detail : L"";
        pendingDirty_ = true;
    }
    if (GetCurrentThreadId() == uiThreadId_) {
        ConsumePendingOnUi();
        PumpQueueNoWait();
    } else {
        PostMessageW(hwnd_, kProgressMessage, 0, 0);
    }
}

void SplashScreen::SetError(const wchar_t* headline, const wchar_t* detail) {
    if (!hwnd_ || GetCurrentThreadId() != uiThreadId_) return;
    error_ = true;
    status_ = headline ? headline : i18n::T(i18n::StrId::SplashErrorDefaultTitle);
    detail_ = detail ? detail : i18n::T(i18n::StrId::SplashErrorDefaultDetail);
    RenderNow();
}

void SplashScreen::Pump() {
    if (!hwnd_) return;
    if (GetCurrentThreadId() == uiThreadId_) ConsumePendingOnUi();
    PumpQueueNoWait();
}

void SplashScreen::WaitUntil(double deadlineSeconds) {
    if (!IsOpen() || GetCurrentThreadId() != uiThreadId_) return;
    for (;;) {
        const double remaining = deadlineSeconds - QpcSeconds();
        if (remaining <= 0.0) break;
        const DWORD waitMs = (DWORD)std::clamp(remaining * 1000.0, 1.0, 16.0);
        MsgWaitForMultipleObjects(0, nullptr, FALSE, waitMs, QS_ALLINPUT);
        ConsumePendingOnUi();
        PumpQueueNoWait();
        if (!IsOpen()) break;
    }
}

void SplashScreen::ShutdownWindow() {
    if (hwnd_) {
        HWND doomed = hwnd_;
        hwnd_ = nullptr;
        if (IsWindow(doomed)) DestroyWindow(doomed);
    }
}

void SplashScreen::Close() {
    ShutdownWindow();
    ReleaseSurfaces();
    if (bgImage_) { delete bgImage_; bgImage_ = nullptr; }
    if (bgStream_) { bgStream_->Release(); bgStream_ = nullptr; }
    if (shownAt_ > 0.0 && closedAt_ == 0.0) closedAt_ = QpcSeconds();
}

LRESULT CALLBACK SplashScreen::WindowProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        auto* s = static_cast<SplashScreen*>(cs->lpCreateParams);
        if (s) s->hwnd_ = hwnd;
        return TRUE;
    }
    auto* s = reinterpret_cast<SplashScreen*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!s) return DefWindowProcW(hwnd, msg, wParam, lParam);
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        if (s->memDC_) BitBlt(dc, 0, 0, s->width(), s->height(), s->memDC_, 0, 0, SRCCOPY);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        if (s->memDC_ && dc) BitBlt(dc, 0, 0, s->width(), s->height(), s->memDC_, 0, 0, SRCCOPY);
        return 0;
    }
    case WM_PRINT: {
        HDC dc = reinterpret_cast<HDC>(wParam);
        if (s->memDC_ && dc) BitBlt(dc, 0, 0, s->width(), s->height(), s->memDC_, 0, 0, SRCCOPY);
        return 0;
    }
    case kProgressMessage:
        s->ConsumePendingOnUi();
        return 0;
    case WM_CLOSE:
        return 0;   // borderless loading window: no title bar / close gesture
    case WM_DESTROY:
        if (s->hwnd_ == hwnd) s->hwnd_ = nullptr;
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

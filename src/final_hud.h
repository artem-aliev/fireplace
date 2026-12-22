#pragma once

// Firelight Stage VII-gameplay — GDI+ HUD drawn OVER the D3D11 frame.
//
// Stage IV replaces Stage III's 7-card inventory rail (the logs are real 3D
// bodies in the right-hand rack now).  The HUD is a quiet overlay:
//   * FIRELIGHT wordmark + "STAGE VII · FULL BURN" caption
//   * a compact status plate (what to do now)
//   * a quiet rack caption with live counters (в топке N/3, в поленнице M/12)
//   * while a log is held: its projected 3D axis, butt/tip ticks, a drop line
//     to the floor aim point and a tag with the real yaw / pitch / jitter
//   * a frameless bottom control hint strip (exact Stage IV controls)

#include <algorithm>
using std::min;
using std::max;

#include "final_renderer.h"
#include "final_session.h"

#include <gdiplus.h>

namespace finalgame {

class Hud {
public:
    Hud();
    ~Hud();
    Hud(const Hud&) = delete;
    Hud& operator=(const Hud&) = delete;

    // `g` must already be transformed from logical 1600x900 coordinates into
    // the caller's pixel surface (scale + letterbox offset, as the renderer).
    void Draw(Gdiplus::Graphics& g, const GameSession& session, const FinalRenderer& renderer) const;
    // [stage4-perf] Same drawing as Draw(), exposed as two cacheable layers (Draw ==
    // DrawHeldOverlay followed by DrawBase, in that order, so direct GDI+ composition
    // on an opaque surface is unchanged).  The live host caches each layer separately:
    // the held-log overlay is repainted when the input-driven pose/aim changes while the
    // wordmark/status/rack caption/hint strip only repaint when their values change.
    void DrawHeldOverlay(Gdiplus::Graphics& g, const GameSession& session, const FinalRenderer& renderer) const;
    void DrawBase(Gdiplus::Graphics& g, const GameSession& session, const FinalRenderer& renderer) const;

    // True if the platform fonts were created (otherwise Draw is a no-op).
    bool Valid() const { return ok_; }

private:
    Gdiplus::FontFamily famUi_{L"Segoe UI"};
    Gdiplus::Font fWordmark_{&famUi_, 14.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel};
    Gdiplus::Font fStatus_{&famUi_, 15.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel};
    Gdiplus::Font fCaption_{&famUi_, 11.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel};
    Gdiplus::Font fTag_{&famUi_, 14.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel};
    Gdiplus::Font fHint_{&famUi_, 13.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel};
    bool ok_ = false;
};

} // namespace finalgame

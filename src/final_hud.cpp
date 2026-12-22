#include "final_hud.h"

#include <cmath>
#include <cwchar>

namespace finalgame {
namespace {

using namespace Gdiplus;

constexpr float kCanvasW = 1600.0f;
constexpr float kCanvasH = 900.0f;
constexpr float kStatusCx = 730.0f;   // clear of the FIRELIGHT wordmark + caption on the left
constexpr float kStatusTop = 20.0f;
constexpr float kStatusH = 30.0f;
constexpr float kStatusMinW = 320.0f;
constexpr float kHintH = 32.0f;
constexpr float kHintBottom = 884.0f;

void MakeRoundRectPath(GraphicsPath& p, const RectF& r, float rad) {
    const float d = std::min(rad * 2.0f, std::min(r.Width, r.Height));
    p.Reset();
    p.AddArc(r.X, r.Y, d, d, 180.0f, 90.0f);
    p.AddArc(r.GetRight() - d, r.Y, d, d, 270.0f, 90.0f);
    p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0.0f, 90.0f);
    p.AddArc(r.X, r.GetBottom() - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}

void Panel(Graphics& g, const RectF& r, float rad, Color fill, Color border, float bw) {
    GraphicsPath path;
    MakeRoundRectPath(path, r, rad);
    SolidBrush b(fill);
    g.FillPath(&b, &path);
    if (bw > 0.0f && border.GetA() > 0) {
        Pen pen(border, bw);
        g.DrawPath(&pen, &path);
    }
}

float TextWidth(Graphics& g, const wchar_t* s, const Font& f) {
    if (!s || !*s) return 0.0f;
    StringFormat fmt(StringFormat::GenericTypographic());
    fmt.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
    RectF box;
    g.MeasureString(s, -1, &f, PointF(0, 0), &fmt, &box);
    return box.Width;
}

// align: 0 = left edge at x, 1 = centred on x, 2 = right edge at x
void Text(Graphics& g, const wchar_t* s, const Font& f, float x, float y, Color col, int align = 0) {
    if (!s || !*s) return;
    StringFormat fmt(StringFormat::GenericTypographic());
    fmt.SetFormatFlags(StringFormatFlagsNoWrap | StringFormatFlagsMeasureTrailingSpaces);
    RectF box;
    g.MeasureString(s, -1, &f, PointF(0, 0), &fmt, &box);
    if (align == 1) x -= box.Width * 0.5f;
    else if (align == 2) x -= box.Width;
    SolidBrush br(col);
    g.DrawString(s, -1, &f, PointF(x, y), &fmt, &br);
}

inline void SetupGraphics(Graphics& g) {
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    g.SetTextRenderingHint(TextRenderingHintAntiAlias);
    g.SetCompositingQuality(CompositingQualityHighQuality);
}

// [stage7-core] mm:ss of a combustion-clock value (floored, like a stove timer).
void Mmss(wchar_t* out, size_t n, double seconds) {
    if (seconds < 0.0 || !std::isfinite(seconds)) seconds = 0.0;
    const long t = (long)std::floor(seconds + 1.0e-6);
    swprintf_s(out, n, L"%02ld:%02ld", t / 60, t % 60);
}

} // namespace

Hud::Hud() {
    ok_ = (famUi_.GetLastStatus() == Ok &&
           fWordmark_.GetLastStatus() == Ok && fStatus_.GetLastStatus() == Ok &&
           fCaption_.GetLastStatus() == Ok && fTag_.GetLastStatus() == Ok &&
           fHint_.GetLastStatus() == Ok);
}

Hud::~Hud() = default;

// [stage4-perf] The HUD is split into two independently cacheable layers:
//   DrawHeldOverlay : input-driven held-log overlay (axis, ticks, drop line, tag)
//   DrawBase        : wordmark + status line + rack caption + bottom hint strip
// Draw() keeps the original order (held overlay first, base afterwards), so the
// direct GDI+ composition used by --capture / F12 is bit-identical to before.
void Hud::Draw(Graphics& g, const GameSession& session, const FinalRenderer& renderer) const {
    DrawHeldOverlay(g, session, renderer);
    DrawBase(g, session, renderer);
}

void Hud::DrawHeldOverlay(Graphics& g, const GameSession& session, const FinalRenderer& renderer) const {
    if (!ok_) return;
    if (!session.IsHolding()) return;
    SetupGraphics(g);

    // =========================================================================
    // 1. Held log: projected 3D axis, end ticks, floor drop line, aim tag.
    //    Every coordinate comes from the live Jolt pose (incl. pickup jitter).
    // =========================================================================
    {
        const firelight::stage4::LogPose hp = session.World().logPose(session.HoldId());
        const firelight::stage4::Vec3 axis = GameSession::QRotate(hp.orientation, { 0.0f, 1.0f, 0.0f });
        const float ex = 0.5f * (float)hp.halfLength + 0.02f;
        const float ax = hp.position.x - axis.x * ex, ay = hp.position.y - axis.y * ex, az = hp.position.z - axis.z * ex;
        const float bx = hp.position.x + axis.x * ex, by = hp.position.y + axis.y * ex, bz = hp.position.z + axis.z * ex;
        float pax = 0, pay = 0, pbx = 0, pby = 0, pcx = 0, pcy = 0, pfx = 0, pfy = 0;
        const bool okA = renderer.projectWorldToLogical(ax, ay, az, pax, pay);
        const bool okB = renderer.projectWorldToLogical(bx, by, bz, pbx, pby);
        const bool okC = renderer.projectWorldToLogical(hp.position.x, hp.position.y, hp.position.z, pcx, pcy);
        float aimX = 0.0f, aimZ = 0.0f;
        session.AimPoint(aimX, aimZ);
        const bool okF = renderer.projectWorldToLogical(aimX, 0.001f, aimZ, pfx, pfy);
        if (okA && okB && okC) {
            // floor drop line from the log centre to the floor aim point
            if (okF) {
                Pen dropPen(Color(105, 255, 205, 140), 1.6f);
                const float dash[2] = { 5.0f, 6.0f };
                dropPen.SetDashPattern(dash, 2);
                g.DrawLine(&dropPen, pfx, pfy, pcx, pcy);
                SolidBrush dot(Color(170, 255, 205, 140));
                g.FillEllipse(&dot, pfx - 4.0f, pfy - 4.0f, 8.0f, 8.0f);
                Pen ring(Color(150, 255, 205, 140), 1.4f);
                g.DrawEllipse(&ring, pfx - 11.0f, pfy - 11.0f, 22.0f, 22.0f);
            }
            Pen axPen(Color(170, 255, 226, 172), 1.3f);
            g.DrawLine(&axPen, pax, pay, pbx, pby);
            SolidBrush tick(Color(235, 255, 232, 186));
            g.FillEllipse(&tick, pax - 3.2f, pay - 3.2f, 6.4f, 6.4f);
            g.FillEllipse(&tick, pbx - 3.2f, pby - 3.2f, 6.4f, 6.4f);
            SolidBrush centreDot(Color(240, 255, 236, 190));
            g.FillEllipse(&centreDot, pcx - 3.0f, pcy - 3.0f, 6.0f, 6.0f);

            const float yawDeg = std::atan2(axis.x, axis.z) * (180.0f / 3.14159265358979323846f);
            const float pitchDeg = std::asin(std::clamp(axis.y, -1.0f, 1.0f)) * (180.0f / 3.14159265358979323846f);
            const float jitDeg = session.World().heldJitterYaw(session.HoldId()) * (180.0f / 3.14159265358979323846f);
            wchar_t tag[192] = {};
            swprintf_s(tag, L"ПОЛЕНО #%u  ·  Y %+d°  ·  P %+d°  ·  JITTER %+d°", session.HoldId(),
                       (int)std::lround(yawDeg), (int)std::lround(pitchDeg), (int)std::lround(jitDeg));
            const float tw = TextWidth(g, tag, fTag_);
            const float pw = tw + 30.0f, ph = 30.0f;
            float px = pcx - pw * 0.5f;
            float py = std::min(pay, pby) - ph - 14.0f;
            px = std::max(48.0f, std::min(px, kCanvasW - 48.0f - pw));
            py = std::max(74.0f, std::min(py, 812.0f));
            Panel(g, RectF{ px, py, pw, ph }, 15.0f, Color(205, 20, 16, 14), Color(220, 246, 190, 110), 1.5f);
            Text(g, tag, fTag_, px + pw * 0.5f, py + 5.8f, Color(255, 250, 229, 182), 1);
        }
    }
}

void Hud::DrawBase(Graphics& g, const GameSession& session, const FinalRenderer& renderer) const {
    if (!ok_) return;
    const Phase phase = session.GetPhase();
    const int placed = session.PlacedCount();
    const int settled = session.PlacedSettledCount();
    const bool holding = session.IsHolding();
    SetupGraphics(g);

    // =========================================================================
    // 2. Quiet wordmark.
    // =========================================================================
    Text(g, L"FIRELIGHT", fWordmark_, 41.0f, 27.0f, Color(150, 0, 0, 0));
    Text(g, L"FIRELIGHT", fWordmark_, 40.0f, 25.5f, Color(230, 246, 232, 206));
    Text(g, L"STAGE VIII  ·  REKINDLE", fCaption_, 137.0f, 29.0f, Color(190, 236, 204, 170));

    // [stage7-portable] Software-rendering notice.  Drawn ONLY when the active D3D11
    // device is WARP, so hardware-GPU captures stay byte-identical to the accepted
    // references.  Auto fallback and forced WARP say different, truthful things.
    if (renderer.softwareRenderer) {
        const wchar_t* msg = renderer.softwareForced
            ? L"WARP software rendering active (forced) — hardware GPU bypassed; no GPU used"
            : L"No GPU detected — WARP software rendering active";
        const float bw = TextWidth(g, msg, fCaption_) + 30.0f;
        Panel(g, RectF{ 34.0f, 57.0f, bw, 26.0f }, 8.0f, Color(182, 22, 13, 8), Color(170, 236, 180, 100), 1.0f);
        // Deliberately below 254 on every channel so the software-rendering notice
        // never trips the frame's RGB clipping counters (the notice is HUD, not fire,
        // but the whole-frame counters stay at zero this way).
        Text(g, msg, fCaption_, 49.0f, 62.5f, Color(235, 212, 200, 142));
    }

    // =========================================================================
    // 3. Status line: what to do now.
    // =========================================================================
    {
        wchar_t text[256] = {};
        int style = 0;
        bool showBar = false;
        float barFrac = 0.0f;
        switch (phase) {
        case Phase::Gathering:
            if (holding) {
                swprintf_s(text, L"МЫШЬ — ПЕРЕНОС  ·  ←/→ — ПОВОРОТ  ·  ↑/↓ — НАКЛОН  ·  ЛКМ/Space — БРОСОК  ·  ПКМ — ОПУСТИТЬ");
            } else if (placed > 0 && settled < kPlacedNeeded) {
                swprintf_s(text, L"ПОЛЕНА В ТОПКЕ УКЛАДЫВАЮТСЯ…  ·  ЖДИТЕ ЗАТИХАНИЯ  ·  ЛКМ ПО ПОЛЕННИЦЕ — ЕЩЁ ПОЛЕНО");
            } else {
                swprintf_s(text, L"ЛКМ ПО ПОЛЕННИЦЕ СПРАВА — ВЗЯТЬ ВЕРХНЕЕ ПОЛЕНО");
            }
            style = 0;
            break;
        case Phase::ReadyToIgnite:
            if (holding) {
                swprintf_s(text, L"МЫШЬ — ПЕРЕНОС  ·  ←/→ — ПОВОРОТ  ·  ↑/↓ — НАКЛОН  ·  ЛКМ / SPACE — БРОСОК  ·  ПКМ — ОПУСТИТЬ");
            } else if (settled >= kPlacedNeeded) {
                swprintf_s(text, L"В ТОПКЕ %d ПОЛЕНА  ·  SPACE / ENTER / ЛКМ — ЗАЖЕЧЬ  ·  ЛКМ ПО ПОЛЕННИЦЕ — ВЗЯТЬ ЕЩЁ", placed);
            } else {
                swprintf_s(text, L"ЖДИТЕ ЗАТИХАНИЯ ПОЛЕНЬЕВ В ТОПКЕ…");
            }
            style = 1;
            break;
        case Phase::Burning:
            // [stage7-core] Continuous combustion clock (elapsed / projected total).
            // The clock never resets on refuel; adding a log extends the total.
            {
                wchar_t el[16] = {}, tot[16] = {};
                const double end = session.FuelEndTime();
                Mmss(el, 16, session.BurnTime());
                Mmss(tot, 16, end);
                if (holding) {
                    swprintf_s(text, L"ГОРИТ  ·  %ls / %ls  ·  БРОСОК В ТОПКУ ПРОДЛИТ ОГОНЬ", el, tot);
                } else {
                    swprintf_s(text, L"ГОРИТ  ·  %ls / %ls  ·  жар %d %%  ·  в огне: %d  ·  спеклось: %d", el, tot,
                               (int)std::lround(session.MeanHeat() * 100.0f), session.BurningCount(), session.ConsumedCount());
                }
                style = 2; showBar = true;
                barFrac = end > 1.0e-9 ? (float)(session.BurnTime() / end) : 0.0f;
            }
            break;
        case Phase::BurnedOut:
            // [stage7-core] The ember bed keeps cooling.  While it is still warm a
            // fresh log thrown onto it rekindles the fire; R always starts over.
            {
                wchar_t el[16] = {};
                const bool warm = session.EmbersWarm();
                Mmss(el, 16, session.BurnTime());
                if (holding && warm) swprintf_s(text, L"БРОСЬТЕ ПОЛЕНО В ТОПКУ — ОГОНЬ ВЕРНЁТСЯ  ·  %ls", el);
                else if (warm) swprintf_s(text, L"ПРОГОРЕЛО  ·  %ls  ·  УГЛИ ЖАРКИЕ — БРОСЬТЕ ПОЛЕНО В ТОПКУ", el);
                else swprintf_s(text, L"ПРОГОРЕЛО  ·  %ls  ·  УГЛИ ОСТЫЛИ  ·  R — НОВАЯ РАСТОПКА", el);
                style = 3;
            }
            break;
        }
        const float tw = TextWidth(g, text, fStatus_);
        const float sw = std::max(kStatusMinW, tw + 52.0f);
        float sx = kStatusCx - sw * 0.5f;
        sx = std::max(330.0f, std::min(sx, kCanvasW - 24.0f - sw));
        Color plate(148, 12, 11, 12);
        Color tcol(255, 250, 236, 224);
        if (style == 1) { plate = Color(162, 28, 20, 12); tcol = Color(255, 250, 226, 182); }
        else if (style == 2) { plate = Color(156, 20, 12, 9); tcol = Color(255, 250, 216, 164); }
        else if (style == 3) { plate = Color(134, 14, 13, 13); tcol = Color(234, 222, 204, 192); }
        Panel(g, RectF{ sx, kStatusTop, sw, kStatusH }, kStatusH * 0.5f, plate, Color(0, 0, 0, 0), 0.0f);
        Text(g, text, fStatus_, sx + sw * 0.5f + 1.0f, kStatusTop + 6.2f, Color(130, 0, 0, 0), 1);
        Text(g, text, fStatus_, sx + sw * 0.5f, kStatusTop + 5.2f, tcol, 1);
        if (showBar) {
            const float bx = sx + 18.0f, bw = sw - 36.0f, by = kStatusTop + kStatusH - 5.2f;
            Panel(g, RectF{ bx, by, bw, 3.0f }, 1.5f, Color(105, 255, 226, 188), Color(0, 0, 0, 0), 0.0f);
            Panel(g, RectF{ bx, by, std::max(3.0f, bw * barFrac), 3.0f }, 1.5f, Color(248, 250, 176, 92), Color(0, 0, 0, 0), 0.0f);
        }
    }

    // =========================================================================
    // 4. Rack caption above the 3D woodpile (the rack itself is D3D geometry).
    // =========================================================================
    {
        // [stage8-burnfix] Truthful counts now that shrinking colliders let the
        // pile move: logs still resting on the rack, and logs that are really
        // in the firebox (placed pre-ignition, burning members + ash once lit).
        const int inRack = session.RackRemainingCount();
        const int inHearth = session.FireboxLogCount();
        wchar_t cap[128] = {}, cnt[128] = {};
        swprintf_s(cap, L"ПОЛЕННИЦА  ·  3D");
        swprintf_s(cnt, L"в топке %d   ·   в поленнице %d / 12   ·   спят %d / 15", inHearth, inRack, session.AsleepCount());
        const float cw = std::max(TextWidth(g, cap, fCaption_), TextWidth(g, cnt, fCaption_)) + 32.0f;
        const float cx = 1558.0f - cw, cy = 20.0f;
        Panel(g, RectF{ cx, cy, cw, 46.0f }, 10.0f, Color(120, 10, 9, 10), Color(52, 236, 204, 160), 1.0f);
        Text(g, cap, fCaption_, cx + 16.0f, cy + 6.0f, Color(226, 232, 222, 196));
        Text(g, cnt, fCaption_, cx + 16.0f, cy + 23.0f, Color(220, 250, 240, 220));
    }

    // =========================================================================
    // 5. Bottom hint strip — frameless, auto-sized around its text.
    // =========================================================================
    {
        // [stage4-polish] round61: the bottom strip was a very long sentence; one
        // compact line keeps every control but leaves the picture more air.
        const wchar_t* hint = L"ЛКМ по поленнице — взять полено в любой момент  ·  мышь — перенос  ·  ←/→ ↑/↓ — поворот и наклон  ·  ЛКМ/Space — бросок в топку  ·  ПКМ — опустить  ·  R — сброс  ·  F12 — снимок";
        const float tw = TextWidth(g, hint, fHint_);
        const float bw = tw + 64.0f, bh = kHintH;
        const float bx = 800.0f - bw * 0.5f;
        const float by = kHintBottom - bh;
        Panel(g, RectF{ bx, by, bw, bh }, bh * 0.5f, Color(142, 9, 8, 11), Color(0, 0, 0, 0), 0.0f);
        Text(g, hint, fHint_, 800.0f, by + 6.3f, Color(244, 242, 236, 220), 1);
    }
}

} // namespace finalgame

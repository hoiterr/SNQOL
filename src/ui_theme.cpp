// SPDX-License-Identifier: MIT
// Unified DPI/ultrawide HUD scaling, accessible color palettes, WCAG contrast math,
// semantic geometric markers, and bounded zero-alloc FitTextCache.
#include "ui_theme.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline ImU32 ScaleColorAlpha(ImU32 col, float alpha) noexcept {
    const float a = std::clamp(std::isfinite(alpha) ? alpha : 1.0f, 0.0f, 1.0f);
    const int cur = static_cast<int>((col >> IM_COL32_A_SHIFT) & 0xFFu);
    const int next = std::clamp(static_cast<int>(std::lround(cur * a)), 0, 255);
    return (col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(next) << IM_COL32_A_SHIFT);
}

inline double SrgbChannelToLinear(uint8_t c) noexcept {
    const double s = static_cast<double>(c) / 255.0;
    return (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
}

inline uint8_t ChannelR(ImU32 c) noexcept {
    return static_cast<uint8_t>((c >> IM_COL32_R_SHIFT) & 0xFFu);
}
inline uint8_t ChannelG(ImU32 c) noexcept {
    return static_cast<uint8_t>((c >> IM_COL32_G_SHIFT) & 0xFFu);
}
inline uint8_t ChannelB(ImU32 c) noexcept {
    return static_cast<uint8_t>((c >> IM_COL32_B_SHIFT) & 0xFFu);
}
inline uint8_t ChannelA(ImU32 c) noexcept {
    return static_cast<uint8_t>((c >> IM_COL32_A_SHIFT) & 0xFFu);
}

// Theme 0: SnowRunner "Field-Instrument" default palette (warm matte carbon, bone ink,
// mission gold, tactical sage) with refined contrast ratios.
const HudPalette kPaletteIndustrial = []() {
    HudPalette p{};
    p.themeId = static_cast<int>(HudColorTheme::Industrial);
    p.name = "Industrial Default";
    p.highContrast = false;

    // Surfaces
    p.glassTint = IM_COL32(15, 16, 18, 178);
    p.glassTintSolid = IM_COL32(16, 17, 19, 224);
    p.glassModal = IM_COL32(14, 15, 17, 240);
    p.bgRecessed = IM_COL32(10, 11, 13, 232);
    p.bgPill = IM_COL32(25, 26, 29, 224);
    p.border = IM_COL32(238, 236, 228, 34);
    p.borderStrong = IM_COL32(238, 236, 228, 68);
    p.divider = IM_COL32(238, 236, 228, 22);
    p.scrimBackdrop = IM_COL32(6, 7, 9, 162);
    p.panelShadow = IM_COL32(2, 3, 5, 155);
    p.rowHighlightBg = IM_COL32(236, 184, 52, 28);

    // Text
    p.textPrimary = IM_COL32(244, 242, 236, 255);
    p.textSecondary = IM_COL32(194, 192, 184, 246);
    p.textMuted = IM_COL32(144, 143, 138, 236);
    p.textShadow = IM_COL32(2, 4, 8, 225);

    // Accents
    p.amber = IM_COL32(236, 184, 52, 255);
    p.emerald = IM_COL32(104, 204, 144, 255);
    p.cyan = IM_COL32(124, 190, 224, 255);
    p.slateBlue = IM_COL32(132, 176, 218, 255);
    p.warn = IM_COL32(235, 122, 46, 255);
    p.danger = IM_COL32(224, 72, 64, 255);
    p.brass = IM_COL32(218, 166, 82, 255);
    p.fuelYellow = IM_COL32(234, 196, 68, 255);

    // Minimap terrain & route accents
    p.routeTracked = IM_COL32(236, 184, 52, 255);
    p.routePickup = IM_COL32(104, 204, 144, 255);
    p.routeGateway = IM_COL32(124, 190, 224, 255);
    p.routeBundled = IM_COL32(163, 230, 53, 255);
    p.breadcrumbFast = IM_COL32(96, 202, 246, 255);
    p.breadcrumbSlow = IM_COL32(238, 168, 56, 255);
    p.hazardMud = IM_COL32(214, 142, 62, 255);
    p.hazardWater = IM_COL32(72, 174, 242, 255);
    p.hazardSlope = IM_COL32(236, 78, 68, 255);
    return p;
}();

// Theme 1: Colorblind-Safe palette anchored strictly on Okabe-Ito hues:
// Sky Blue (#56B4E9), Vermilion (#D55E00), Bluish Green (#009E73),
// Amber Yellow (#F0E442), Orange (#E69F00), Reddish Purple (#CC79A7).
// Guarantees strong luminance + chromatic separation under deuteranopia, protanopia, & tritanopia.
const HudPalette kPaletteColorblind = []() {
    HudPalette p{};
    p.themeId = static_cast<int>(HudColorTheme::ColorblindSafe);
    p.name = "Colorblind-Safe";
    p.highContrast = false;

    // Surfaces (cool deep charcoal-slate maximizing contrast with Okabe-Ito accents)
    p.glassTint = IM_COL32(13, 16, 21, 192);
    p.glassTintSolid = IM_COL32(14, 17, 22, 232);
    p.glassModal = IM_COL32(12, 15, 20, 244);
    p.bgRecessed = IM_COL32(9, 11, 16, 238);
    p.bgPill = IM_COL32(24, 28, 36, 230);
    p.border = IM_COL32(236, 240, 246, 46);
    p.borderStrong = IM_COL32(236, 240, 246, 92);
    p.divider = IM_COL32(236, 240, 246, 28);
    p.scrimBackdrop = IM_COL32(5, 7, 11, 174);
    p.panelShadow = IM_COL32(2, 3, 6, 170);
    p.rowHighlightBg = IM_COL32(86, 180, 233, 36);

    // Text
    p.textPrimary = IM_COL32(248, 250, 252, 255);
    p.textSecondary = IM_COL32(204, 212, 222, 250);
    p.textMuted = IM_COL32(154, 164, 178, 242);
    p.textShadow = IM_COL32(2, 4, 8, 235);

    // Okabe-Ito semantic accents
    p.amber = IM_COL32(240, 228, 66, 255);       // #F0E442 Okabe-Ito Yellow (tracked)
    p.emerald = IM_COL32(0, 158, 115, 255);      // #009E73 Okabe-Ito Bluish Green (pickup/positive)
    p.cyan = IM_COL32(86, 180, 233, 255);        // #56B4E9 Okabe-Ito Sky Blue (info/nav)
    p.slateBlue = IM_COL32(142, 198, 238, 255);  // Light Okabe-Ito Sky Slate (garage/neutral)
    p.warn = IM_COL32(230, 159, 0, 255);         // #E69F00 Okabe-Ito Orange (caution)
    p.danger = IM_COL32(213, 94, 0, 255);        // #D55E00 Okabe-Ito Vermilion (critical/tip/spill)
    p.brass = IM_COL32(204, 121, 167, 255);      // #CC79A7 Okabe-Ito Reddish Purple (unlock/craft)
    p.fuelYellow = IM_COL32(240, 228, 66, 255);  // #F0E442 Okabe-Ito Yellow (fuel)

    // Minimap terrain & route accents
    p.routeTracked = IM_COL32(240, 228, 66, 255);   // #F0E442
    p.routePickup = IM_COL32(0, 158, 115, 255);     // #009E73
    p.routeGateway = IM_COL32(86, 180, 233, 255);   // #56B4E9
    p.routeBundled = IM_COL32(204, 121, 167, 255);  // #CC79A7
    p.breadcrumbFast = IM_COL32(86, 180, 233, 255);
    p.breadcrumbSlow = IM_COL32(230, 159, 0, 255);
    p.hazardMud = IM_COL32(230, 159, 0, 255);
    p.hazardWater = IM_COL32(86, 180, 233, 255);
    p.hazardSlope = IM_COL32(213, 94, 0, 255);
    return p;
}();

// Theme 2: High-Contrast Snow palette engineered for bright daytime Alaska/Kola/Amur snowfields.
// Heavy matte charcoal scrims (alpha ~235..248), crisp bright borders, and high-luminance
// secondary/muted ink guaranteeing >= 4.5:1 WCAG AA contrast even when composited over white snow.
const HudPalette kPaletteHighContrastSnow = []() {
    HudPalette p{};
    p.themeId = static_cast<int>(HudColorTheme::HighContrastSnow);
    p.name = "High-Contrast Snow";
    p.highContrast = true;

    // Surfaces (matte deep charcoal alpha 232..248 + crisp bright perimeter borders)
    p.glassTint = IM_COL32(8, 10, 14, 234);
    p.glassTintSolid = IM_COL32(7, 9, 13, 240);
    p.glassModal = IM_COL32(6, 8, 12, 248);
    p.bgRecessed = IM_COL32(4, 6, 9, 246);
    p.bgPill = IM_COL32(16, 20, 26, 242);
    p.border = IM_COL32(240, 244, 250, 132);
    p.borderStrong = IM_COL32(252, 254, 255, 210);
    p.divider = IM_COL32(236, 242, 250, 76);
    p.scrimBackdrop = IM_COL32(4, 6, 10, 208);
    p.panelShadow = IM_COL32(0, 0, 2, 220);
    p.rowHighlightBg = IM_COL32(255, 206, 68, 44);

    // Text (lifted ink luminance for effortless readability against blinding snow glare)
    p.textPrimary = IM_COL32(255, 255, 255, 255);
    p.textSecondary = IM_COL32(226, 232, 240, 255);
    p.textMuted = IM_COL32(180, 188, 200, 252);
    p.textShadow = IM_COL32(0, 0, 0, 255);

    // High-luminance accents
    p.amber = IM_COL32(255, 206, 64, 255);
    p.emerald = IM_COL32(82, 236, 158, 255);
    p.cyan = IM_COL32(102, 218, 255, 255);
    p.slateBlue = IM_COL32(148, 198, 255, 255);
    p.warn = IM_COL32(255, 148, 52, 255);
    p.danger = IM_COL32(255, 92, 84, 255);
    p.brass = IM_COL32(246, 196, 102, 255);
    p.fuelYellow = IM_COL32(255, 224, 72, 255);

    // High-saturation minimap terrain & route accents
    p.routeTracked = IM_COL32(255, 196, 36, 255);
    p.routePickup = IM_COL32(52, 228, 142, 255);
    p.routeGateway = IM_COL32(76, 208, 255, 255);
    p.routeBundled = IM_COL32(180, 248, 66, 255);
    p.breadcrumbFast = IM_COL32(64, 198, 255, 255);
    p.breadcrumbSlow = IM_COL32(255, 162, 36, 255);
    p.hazardMud = IM_COL32(238, 138, 38, 255);
    p.hazardWater = IM_COL32(56, 178, 255, 255);
    p.hazardSlope = IM_COL32(255, 78, 70, 255);
    return p;
}();

}  // namespace

// --- UiMetrics ---

float UiMetrics::MinimapSizeForZoomStep(int zoomStep) const noexcept {
    if (zoomStep >= 2) return minimapFullMapSize;
    if (zoomStep == 1) return minimapRegionalSize;
    return minimapSize;
}

UiRect UiMetrics::SafeZoneRect() const noexcept {
    return UiRect{safeMinX, safeMinY, safeMaxX, safeMaxY};
}

UiRect UiMetrics::CompassRect() const noexcept {
    const float halfW = compassW * 0.5f;
    return UiRect{safeCenterX - halfW, safeMinY + topClearance, safeCenterX + halfW,
                  safeMinY + topClearance + compassH};
}

UiRect UiMetrics::DrawerRect() const noexcept {
    const float x0 = safeMinX + margin;
    const float y0 = safeMinY + topClearance;
    const float y1 = std::max(y0 + 120.0f * scale, safeMaxY - 246.0f * baseScale);
    return UiRect{x0, y0, x0 + drawerW, std::min(safeMaxY - margin, y1)};
}

UiRect UiMetrics::DrawerRectAvoidingMinimap(int minimapCorner,
                                            const UiRect& minimapRect) const noexcept {
    UiRect r = DrawerRect();
    if (minimapRect.Empty()) return r;
    const float gap = std::max(8.0f, 12.0f * scale);
    if (minimapCorner == 1) {
        // Top-left minimap: stack drawer cleanly underneath it.
        r.minY = std::max(r.minY, minimapRect.maxY + gap);
        if (r.maxY < r.minY) r.maxY = r.minY;
    } else if (minimapCorner == 3) {
        // Bottom-left minimap: cap drawer bottom above the minimap.
        r.maxY = std::min(r.maxY, minimapRect.minY - gap);
        if (r.maxY < r.minY) r.maxY = r.minY;
    }
    return r;
}

UiRect UiMetrics::BoardRect() const noexcept {
    const float x0 = safeCenterX - boardW * 0.5f;
    const float y0 = safeMinY + (safeHeight - boardH) * 0.5f;
    return UiRect{x0, y0, x0 + boardW, y0 + boardH};
}

UiRect UiMetrics::MinimapRectForCorner(int corner, int zoomStep, bool circular,
                                       bool showInstruments) const noexcept {
    const int c = std::clamp(corner, 0, 3);
    const bool onLeft = (c == 1 || c == 3);
    const bool onBottom = (c >= 2);
    const float size = MinimapSizeForZoomStep(zoomStep);
    const float half = size * 0.5f;
    const bool useCircle = (zoomStep < 2) && circular;

    const float maxBezelPad = std::max(margin, safeWidth * 0.08f);
    const float leftPad =
        (useCircle && showInstruments) ? std::min(std::max(margin, 96.0f * scale), maxBezelPad)
                                       : margin;
    const float rightPad =
        (useCircle && showInstruments) ? std::min(std::max(margin, 44.0f * scale), maxBezelPad)
                                       : margin;

    const float rawCx = onLeft ? (safeMinX + leftPad + half) : (safeMaxX - rightPad - half);
    const float minCx = safeMinX + margin + half;
    const float maxCx = std::max(minCx, safeMaxX - margin - half);
    const float cx = std::clamp(rawCx, minCx, maxCx);

    const float rawCy =
        onBottom ? (safeMaxY - bottomClearance - half) : (safeMinY + topClearance + half);
    const float minCy = safeMinY + topClearance + half;
    const float maxCy = std::max(minCy, safeMaxY - margin - half);
    const float cy = std::clamp(rawCy, minCy, maxCy);

    return UiRect{cx - half, cy - half, cx + half, cy + half};
}

UiMetrics ComputeUiMetrics(ImVec2 displaySize, const Config& cfg) noexcept {
    UiMetrics m{};

    const float dw =
        (std::isfinite(displaySize.x) && displaySize.x > 16.0f) ? displaySize.x : 1920.0f;
    const float dh =
        (std::isfinite(displaySize.y) && displaySize.y > 16.0f) ? displaySize.y : 1080.0f;
    m.displayW = dw;
    m.displayH = dh;
    m.aspect = dw / dh;

    m.baseScale = dh / 1080.0f;
    const float rawHudScale = std::isfinite(cfg.hudScale) ? cfg.hudScale : 1.0f;
    m.userScale = std::clamp(rawHudScale, 0.70f, 1.75f);
    m.scale = std::clamp(m.baseScale * m.userScale, 0.65f, 2.50f);

    // Ultrawide safe-zone horizontal band
    m.safeMinY = 0.0f;
    m.safeMaxY = dh;
    m.safeHeight = dh;
    const float maxAspect =
        (std::isfinite(cfg.hudMaxAspect) && cfg.hudMaxAspect > 0.1f) ? cfg.hudMaxAspect : 0.0f;
    if (maxAspect > 0.1f && m.aspect > maxAspect) {
        m.safeWidth = dh * maxAspect;
        m.safeMinX = (dw - m.safeWidth) * 0.5f;
        m.safeMaxX = m.safeMinX + m.safeWidth;
        m.ultrawideClamped = true;
    } else {
        m.safeMinX = 0.0f;
        m.safeMaxX = dw;
        m.safeWidth = dw;
        m.ultrawideClamped = false;
    }
    m.safeCenterX = (m.safeMinX + m.safeMaxX) * 0.5f;

    // Margins & native HUD clearances
    const float rawMargin =
        std::clamp(std::isfinite(cfg.minimapMargin) ? cfg.minimapMargin : 18.0f, 0.0f, 400.0f);
    m.margin = std::min(rawMargin * m.scale, m.safeWidth * 0.04f);

    const float rawTop =
        std::clamp(std::isfinite(cfg.topClearance) ? cfg.topClearance : 28.0f, 0.0f, 300.0f);
    m.topClearance = std::min(std::max(m.margin, rawTop * m.baseScale), dh * 0.18f);

    const float rawBottom =
        std::clamp(std::isfinite(cfg.bottomClearance) ? cfg.bottomClearance : 400.0f, 0.0f, 900.0f);
    m.bottomClearance = std::min(std::max(m.margin, rawBottom * m.baseScale), dh * 0.52f);

    // Minimap sizes (scaled proportionally and strictly clamped so corners never collide with
    // center compass or overflow compact displays)
    const float rawMmBase = std::clamp(static_cast<float>(cfg.minimapSize), 160.0f, 800.0f);
    const float maxCruise = std::max(120.0f, std::min(dh * 0.44f, m.safeWidth * 0.26f));
    const float minCruise = std::min(140.0f, maxCruise);
    m.minimapSize = std::clamp(rawMmBase * m.scale, minCruise, maxCruise);

    const float maxRegional =
        std::max(m.minimapSize, std::min(dh * 0.50f, m.safeWidth * 0.29f));
    m.minimapRegionalSize = std::clamp(m.minimapSize * 1.12f, m.minimapSize, maxRegional);

    const float maxFullMap =
        std::max(m.minimapRegionalSize, std::min(dh * 0.64f, m.safeWidth * 0.31f));
    m.minimapFullMapSize = std::clamp(m.minimapSize * 1.44f, m.minimapRegionalSize, maxFullMap);

    // Top-center horizon compass & top-left stopped dispatch drawer
    // Budgets: drawer <= 27% safeWidth, compass <= 34% safeWidth (centered -> [33%, 67%]),
    // right minimap <= 31% safeWidth -> guaranteed non-overlapping horizontal lanes.
    m.compassW = std::min(460.0f * m.scale, m.safeWidth * 0.34f);
    m.compassH = std::clamp(28.0f * m.scale, 18.0f, 70.0f);
    m.drawerW = std::min(382.0f * m.scale, m.safeWidth * 0.27f);

    // F12 Dispatch Board: scales smoothly & monotonically from 720p/Steam Deck through 1080p,
    // 1440p, and 4K with a subtle legibility lift below 1080p and guaranteed outer breathing room.
    const float boardScale = m.scale + 0.14f * std::max(0.0f, 1.0f - m.scale);
    const float boardPadX = std::max(24.0f, 40.0f * m.scale);
    const float boardPadY = std::max(24.0f, 48.0f * m.scale);
    const float maxBoardW = std::max(300.0f, m.safeWidth - boardPadX * 2.0f);
    const float maxBoardH = std::max(240.0f, dh - boardPadY * 2.0f);
    m.boardW = std::clamp(1120.0f * boardScale, std::min(360.0f, maxBoardW), maxBoardW);
    m.boardH = std::clamp(620.0f * boardScale, std::min(260.0f, maxBoardH), maxBoardH);

    // Supporting spacing & bottom-center Rig Cargo Bay safe bounds
    m.panelPad = std::clamp(12.0f * m.scale, 8.0f, 30.0f);
    m.boardPad = std::clamp(18.0f * m.scale, 12.0f, 44.0f);
    m.toastMaxW = std::min(560.0f * m.scale, m.safeWidth * 0.56f);
    const float rawMarkerScale = std::isfinite(cfg.markerScale) ? cfg.markerScale : 1.0f;
    m.markerScale = std::clamp(rawMarkerScale, 0.5f, 2.0f) * m.scale;

    m.rigBayLeftBound = std::max(m.safeMinX + m.margin, 216.0f * m.baseScale);
    m.rigBayRightBound = std::min(m.safeMaxX - m.margin, dw - 258.0f * m.baseScale);
    if (m.rigBayRightBound < m.rigBayLeftBound) {
        m.rigBayRightBound = m.rigBayLeftBound;
    }

    // Target rasterized font pixel sizes (strict ordering: micro < small < reg < bold)
    m.fontMicroPx = std::round(std::clamp(16.0f * m.scale, 11.0f, 44.0f));
    m.fontSmallPx = std::round(std::clamp(19.0f * m.scale, 13.0f, 52.0f));
    m.fontRegPx = std::round(std::clamp(22.0f * m.scale, 15.0f, 60.0f));
    m.fontBoldPx = std::round(std::clamp(26.0f * m.scale, 17.0f, 68.0f));

    return m;
}

HudLayoutPlan ComputeHudLayoutPlan(const UiMetrics& m, const Config& cfg,
                                   bool hasActiveObjective, int zoomStep, bool circular,
                                   bool showInstruments) noexcept {
    HudLayoutPlan plan{};
    plan.compassRect = m.CompassRect();

    // Native SnowRunner HUD keepouts in 1080p-scaled display coordinates:
    // Top-right tracked objective title + delivery lines occupy roughly y=[20..174]px on right.
    if (hasActiveObjective) {
        const float kw = std::min(440.0f * m.baseScale, m.safeWidth * 0.30f);
        plan.nativeTopRightKeepout =
            UiRect{m.safeMaxX - kw, 0.0f, m.safeMaxX, 174.0f * m.baseScale};
    }
    // Bottom-right native handbrake/AWD/diff-lock + gearbox cluster occupies ~y=[H-360..H].
    {
        const float bw = std::min(310.0f * m.baseScale, m.safeWidth * 0.24f);
        plan.nativeBottomRightKeepout =
            UiRect{m.safeMaxX - bw, std::max(0.0f, m.safeMaxY - 360.0f * m.baseScale), m.safeMaxX,
                   m.safeMaxY};
    }

    const int corner = std::clamp(cfg.minimapCorner, 0, 3);
    const bool onLeft = (corner == 1 || corner == 3);
    const bool onBottom = (corner >= 2);
    const bool useCircle = (zoomStep < 2) && circular;

    UiRect mm = m.MinimapRectForCorner(corner, zoomStep, circular, showInstruments);
    const float topPlateH =
        (onBottom && !useCircle && (cfg.showMinimapHud || showInstruments))
            ? (36.0f * m.scale + (cfg.showPositionCoords ? 18.0f * m.scale : 0.0f))
            : 0.0f;
    const float botPlateH =
        (!onBottom || useCircle)
            ? (34.0f * m.scale + (cfg.showPositionCoords ? 18.0f * m.scale : 0.0f))
            : 0.0f;

    // Right-side corners must stay below SnowRunner's native top-right tracked objective tracker,
    // including the speed/map telemetry plate rendered above bottom-anchored square/full-map boxes.
    if (!onLeft && !plan.nativeTopRightKeepout.Empty()) {
        const float minTopY = plan.nativeTopRightKeepout.maxY + topPlateH;
        if (mm.minY < minTopY) {
            const float shift = minTopY - mm.minY;
            const float maxShift =
                std::max(0.0f, (m.safeMaxY - m.margin - botPlateH) - mm.maxY);
            const float applied = std::min(shift, maxShift);
            mm.minY += applied;
            mm.maxY += applied;
        }
    }

    plan.minimapRect = mm;
    plan.minimapOuterRect =
        UiRect{mm.minX, mm.minY - topPlateH, mm.maxX, mm.maxY + botPlateH};
    plan.drawerRect = m.DrawerRectAvoidingMinimap(corner, plan.minimapOuterRect);
    return plan;
}

bool NeedsFontRebuild(float loadedForScale, float currentScale) noexcept {
    if (!std::isfinite(currentScale) || currentScale <= 0.0f) return false;
    if (!std::isfinite(loadedForScale) || loadedForScale <= 0.0f) return true;
    return (std::fabs(currentScale - loadedForScale) / loadedForScale) > 0.12f;
}

// --- HudPalette & WCAG 2.1 Contrast ---

const HudPalette& GetHudPalette(int colorTheme) noexcept {
    switch (colorTheme) {
        case static_cast<int>(HudColorTheme::ColorblindSafe): return kPaletteColorblind;
        case static_cast<int>(HudColorTheme::HighContrastSnow): return kPaletteHighContrastSnow;
        default: return kPaletteIndustrial;
    }
}

const char* GetHudThemeName(int colorTheme) noexcept {
    return GetHudPalette(colorTheme).name;
}

ImU32 CompositeOver(ImU32 fg, ImU32 bg) noexcept {
    const float a = static_cast<float>(ChannelA(fg)) / 255.0f;
    const float invA = 1.0f - a;
    const int r =
        std::clamp(static_cast<int>(std::lround(ChannelR(fg) * a + ChannelR(bg) * invA)), 0, 255);
    const int g =
        std::clamp(static_cast<int>(std::lround(ChannelG(fg) * a + ChannelG(bg) * invA)), 0, 255);
    const int b =
        std::clamp(static_cast<int>(std::lround(ChannelB(fg) * a + ChannelB(bg) * invA)), 0, 255);
    return IM_COL32(r, g, b, 255);
}

float RelativeLuminance(ImU32 color) noexcept {
    const double r = SrgbChannelToLinear(ChannelR(color));
    const double g = SrgbChannelToLinear(ChannelG(color));
    const double b = SrgbChannelToLinear(ChannelB(color));
    return static_cast<float>(0.2126 * r + 0.7152 * g + 0.0722 * b);
}

float ContrastRatio(ImU32 fg, ImU32 bg) noexcept {
    const ImU32 effFg = (ChannelA(fg) < 255u) ? CompositeOver(fg, bg) : fg;
    const float lFg = RelativeLuminance(effFg);
    const float lBg = RelativeLuminance(bg);
    const float l1 = std::max(lFg, lBg);
    const float l2 = std::min(lFg, lBg);
    return (l1 + 0.05f) / (l2 + 0.05f);
}

float ContrastRatioOverBackdrop(ImU32 fg, ImU32 panelBg, ImU32 sceneBg) noexcept {
    const ImU32 effPanel = CompositeOver(panelBg, sceneBg);
    return ContrastRatio(fg, effPanel);
}

// --- Accessible Shape/Glyph Mapping ---

SemanticMarkerStyle GetSemanticMarkerStyle(SemanticRole role, const HudPalette& palette) noexcept {
    switch (role) {
        case SemanticRole::TrackedDropoff:
            return {palette.amber, MarkerGlyphShape::Star, "[TRK]", "TRACKED", true};
        case SemanticRole::PickupWarehouse:
            return {palette.emerald, MarkerGlyphShape::TriangleUp, "[LOAD]", "PICKUP", true};
        case SemanticRole::DropoffZone:
            return {palette.warn, MarkerGlyphShape::TriangleDown, "[DROP]", "DROPOFF", false};
        case SemanticRole::CraftZone:
            return {palette.brass, MarkerGlyphShape::Hexagon, "[CRFT]", "CRAFT", true};
        case SemanticRole::GatewayPortal:
            return {palette.routeGateway, MarkerGlyphShape::DoubleChevron, "[GATE]", "GATEWAY",
                    true};
        case SemanticRole::BundledStop:
            return {palette.routeBundled, MarkerGlyphShape::Diamond, "[BND]", "BUNDLED", true};
        case SemanticRole::AcceptTask:
            return {palette.slateBlue, MarkerGlyphShape::Flag, "[ACPT]", "ACCEPT", false};
        case SemanticRole::VisitScout:
            return {palette.cyan, MarkerGlyphShape::Flag, "[VIS]", "VISIT", false};
        case SemanticRole::InfraBridge:
            return {palette.warn, MarkerGlyphShape::Shield, "[INFR]", "BRIDGE", true};
        case SemanticRole::CargoOnboardPacked:
            return {palette.emerald, MarkerGlyphShape::Square, "[PKD]", "PACKED", false};
        case SemanticRole::CargoOnboardLoose:
            return {palette.warn, MarkerGlyphShape::Diamond, "[LOOS]", "LOOSE", true};
        case SemanticRole::CargoSpilled:
            return {palette.danger, MarkerGlyphShape::WarningTriangle, "[SPIL]", "SPILLED", true};
        case SemanticRole::CargoUnlockBlocked:
            return {palette.brass, MarkerGlyphShape::Hexagon, "[LOCK]", "LOCKED", false};
        case SemanticRole::FuelStation:
            return {palette.fuelYellow, MarkerGlyphShape::Circle, "[FUEL]", "FUEL", false};
        case SemanticRole::Garage:
            return {palette.slateBlue, MarkerGlyphShape::Square, "[GRG]", "GARAGE", false};
        case SemanticRole::TrailerStore:
            return {palette.cyan, MarkerGlyphShape::Square, "[TRL]", "TRAILER", false};
        case SemanticRole::RepairRecover:
            return {palette.cyan, MarkerGlyphShape::Cross, "[REP]", "REPAIR", false};
        case SemanticRole::Watchtower:
            return {palette.cyan, MarkerGlyphShape::Circle, "[WT]", "TOWER", false};
        case SemanticRole::Upgrade:
            return {palette.brass, MarkerGlyphShape::Star, "[UPG]", "UPGRADE", false};
        case SemanticRole::HazardMud:
            return {palette.hazardMud, MarkerGlyphShape::WarningTriangle, "[MUD]", "MUD", false};
        case SemanticRole::HazardWater:
            return {palette.hazardWater, MarkerGlyphShape::WarningTriangle, "[WTR]", "WATER",
                    false};
        case SemanticRole::HazardSlope:
            return {palette.hazardSlope, MarkerGlyphShape::WarningTriangle, "[TIP]", "SLOPE", true};
        case SemanticRole::Count:
            break;
    }
    return {palette.textSecondary, MarkerGlyphShape::Circle, "[INFO]", "INFO", false};
}

void DrawSemanticGlyph(ImDrawList* dl, const ImVec2& center, float radius,
                       const SemanticMarkerStyle& style, float alpha, ImU32 outlineCol) noexcept {
    if (!dl || !std::isfinite(radius) || radius <= 0.5f || alpha <= 0.01f) return;
    const ImU32 fill = ScaleColorAlpha(style.color, alpha);
    const ImU32 outline = ScaleColorAlpha(outlineCol, alpha);
    const float strokeW = style.highPriority ? 1.55f : 1.25f;
    const float r = radius;

    switch (style.shape) {
        case MarkerGlyphShape::Star: {
            ImVec2 outer[5];
            ImVec2 inner[5];
            constexpr float kStart = -kPi * 0.5f;
            constexpr float kStep = kTwoPi / 5.0f;
            const float ro = r * 1.18f;
            const float ri = r * 0.48f;
            for (int i = 0; i < 5; ++i) {
                const float ao = kStart + kStep * static_cast<float>(i);
                const float ai = ao + kStep * 0.5f;
                outer[i] = ImVec2(center.x + std::cos(ao) * ro, center.y + std::sin(ao) * ro);
                inner[i] = ImVec2(center.x + std::cos(ai) * ri, center.y + std::sin(ai) * ri);
            }
            dl->AddConvexPolyFilled(inner, 5, fill);
            for (int i = 0; i < 5; ++i) {
                const ImVec2 prevIn = inner[(i + 4) % 5];
                dl->AddTriangleFilled(outer[i], inner[i], prevIn, fill);
                dl->AddLine(prevIn, outer[i], outline, strokeW * 0.9f);
                dl->AddLine(outer[i], inner[i], outline, strokeW * 0.9f);
            }
            break;
        }
        case MarkerGlyphShape::TriangleUp: {
            const ImVec2 a(center.x, center.y - r);
            const ImVec2 b(center.x - r * 0.92f, center.y + r * 0.78f);
            const ImVec2 c(center.x + r * 0.92f, center.y + r * 0.78f);
            dl->AddTriangleFilled(a, b, c, fill);
            dl->AddTriangle(a, b, c, outline, strokeW);
            break;
        }
        case MarkerGlyphShape::TriangleDown: {
            const ImVec2 a(center.x, center.y + r);
            const ImVec2 b(center.x - r * 0.92f, center.y - r * 0.78f);
            const ImVec2 c(center.x + r * 0.92f, center.y - r * 0.78f);
            dl->AddTriangleFilled(a, b, c, fill);
            dl->AddTriangle(a, b, c, outline, strokeW);
            break;
        }
        case MarkerGlyphShape::Diamond: {
            const ImVec2 pts[4] = {
                ImVec2(center.x, center.y - r),
                ImVec2(center.x + r, center.y),
                ImVec2(center.x, center.y + r),
                ImVec2(center.x - r, center.y),
            };
            dl->AddConvexPolyFilled(pts, 4, fill);
            dl->AddPolyline(pts, 4, outline, ImDrawFlags_Closed, strokeW);
            break;
        }
        case MarkerGlyphShape::DoubleChevron: {
            dl->AddCircleFilled(center, r, ScaleColorAlpha(IM_COL32(10, 14, 19, 232), alpha), 18);
            dl->AddCircle(center, r, fill, 18, strokeW);
            const float dx = r * 0.25f;
            const float dy = r * 0.38f;
            for (float ox : {-dx * 0.72f, dx * 0.68f}) {
                const ImVec2 chev[3] = {
                    ImVec2(center.x + ox - dx * 0.65f, center.y - dy),
                    ImVec2(center.x + ox + dx * 0.55f, center.y),
                    ImVec2(center.x + ox - dx * 0.65f, center.y + dy),
                };
                dl->AddPolyline(chev, 3, fill, 0, strokeW);
            }
            break;
        }
        case MarkerGlyphShape::Hexagon: {
            ImVec2 pts[6];
            for (int i = 0; i < 6; ++i) {
                const float ang = -kPi * 0.5f + (kTwoPi / 6.0f) * static_cast<float>(i);
                pts[i] = ImVec2(center.x + std::cos(ang) * r, center.y + std::sin(ang) * r);
            }
            dl->AddConvexPolyFilled(pts, 6, fill);
            dl->AddPolyline(pts, 6, outline, ImDrawFlags_Closed, strokeW);
            break;
        }
        case MarkerGlyphShape::Square: {
            const float hs = r * 0.88f;
            const ImVec2 p0(center.x - hs, center.y - hs);
            const ImVec2 p1(center.x + hs, center.y + hs);
            dl->AddRectFilled(p0, p1, fill, 1.8f);
            dl->AddRect(p0, p1, outline, 1.8f, 0, strokeW);
            break;
        }
        case MarkerGlyphShape::Circle: {
            dl->AddCircleFilled(center, r, fill, 16);
            dl->AddCircle(center, r, outline, 16, strokeW);
            break;
        }
        case MarkerGlyphShape::Cross: {
            const float arm = r * 0.92f;
            const float halfThick = std::max(1.5f, r * 0.32f);
            dl->AddRectFilled(ImVec2(center.x - halfThick, center.y - arm),
                              ImVec2(center.x + halfThick, center.y + arm), fill, 1.0f);
            dl->AddRectFilled(ImVec2(center.x - arm, center.y - halfThick),
                              ImVec2(center.x + arm, center.y + halfThick), fill, 1.0f);
            dl->AddRect(ImVec2(center.x - halfThick, center.y - arm),
                        ImVec2(center.x + halfThick, center.y + arm), outline, 1.0f, 0, 1.0f);
            dl->AddRect(ImVec2(center.x - arm, center.y - halfThick),
                        ImVec2(center.x + arm, center.y + halfThick), outline, 1.0f, 0, 1.0f);
            break;
        }
        case MarkerGlyphShape::Flag: {
            const float px = center.x - r * 0.42f;
            dl->AddLine(ImVec2(px, center.y + r), ImVec2(px, center.y - r),
                        ScaleColorAlpha(IM_COL32(240, 244, 248, 245), alpha), 1.6f);
            dl->AddTriangleFilled(ImVec2(px, center.y - r),
                                  ImVec2(center.x + r * 0.92f, center.y - r * 0.35f),
                                  ImVec2(px, center.y + r * 0.18f), fill);
            break;
        }
        case MarkerGlyphShape::WarningTriangle: {
            const ImVec2 a(center.x, center.y - r);
            const ImVec2 b(center.x - r * 0.96f, center.y + r * 0.82f);
            const ImVec2 c(center.x + r * 0.96f, center.y + r * 0.82f);
            dl->AddTriangleFilled(a, b, c, fill);
            dl->AddTriangle(a, b, c, outline, strokeW);
            const ImU32 mark = ScaleColorAlpha(IM_COL32(10, 12, 16, 245), alpha);
            dl->AddLine(ImVec2(center.x, center.y - r * 0.42f),
                        ImVec2(center.x, center.y + r * 0.20f), mark,
                        std::max(1.4f, r * 0.22f));
            dl->AddCircleFilled(ImVec2(center.x, center.y + r * 0.50f),
                                std::max(1.0f, r * 0.14f), mark, 8);
            break;
        }
        case MarkerGlyphShape::Shield: {
            const ImVec2 pts[5] = {
                ImVec2(center.x - r * 0.78f, center.y - r * 0.85f),
                ImVec2(center.x + r * 0.78f, center.y - r * 0.85f),
                ImVec2(center.x + r * 0.78f, center.y + r * 0.10f),
                ImVec2(center.x, center.y + r),
                ImVec2(center.x - r * 0.78f, center.y + r * 0.10f),
            };
            dl->AddConvexPolyFilled(pts, 5, fill);
            dl->AddPolyline(pts, 5, outline, ImDrawFlags_Closed, strokeW);
            break;
        }
    }
}

// --- Zero-Alloc FitTextCache ---

FitTextCache::FitTextCache() {
    scratchBounds_.reserve(256);
    for (Entry& e : entries_) {
        e.keyText.reserve(64);
        e.fittedText.reserve(64);
    }
}

void FitTextCache::Clear() noexcept {
    for (Entry& e : entries_) {
        e.occupied = false;
        e.font = nullptr;
        e.fontSizeQ = 0;
        e.maxWidthQ = 0;
        e.hash = 0;
        e.lastUsedTick = 0;
        e.keyText.clear();
        e.fittedText.clear();
    }
    clock_ = 0;
    occupiedCount_ = 0;
}

uint64_t FitTextCache::HashKey(const ImFont* font, int32_t fontSizeQ, int32_t maxWidthQ,
                               std::string_view text) noexcept {
    uint64_t h = 14695981039346656037ULL;
    auto mix = [&](uint64_t v) {
        h ^= v;
        h *= 1099511628211ULL;
    };
    mix(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(font)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(fontSizeQ)));
    mix(static_cast<uint64_t>(static_cast<uint32_t>(maxWidthQ)));
    for (unsigned char c : text) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    // Final avalanche mix so low bits select cache sets uniformly
    h ^= (h >> 33);
    h *= 0xff51afd7ed558ccdULL;
    h ^= (h >> 33);
    return h;
}

void FitTextCache::CollectUtf8Boundaries(std::string_view text, std::vector<size_t>& outBounds) {
    outBounds.clear();
    outBounds.push_back(0);

    size_t pos = 0;
    const size_t n = text.size();
    while (pos < n) {
        const uint8_t c0 = static_cast<uint8_t>(text[pos]);
        size_t len = 0;
        if (c0 < 0x80u) {
            len = 1;
        } else if (c0 >= 0xC2u && c0 <= 0xDFu) {
            if (pos + 2 > n) break;
            const uint8_t c1 = static_cast<uint8_t>(text[pos + 1]);
            if ((c1 & 0xC0u) != 0x80u) break;
            len = 2;
        } else if (c0 >= 0xE0u && c0 <= 0xEFu) {
            if (pos + 3 > n) break;
            const uint8_t c1 = static_cast<uint8_t>(text[pos + 1]);
            const uint8_t c2 = static_cast<uint8_t>(text[pos + 2]);
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) break;
            if (c0 == 0xE0u && c1 < 0xA0u) break;   // overlong 3-byte
            if (c0 == 0xEDu && c1 >= 0xA0u) break;  // UTF-16 surrogate
            len = 3;
        } else if (c0 >= 0xF0u && c0 <= 0xF4u) {
            if (pos + 4 > n) break;
            const uint8_t c1 = static_cast<uint8_t>(text[pos + 1]);
            const uint8_t c2 = static_cast<uint8_t>(text[pos + 2]);
            const uint8_t c3 = static_cast<uint8_t>(text[pos + 3]);
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) break;
            if (c0 == 0xF0u && c1 < 0x90u) break;   // overlong 4-byte
            if (c0 == 0xF4u && c1 >= 0x90u) break;  // > U+10FFFF
            len = 4;
        } else {
            break;  // invalid lead byte or stray continuation
        }
        pos += len;
        outBounds.push_back(pos);
    }
}

void FitTextCache::ComputeFittedText(ImFont* font, float fontSize, std::string_view text,
                                     float maxWidth, std::string& out) {
    out.clear();
    CollectUtf8Boundaries(text, scratchBounds_);
    const size_t validEnd = scratchBounds_.empty() ? 0 : scratchBounds_.back();
    if (validEnd == 0) return;

    const char* begin = text.data();
    const float fullW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, begin, begin + validEnd).x;
    if (fullW <= maxWidth) {
        out.assign(begin, validEnd);
        return;
    }

    static constexpr char kEllipsis[4] = "...";
    const float ellW =
        font->CalcTextSizeA(fontSize, 1e6f, 0.0f, kEllipsis, kEllipsis + 3).x;
    if (ellW >= maxWidth) return;

    size_t lo = 0;
    size_t hi = scratchBounds_.size() - 1;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo + 1) / 2;
        const size_t byteLen = scratchBounds_[mid];
        const float w = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, begin, begin + byteLen).x;
        if (w + ellW <= maxWidth) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }

    while (lo > 0) {
        size_t cut = scratchBounds_[lo];
        while (cut > 0 && begin[cut - 1] == ' ') {
            --cut;
        }
        if (cut == 0) cut = scratchBounds_[lo];
        out.assign(begin, cut);
        out.append(kEllipsis, 3);
        const float totalW =
            font->CalcTextSizeA(fontSize, 1e6f, 0.0f, out.data(), out.data() + out.size()).x;
        if (totalW <= maxWidth) return;
        --lo;
    }
    out.clear();
}

std::string_view FitTextCache::FitText(ImFont* font, float fontSize, std::string_view text,
                                       float maxWidth) {
    if (!font || text.empty() || !std::isfinite(fontSize) || fontSize <= 0.0f ||
        !std::isfinite(maxWidth) || maxWidth <= 4.0f) {
        return {};
    }

    const int32_t fontSizeQ =
        static_cast<int32_t>(std::lround(std::clamp(fontSize, 1.0f, 512.0f) * 4.0f));
    const float clampedMaxW = std::min(maxWidth, 16384.0f);
    const int32_t maxWidthQ = static_cast<int32_t>(std::floor(clampedMaxW * 2.0f));
    if (maxWidthQ <= 8) return {};

    const uint64_t hash = HashKey(font, fontSizeQ, maxWidthQ, text);
    const size_t setIdx = static_cast<size_t>(hash & (kNumSets - 1));
    const size_t base = setIdx * kWays;

    size_t victimIdx = base;
    uint64_t oldestTick = UINT64_MAX;
    bool foundEmpty = false;

    for (size_t w = 0; w < kWays; ++w) {
        Entry& e = entries_[base + w];
        if (e.occupied) {
            if (e.hash == hash && e.font == font && e.fontSizeQ == fontSizeQ &&
                e.maxWidthQ == maxWidthQ && e.keyText == text) {
                e.lastUsedTick = ++clock_;
                ++hits_;
                return std::string_view(e.fittedText);
            }
            if (!foundEmpty && e.lastUsedTick < oldestTick) {
                oldestTick = e.lastUsedTick;
                victimIdx = base + w;
            }
        } else if (!foundEmpty) {
            foundEmpty = true;
            victimIdx = base + w;
        }
    }

    ++misses_;
    Entry& victim = entries_[victimIdx];
    if (!victim.occupied) {
        victim.occupied = true;
        ++occupiedCount_;
    }
    victim.font = font;
    victim.fontSizeQ = fontSizeQ;
    victim.maxWidthQ = maxWidthQ;
    victim.hash = hash;
    victim.lastUsedTick = ++clock_;
    victim.keyText.assign(text.data(), text.size());

    const float effFontSz = static_cast<float>(fontSizeQ) * 0.25f;
    const float effMaxW = static_cast<float>(maxWidthQ) * 0.5f;
    ComputeFittedText(font, effFontSz, text, effMaxW, victim.fittedText);
    return std::string_view(victim.fittedText);
}

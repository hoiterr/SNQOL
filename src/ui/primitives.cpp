// SPDX-License-Identifier: MIT
// Theme palette, layout metrics, text fitting, formatters, icons, and map geometry primitives.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace ui_internal {

using ui_art::DrawAtlasSprite;
using ui_art::DrawIconFuelDrop;
using ui_art::HudSprite;
using ui_art::ScaleAlpha;
using ui_art::kPi;
using ui_art::kTwoPi;

UiThemeColors BuildThemeColors(int colorTheme) noexcept {
    UiThemeColors t;

    // Theme 0: SnowRunner "Field-Instrument" palette (warm matte carbon, bone ink, gold, sage).
    t.glassTint = IM_COL32(15, 16, 18, 174);
    t.glassTintSolid = IM_COL32(16, 17, 19, 222);
    t.glassModal = IM_COL32(14, 15, 17, 238);
    t.modalBackdrop = IM_COL32(6, 7, 9, 162);
    t.bgRecessed = IM_COL32(10, 11, 13, 228);
    t.bgPill = IM_COL32(25, 26, 29, 220);
    t.bgPlateDark = IM_COL32(10, 13, 17, 198);
    t.bgBadgeDark = IM_COL32(12, 16, 24, 245);
    t.bgBadgeTracked = IM_COL32(16, 20, 28, 240);
    t.bgMicroLabel = IM_COL32(14, 15, 17, 216);
    t.bgQuickWinBadge = IM_COL32(14, 15, 17, 224);
    t.bgZonePlate = IM_COL32(10, 14, 19, 234);
    t.bgZoneHalo = IM_COL32(4, 6, 10, 195);
    t.bgPinFill = IM_COL32(10, 14, 20, 185);
    t.bgNorthBadge = IM_COL32(14, 15, 17, 228);
    t.bgScaleBar = IM_COL32(10, 13, 18, 212);
    t.bgZoomBadge = IM_COL32(10, 14, 21, 218);
    t.bgKeycap = IM_COL32(8, 10, 13, 210);
    t.bgKeycapBoard = IM_COL32(10, 13, 18, 225);
    t.bgSlotEmpty = IM_COL32(8, 10, 13, 232);
    t.bgRingFill = IM_COL32(8, 12, 16, 170);
    t.bgCheckFill = IM_COL32(8, 11, 16, 175);
    t.bgCrateBorder = IM_COL32(8, 10, 14, 232);
    t.bgCrateSeam = IM_COL32(14, 16, 20, 210);

    t.shadowTextFar = IM_COL32(4, 6, 10, 185);
    t.shadowTextNear = IM_COL32(0, 0, 0, 235);
    t.shadowDiscOuter = IM_COL32(0, 0, 0, 42);
    t.shadowDiscInner = IM_COL32(0, 0, 0, 78);
    t.shadowRectDrop = IM_COL32(0, 0, 0, 95);
    t.shadowInsetLine = IM_COL32(0, 0, 0, 180);
    t.outlineDark = IM_COL32(6, 10, 14, 230);
    t.arrowOutline = IM_COL32(0, 0, 0, 200);
    t.roadCasingDash = IM_COL32(6, 10, 16, 150);
    t.roadCasingSolid = IM_COL32(6, 10, 16, 200);
    t.roadCasingChev = IM_COL32(6, 10, 16, 210);
    t.breadcrumbCasing = IM_COL32(8, 10, 14, 255);
    t.border = IM_COL32(238, 236, 228, 30);
    t.borderStrong = IM_COL32(238, 236, 228, 62);
    t.divider = IM_COL32(238, 236, 228, 18);

    t.textPrimary = IM_COL32(244, 242, 236, 255);
    t.textSecondary = IM_COL32(190, 188, 180, 244);
    t.textMuted = IM_COL32(134, 133, 128, 228);
    t.dangerTextBright = IM_COL32(252, 148, 140, 255);

    t.amber = IM_COL32(236, 184, 52, 255);
    t.emerald = IM_COL32(104, 204, 144, 255);
    t.cyan = IM_COL32(124, 190, 224, 255);
    t.slateBlue = IM_COL32(132, 176, 218, 255);
    t.warn = IM_COL32(235, 122, 46, 255);
    t.danger = IM_COL32(224, 72, 64, 255);
    t.violet = IM_COL32(218, 166, 82, 255);
    t.fuelYellow = IM_COL32(234, 196, 68, 255);
    t.quickWin = IM_COL32(163, 230, 53, 255);
    t.white = IM_COL32(255, 255, 255, 255);

    t.ribbonSpeedTop = IM_COL32(34, 38, 44, 225);
    t.ribbonSpeedBot = IM_COL32(20, 22, 26, 235);
    t.ribbonSpeedBorder = IM_COL32(236, 234, 226, 48);
    t.ribbonSpeedStripe = IM_COL32(236, 184, 52, 16);
    t.ribbonArrowTop = IM_COL32(22, 25, 30, 225);
    t.ribbonArrowBot = IM_COL32(11, 13, 16, 238);
    t.ribbonPinTop = IM_COL32(20, 24, 30, 242);
    t.ribbonPinBot = IM_COL32(11, 13, 17, 248);
    t.ribbonRankTop = IM_COL32(34, 38, 44, 210);
    t.ribbonRankBot = IM_COL32(18, 20, 24, 220);
    t.ribbonGoldBot = IM_COL32(190, 140, 32, 235);
    t.tagOverloadBot = IM_COL32(198, 92, 28, 245);
    t.tagUnpackedBot = IM_COL32(176, 122, 24, 242);
    t.tagBorderLight = IM_COL32(255, 224, 178, 120);
    t.tagStripeDark = IM_COL32(20, 12, 6, 70);
    t.looseSlotTint = IM_COL32(240, 154, 42, 34);
    t.progressTrack = IM_COL32(236, 234, 226, 62);
    t.topoAccentTint = IM_COL32(255, 255, 255, 28);
    t.topoHeaderTint = IM_COL32(255, 255, 255, 42);

    t.mapDiscBg = IM_COL32(9, 12, 17, 224);
    t.bezelRing = IM_COL32(14, 16, 20, 236);
    t.bezelInner = IM_COL32(236, 234, 226, 78);
    t.bezelOuter = IM_COL32(236, 234, 226, 54);
    t.bezelTickMajor = IM_COL32(240, 238, 230, 165);
    t.bezelTickMid = IM_COL32(236, 234, 226, 95);
    t.bezelTickMinor = IM_COL32(236, 234, 226, 48);
    t.arcTrack = IM_COL32(255, 255, 255, 28);
    t.arcTickZero = IM_COL32(255, 255, 255, 80);
    t.arcTickMinor = IM_COL32(255, 255, 255, 42);
    t.tiltNeutral = IM_COL32(203, 213, 225, 115);
    t.playerAtlasTint = IM_COL32(252, 250, 244, 255);
    t.playerFill = IM_COL32(248, 250, 252, 255);
    t.playerStroke = IM_COL32(15, 23, 42, 220);
    t.playerOutline = IM_COL32(9, 12, 16, 245);

    t.tapeBgEdge = IM_COL32(10, 12, 16, 178);
    t.tapeBgCenter = IM_COL32(12, 14, 18, 232);
    t.tapeRuleEdge = IM_COL32(238, 236, 228, 28);
    t.tapeRuleCenter = IM_COL32(238, 236, 228, 84);
    t.tapeWing = IM_COL32(238, 236, 228, 86);

    t.trackedFallbackLeg = IM_COL32(244, 184, 37, 150);
    t.routePulseBase = IM_COL32(236, 250, 255, 255);
    t.routeRevealTip = IM_COL32(246, 252, 255, 240);
    t.surfaceDirtAmber = IM_COL32(236, 146, 52, 248);
    t.surfaceDirtOther = IM_COL32(236, 174, 68, 248);
    t.surfaceMud = IM_COL32(232, 82, 62, 255);
    t.surfaceTarmacLegend = IM_COL32(72, 214, 255, 255);
    t.surfaceDirtLegend = IM_COL32(246, 186, 62, 255);
    t.surfaceMudLegend = IM_COL32(236, 92, 68, 255);
    t.breadcrumbClean = IM_COL32(96, 202, 246, 255);
    t.breadcrumbMud = IM_COL32(238, 168, 56, 255);
    t.breadcrumbTilt = IM_COL32(236, 78, 68, 255);
    t.breadcrumbLegend = IM_COL32(238, 128, 72, 225);
    t.mudDotBg = IM_COL32(10, 12, 16, 225);
    t.mudDotOuter = IM_COL32(236, 92, 68, 245);
    t.mudDotInner = IM_COL32(246, 178, 72, 255);
    t.builtBridge = IM_COL32(36, 206, 140, 235);

    t.glyphFuel = t.fuelYellow;
    t.glyphGarage = IM_COL32(82, 162, 255, 245);
    t.glyphTrailerStore = IM_COL32(94, 214, 208, 245);
    t.glyphGateway = IM_COL32(210, 222, 236, 245);
    t.glyphWarehouse = IM_COL32(52, 214, 146, 245);
    t.glyphCraftYard = IM_COL32(146, 152, 255, 245);
    t.glyphWatchtower = IM_COL32(68, 216, 255, 245);
    t.glyphUpgrade = IM_COL32(196, 134, 255, 245);
    t.glyphDropoff = IM_COL32(255, 146, 56, 235);
    t.glyphObjective = IM_COL32(255, 102, 152, 235);
    t.glyphGarageExit = IM_COL32(82, 128, 214, 210);
    t.waypointDefault = IM_COL32(235, 240, 245, 240);
    t.flagPole = IM_COL32(235, 240, 245, 240);

    if (colorTheme == 1) {
        // Theme 1: Colorblind-Safe (Okabe-Ito inspired high-luminance separation; avoids red/green clash)
        t.amber = IM_COL32(240, 192, 48, 255);
        t.emerald = IM_COL32(48, 196, 178, 255);
        t.cyan = IM_COL32(86, 188, 244, 255);
        t.slateBlue = IM_COL32(118, 162, 240, 255);
        t.warn = IM_COL32(238, 138, 24, 255);
        t.danger = IM_COL32(228, 76, 156, 255);
        t.dangerTextBright = IM_COL32(255, 168, 214, 255);
        t.violet = IM_COL32(204, 142, 230, 255);
        t.fuelYellow = IM_COL32(246, 224, 68, 255);
        t.quickWin = IM_COL32(88, 220, 236, 255);

        t.surfaceDirtAmber = IM_COL32(242, 164, 42, 250);
        t.surfaceDirtOther = IM_COL32(242, 184, 64, 250);
        t.surfaceMud = IM_COL32(228, 76, 156, 255);
        t.surfaceTarmacLegend = IM_COL32(86, 188, 244, 255);
        t.surfaceDirtLegend = IM_COL32(242, 184, 64, 255);
        t.surfaceMudLegend = IM_COL32(228, 76, 156, 255);
        t.breadcrumbClean = IM_COL32(86, 188, 244, 255);
        t.breadcrumbMud = IM_COL32(242, 164, 42, 255);
        t.breadcrumbTilt = IM_COL32(228, 76, 156, 255);
        t.breadcrumbLegend = IM_COL32(242, 164, 42, 230);
        t.mudDotOuter = IM_COL32(228, 76, 156, 248);
        t.mudDotInner = IM_COL32(246, 224, 68, 255);
        t.builtBridge = IM_COL32(48, 196, 178, 240);

        t.glyphFuel = t.fuelYellow;
        t.glyphWarehouse = t.emerald;
        t.glyphDropoff = t.warn;
        t.glyphObjective = t.danger;
    } else if (colorTheme == 2) {
        // Theme 2: High-Contrast Snow (opaque obsidian plates, crisp white ink, bold borders)
        t.glassTint = IM_COL32(8, 10, 14, 228);
        t.glassTintSolid = IM_COL32(8, 10, 14, 246);
        t.glassModal = IM_COL32(6, 8, 12, 250);
        t.modalBackdrop = IM_COL32(4, 6, 10, 196);
        t.bgRecessed = IM_COL32(4, 6, 9, 246);
        t.bgPill = IM_COL32(16, 19, 24, 244);
        t.bgPlateDark = IM_COL32(5, 7, 11, 242);
        t.bgBadgeDark = IM_COL32(6, 9, 14, 252);
        t.bgMicroLabel = IM_COL32(6, 8, 12, 244);
        t.bgQuickWinBadge = IM_COL32(6, 8, 12, 246);
        t.bgZonePlate = IM_COL32(6, 8, 12, 248);
        t.bgNorthBadge = IM_COL32(6, 8, 12, 248);
        t.bgScaleBar = IM_COL32(6, 8, 12, 242);
        t.bgZoomBadge = IM_COL32(6, 8, 12, 244);
        t.bgKeycap = IM_COL32(5, 7, 10, 240);
        t.bgKeycapBoard = IM_COL32(5, 7, 11, 245);
        t.bgSlotEmpty = IM_COL32(5, 7, 10, 246);

        t.border = IM_COL32(246, 248, 252, 86);
        t.borderStrong = IM_COL32(246, 248, 252, 136);
        t.divider = IM_COL32(246, 248, 252, 54);

        t.textPrimary = IM_COL32(255, 255, 255, 255);
        t.textSecondary = IM_COL32(222, 226, 234, 252);
        t.textMuted = IM_COL32(174, 180, 192, 240);
        t.dangerTextBright = IM_COL32(255, 152, 144, 255);

        t.amber = IM_COL32(255, 200, 48, 255);
        t.emerald = IM_COL32(72, 232, 152, 255);
        t.cyan = IM_COL32(96, 214, 255, 255);
        t.slateBlue = IM_COL32(128, 190, 252, 255);
        t.warn = IM_COL32(255, 134, 42, 255);
        t.danger = IM_COL32(252, 74, 68, 255);
        t.violet = IM_COL32(242, 186, 88, 255);
        t.fuelYellow = IM_COL32(255, 218, 64, 255);
        t.quickWin = IM_COL32(172, 246, 56, 255);

        t.tapeBgEdge = IM_COL32(6, 8, 12, 176);
        t.tapeBgCenter = IM_COL32(6, 8, 12, 232);
        t.tapeRuleEdge = IM_COL32(248, 250, 255, 72);
        t.tapeRuleCenter = IM_COL32(248, 250, 255, 148);
        t.tapeWing = IM_COL32(248, 250, 255, 142);

        t.bezelRing = IM_COL32(6, 8, 12, 250);
        t.bezelInner = IM_COL32(248, 250, 255, 136);
        t.bezelOuter = IM_COL32(248, 250, 255, 108);
        t.arcTrack = IM_COL32(255, 255, 255, 62);
        t.glyphFuel = t.fuelYellow;
    }

    return t;
}

UiLayoutMetrics ComputeLayoutMetrics(const ImVec2& displaySize, const Config& cfg) noexcept {
    UiLayoutMetrics m;
    m.displayW = (std::isfinite(displaySize.x) && displaySize.x > 100.0f) ? displaySize.x : 1920.0f;
    m.displayH = (std::isfinite(displaySize.y) && displaySize.y > 100.0f) ? displaySize.y : 1080.0f;

    m.resScale = m.displayH / 1080.0f;
    m.userScale = std::clamp(std::isfinite(cfg.hudScale) ? cfg.hudScale : 1.0f, 0.70f, 1.75f);
    m.uiScale = std::clamp(m.resScale * m.userScale, 0.65f, 2.25f);
    m.hudScale = m.uiScale;

    const float maxAspect = (std::isfinite(cfg.hudMaxAspect) && cfg.hudMaxAspect > 0.0f)
                                ? std::clamp(cfg.hudMaxAspect, 1.25f, 4.0f)
                                : 0.0f;
    if (maxAspect > 0.0f && m.displayW > m.displayH * maxAspect + 1.0f) {
        m.safeW = m.displayH * maxAspect;
        m.safeX0 = (m.displayW - m.safeW) * 0.5f;
        m.safeX1 = m.safeX0 + m.safeW;
    } else {
        m.safeX0 = 0.0f;
        m.safeX1 = m.displayW;
        m.safeW = m.displayW;
    }
    m.safeCenterX = (m.safeX0 + m.safeX1) * 0.5f;
    return m;
}

bool HasType(const Zone& z, const char* type) {
    if (z.typeMask != 0 && type) {
        if (std::strcmp(type, "pickup") == 0) return (z.typeMask & kZoneBitPickup) != 0;
        if (std::strcmp(type, "pickup_manual") == 0) return (z.typeMask & kZoneBitPickupManual) != 0;
        if (std::strcmp(type, "dropoff") == 0) return (z.typeMask & kZoneBitDropoff) != 0;
        if (std::strcmp(type, "objective") == 0) return (z.typeMask & kZoneBitObjective) != 0;
        if (std::strcmp(type, "objective_cargo") == 0)
            return (z.typeMask & kZoneBitObjectiveCargo) != 0;
        if (std::strcmp(type, "garage") == 0) return (z.typeMask & kZoneBitGarage) != 0;
        if (std::strcmp(type, "garage_exit") == 0) return (z.typeMask & kZoneBitGarageExit) != 0;
        if (std::strcmp(type, "fuel") == 0) return (z.typeMask & kZoneBitFuel) != 0;
        if (std::strcmp(type, "refuel") == 0) return (z.typeMask & kZoneBitRefuel) != 0;
        if (std::strcmp(type, "trailer") == 0) return (z.typeMask & kZoneBitTrailer) != 0;
        if (std::strcmp(type, "watchpoint") == 0) return (z.typeMask & kZoneBitWatchpoint) != 0;
        if (std::strcmp(type, "upgrade") == 0) return (z.typeMask & kZoneBitUpgrade) != 0;
        if (std::strcmp(type, "gateway") == 0) return (z.typeMask & kZoneBitGateway) != 0;
        if (std::strcmp(type, "gateway_winch") == 0)
            return (z.typeMask & kZoneBitGatewayWinch) != 0;
    }
    return std::find(z.types.begin(), z.types.end(), type) != z.types.end();
}

std::string Shorten(const std::string& value, size_t limit) {
    return ShortenUtf8(value, limit);
}

std::string FitText(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (text.empty() || maxWidth <= 4.0f || !font) return {};
    const char* begin = text.data();
    const char* end = begin + text.size();
    if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, begin, end).x <= maxWidth) return text;
    static constexpr const char kEll[] = "...";
    const float ellW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, kEll, kEll + 3).x;
    if (ellW >= maxWidth) return {};

    // Collect valid UTF-8 codepoint boundaries using a stack scratch buffer (0 heap allocs for <=255 bytes).
    constexpr size_t kStackCap = 256;
    size_t stackBounds[kStackCap];
    size_t boundCount = 0;
    thread_local std::vector<size_t> heapBounds;
    const bool useHeap = (text.size() >= kStackCap);
    if (useHeap) {
        heapBounds.clear();
        if (heapBounds.capacity() < text.size() + 1) heapBounds.reserve(text.size() + 1);
        heapBounds.push_back(0);
    } else {
        stackBounds[boundCount++] = 0;
    }

    size_t pos = 0;
    while (pos < text.size()) {
        const size_t next = Utf8SafePrefixBytes(text, pos + 1);
        if (next > pos) {
            pos = next;
        } else {
            const unsigned char c = static_cast<unsigned char>(text[pos]);
            size_t step = 1;
            if ((c & 0xE0) == 0xC0) step = 2;
            else if ((c & 0xF0) == 0xE0) step = 3;
            else if ((c & 0xF8) == 0xF0) step = 4;
            if (pos + step > text.size()) break;
            const size_t verified = Utf8SafePrefixBytes(text, pos + step);
            if (verified <= pos) break;
            pos = verified;
        }
        if (useHeap) {
            heapBounds.push_back(pos);
        } else if (boundCount < kStackCap) {
            stackBounds[boundCount++] = pos;
        } else {
            break;
        }
    }

    const size_t* bounds = useHeap ? heapBounds.data() : stackBounds;
    const size_t nBounds = useHeap ? heapBounds.size() : boundCount;
    if (nBounds <= 1) return {};

    size_t lo = 0;
    size_t hi = nBounds - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, begin, begin + bounds[mid]).x + ellW <=
            maxWidth) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    if (bounds[lo] == 0) return {};
    std::string out;
    out.reserve(bounds[lo] + 3);
    out.append(begin, bounds[lo]);
    out.append(kEll, 3);
    return out;
}

std::string FormatDist(float meters, bool metric) {
    char buf[32];
    const float m = std::max(0.0f, meters);
    if (metric) {
        if (m < 950.0f) std::snprintf(buf, sizeof(buf), "%.0f m", m);
        else std::snprintf(buf, sizeof(buf), "%.1f km", m / 1000.0f);
    } else {
        const float ft = m * 3.28084f;
        if (ft < 1000.0f) std::snprintf(buf, sizeof(buf), "%.0f ft", ft);
        else std::snprintf(buf, sizeof(buf), "%.1f mi", m * 0.000621371f);
    }
    return buf;
}

std::string FormatDistCompact(float meters, bool metric) {
    char buf[24];
    const float m = std::max(0.0f, meters);
    if (metric) {
        if (m < 950.0f) std::snprintf(buf, sizeof(buf), "%.0fm", m);
        else std::snprintf(buf, sizeof(buf), "%.1fk", m / 1000.0f);
    } else {
        const float ft = m * 3.28084f;
        if (ft < 1000.0f) std::snprintf(buf, sizeof(buf), "%.0fft", ft);
        else std::snprintf(buf, sizeof(buf), "%.1fmi", m * 0.000621371f);
    }
    return buf;
}

std::string FormatSpeed(float kmh, bool metric) {
    char buf[24];
    if (metric) std::snprintf(buf, sizeof(buf), "%.0f km/h", kmh);
    else std::snprintf(buf, sizeof(buf), "%.0f mph", kmh * 0.621371f);
    return buf;
}

std::string FormatSlotsTag(int totalSlots, bool hasLogs) {
    if (totalSlots <= 0 && !hasLogs) return {};
    if (totalSlots > 0 && hasLogs) return std::to_string(totalSlots) + "S+LOG";
    if (hasLogs) return "LOG";
    return std::to_string(totalSlots) + "s";
}

void DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, ImU32 col,
                    const char* text, const UiThemeColors& theme) {
    if (!text || !*text) return;
    const float alphaScale = ((col >> IM_COL32_A_SHIFT) & 0xFF) * (1.0f / 255.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + 1.2f, pos.y + 1.8f),
                ScaleAlpha(theme.shadowTextFar, alphaScale), text);
    dl->AddText(font, fontSize, ImVec2(pos.x + 0.6f, pos.y + 0.8f),
                ScaleAlpha(theme.shadowTextNear, alphaScale), text);
    dl->AddText(font, fontSize, pos, col, text);
}

void DrawHairline(ImDrawList* dl, float x0, float x1, float y, const UiThemeColors& theme,
                  float alpha) {
    dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), ScaleAlpha(theme.divider, alpha), 1.0f);
}

ImVec2 DrawBadge(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, const char* text,
                 ImU32 bg, ImU32 fg, ImU32 border) {
    const ImVec2 ts = font->CalcTextSizeA(fontSize, 1600.0f, 0.0f, text);
    const float padX = 5.5f;
    const float padY = 1.5f;
    const ImVec2 bmax(pos.x + ts.x + padX * 2.0f, pos.y + ts.y + padY * 2.0f);
    dl->AddRectFilled(pos, bmax, bg, 2.5f);
    if (border != 0) dl->AddRect(pos, bmax, border, 2.5f, 0, 1.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + padX, pos.y + padY), fg, text);
    return ImVec2(bmax.x - pos.x, bmax.y - pos.y);
}

void DrawIconPortal(ImDrawList* dl, const ImVec2& c, float r, ImU32 col,
                    const UiThemeColors& theme, ImTextureID atlasTex) {
    if (atlasTex) {
        const float hs = r * 1.55f;
        const float a = ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::GatewayPortal, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs), ScaleAlpha(theme.white, a));
        return;
    }
    dl->PathArcTo(ImVec2(c.x, c.y - r * 0.1f), r * 0.78f, kPi, kTwoPi, 10);
    dl->PathLineTo(ImVec2(c.x + r * 0.78f, c.y + r * 0.88f));
    dl->PathStroke(col, 0, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.78f, c.y - r * 0.1f),
                ImVec2(c.x - r * 0.78f, c.y + r * 0.88f), col, 1.5f);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.88f), ImVec2(c.x, c.y + r * 0.05f), col, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
    dl->AddLine(ImVec2(c.x + r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
}

void DrawIconCheck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col,
                   const UiThemeColors& theme, ImTextureID atlasTex) {
    if (atlasTex) {
        const float hs = r * 1.35f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::CheckSeal, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs), col);
        return;
    }
    dl->AddCircleFilled(c, r * 0.92f, theme.bgCheckFill, 14);
    dl->AddCircle(c, r * 0.92f, ScaleAlpha(col, 0.55f), 14, 1.3f);
    const ImVec2 pts[3] = {
        ImVec2(c.x - r * 0.44f, c.y + r * 0.04f),
        ImVec2(c.x - r * 0.10f, c.y + r * 0.38f),
        ImVec2(c.x + r * 0.48f, c.y - r * 0.32f),
    };
    dl->AddPolyline(pts, 3, col, 0, 1.8f);
}

void DrawBearingArrow(ImDrawList* dl, const ImVec2& center, float radius, float relAngleRad,
                      ImU32 color, const UiThemeColors& theme) {
    const ImVec2 dir(std::sin(relAngleRad), -std::cos(relAngleRad));
    const ImVec2 right(-dir.y, dir.x);
    const ImVec2 tip(center.x + dir.x * radius, center.y + dir.y * radius);
    const ImVec2 left(center.x - dir.x * (radius * 0.7f) + right.x * (radius * 0.72f),
                      center.y - dir.y * (radius * 0.7f) + right.y * (radius * 0.72f));
    const ImVec2 tail(center.x - dir.x * (radius * 0.35f),
                      center.y - dir.y * (radius * 0.35f));
    const ImVec2 rpt(center.x - dir.x * (radius * 0.7f) - right.x * (radius * 0.72f),
                     center.y - dir.y * (radius * 0.7f) - right.y * (radius * 0.72f));
    const ImVec2 pts[4] = {tip, left, tail, rpt};
    dl->AddConvexPolyFilled(pts, 4, color);
    dl->AddPolyline(pts, 4, theme.arrowOutline, ImDrawFlags_Closed, 1.0f);
}

namespace {

template <typename EvalFn>
void ClipPolygonHalfPlane(const std::vector<HudMapVertScratch>& in,
                          std::vector<HudMapVertScratch>& out, EvalFn&& eval) {
    out.clear();
    if (in.empty()) return;
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        const HudMapVertScratch& a = in[i];
        const HudMapVertScratch& b = in[(i + 1) % n];
        const float fa = eval(a.u, a.v);
        const float fb = eval(b.u, b.v);
        const bool ina = fa >= 0.0f;
        const bool inb = fb >= 0.0f;
        if (ina && inb) {
            out.push_back(b);
        } else if (ina && !inb) {
            const float t = fa / (fa - fb);
            out.push_back(HudMapVertScratch{a.x + t * (b.x - a.x), a.y + t * (b.y - a.y),
                                            a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)});
        } else if (!ina && inb) {
            const float t = fa / (fa - fb);
            out.push_back(HudMapVertScratch{a.x + t * (b.x - a.x), a.y + t * (b.y - a.y),
                                            a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)});
            out.push_back(b);
        }
    }
}

}  // namespace

void DrawTexturedMapPoly(ImDrawList* dl, ImTextureID texture, const ImVec2& center, float half,
                         bool circular, float mapPx, float mapPz, float c, float s, float mpp,
                         float mirrorX, float mapX, float mapZ, ImU32 tint,
                         HudRuntimeState::FrameScratch& scratch) {
    if (!texture || mapX <= 0.0f || mapZ <= 0.0f || (tint & IM_COL32_A_MASK) == 0) return;

    const float hx = mapX * 0.5f;
    const float hz = mapZ * 0.5f;
    auto screenToUv = [&](float px, float py) -> ImVec2 {
        const float sx = px - center.x;
        const float sy = py - center.y;
        const float rx = (sx * mpp) / mirrorX;
        const float ry = sy * mpp;
        const float dx = c * rx - s * ry;
        const float dz = s * rx + c * ry;
        const float wx = mapPx + dx;
        const float wz = mapPz + dz;
        return ImVec2((wx + hx) / mapX, (wz + hz) / mapZ);
    };

    auto& poly = scratch.mapPolyA;
    auto& tmp = scratch.mapPolyB;
    poly.clear();
    if (circular) {
        constexpr int kSegs = 72;
        if (poly.capacity() < kSegs) poly.reserve(kSegs);
        const float r = std::max(4.0f, half - 1.0f);
        for (int i = 0; i < kSegs; ++i) {
            const float a = (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSegs);
            const float px = center.x + std::cos(a) * r;
            const float py = center.y + std::sin(a) * r;
            const ImVec2 uv = screenToUv(px, py);
            poly.push_back(HudMapVertScratch{px, py, uv.x, uv.y});
        }
    } else {
        const ImVec2 corners[4] = {
            ImVec2(center.x - half, center.y - half),
            ImVec2(center.x + half, center.y - half),
            ImVec2(center.x + half, center.y + half),
            ImVec2(center.x - half, center.y + half),
        };
        for (const ImVec2& p : corners) {
            const ImVec2 uv = screenToUv(p.x, p.y);
            poly.push_back(HudMapVertScratch{p.x, p.y, uv.x, uv.y});
        }
    }

    ClipPolygonHalfPlane(poly, tmp, [](float u, float) { return u; });
    ClipPolygonHalfPlane(tmp, poly, [](float u, float) { return 1.0f - u; });
    ClipPolygonHalfPlane(poly, tmp, [](float, float v) { return v; });
    ClipPolygonHalfPlane(tmp, poly, [](float, float v) { return 1.0f - v; });

    if (poly.size() < 3) return;

    const int n = static_cast<int>(poly.size());
    const bool pushTex = (texture != dl->_CmdHeader.TextureId);
    if (pushTex) dl->PushTextureID(texture);

    dl->PrimReserve((n - 2) * 3, n);
    const ImDrawIdx baseIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    for (int i = 0; i < n; ++i) {
        dl->PrimWriteVtx(ImVec2(poly[i].x, poly[i].y), ImVec2(poly[i].u, poly[i].v), tint);
    }
    for (int i = 1; i + 1 < n; ++i) {
        dl->PrimWriteIdx(baseIdx);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i + 1));
    }

    if (pushTex) dl->PopTextureID();
}

void DrawShape(ImDrawList* dl, const ImVec2& p, float r, ImU32 color, MarkerShape shape,
               const UiThemeColors& theme) {
    const ImU32 outline = theme.outlineDark;
    switch (shape) {
        case MarkerShape::TriangleUp: {
            const ImVec2 a(p.x, p.y - r);
            const ImVec2 b(p.x - r * 0.95f, p.y + r * 0.75f);
            const ImVec2 c(p.x + r * 0.95f, p.y + r * 0.75f);
            dl->AddTriangleFilled(a, b, c, color);
            dl->AddTriangle(a, b, c, outline, 1.3f);
            break;
        }
        case MarkerShape::TriangleDown: {
            const ImVec2 a(p.x, p.y + r);
            const ImVec2 b(p.x - r * 0.95f, p.y - r * 0.75f);
            const ImVec2 c(p.x + r * 0.95f, p.y - r * 0.75f);
            dl->AddTriangleFilled(a, b, c, color);
            dl->AddTriangle(a, b, c, outline, 1.3f);
            break;
        }
        case MarkerShape::Diamond: {
            const ImVec2 pts[4] = {ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                                   ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
            dl->AddConvexPolyFilled(pts, 4, color);
            dl->AddPolyline(pts, 4, outline, ImDrawFlags_Closed, 1.3f);
            break;
        }
        case MarkerShape::Square: {
            const ImVec2 a(p.x - r, p.y - r);
            const ImVec2 b(p.x + r, p.y + r);
            dl->AddRectFilled(a, b, color, 1.5f);
            dl->AddRect(a, b, outline, 1.5f, 0, 1.3f);
            break;
        }
        case MarkerShape::Circle: {
            dl->AddCircleFilled(p, r, color, 14);
            dl->AddCircle(p, r, outline, 14, 1.3f);
            break;
        }
        case MarkerShape::Ring: {
            dl->AddCircleFilled(p, r, theme.bgRingFill, 14);
            dl->AddCircle(p, r, color, 14, 2.0f);
            break;
        }
        case MarkerShape::Star: {
            ImVec2 outer[5];
            ImVec2 inner[5];
            constexpr float kStart = -kPi * 0.5f;
            constexpr float kStep = kTwoPi / 5.0f;
            const float ro = r * 1.25f;
            const float ri = r * 0.52f;
            for (int i = 0; i < 5; ++i) {
                const float ao = kStart + kStep * static_cast<float>(i);
                const float ai = ao + kStep * 0.5f;
                outer[i] = ImVec2(p.x + std::cos(ao) * ro, p.y + std::sin(ao) * ro);
                inner[i] = ImVec2(p.x + std::cos(ai) * ri, p.y + std::sin(ai) * ri);
            }
            dl->AddConvexPolyFilled(inner, 5, color);
            for (int i = 0; i < 5; ++i) {
                const ImVec2 prevIn = inner[(i + 4) % 5];
                dl->AddTriangleFilled(outer[i], inner[i], prevIn, color);
                dl->AddLine(prevIn, outer[i], outline, 1.15f);
                dl->AddLine(outer[i], inner[i], outline, 1.15f);
            }
            break;
        }
        case MarkerShape::Flag: {
            const ImVec2 poleTop(p.x - r * 0.45f, p.y - r);
            const ImVec2 poleBottom(p.x - r * 0.45f, p.y + r);
            dl->AddLine(poleBottom, poleTop, theme.flagPole, 1.6f);
            dl->AddTriangleFilled(poleTop, ImVec2(p.x + r * 0.95f, p.y - r * 0.35f),
                                  ImVec2(p.x - r * 0.45f, p.y + r * 0.15f), color);
            break;
        }
    }
}

ImU32 MinimapGlyphColor(MinimapZoneGlyph glyph, const UiThemeColors& theme) noexcept {
    switch (glyph) {
        case MinimapZoneGlyph::Fuel:         return theme.glyphFuel;
        case MinimapZoneGlyph::Garage:       return theme.glyphGarage;
        case MinimapZoneGlyph::TrailerStore: return theme.glyphTrailerStore;
        case MinimapZoneGlyph::Gateway:      return theme.glyphGateway;
        case MinimapZoneGlyph::Warehouse:    return theme.glyphWarehouse;
        case MinimapZoneGlyph::CraftYard:    return theme.glyphCraftYard;
        case MinimapZoneGlyph::Watchtower:   return theme.glyphWatchtower;
        case MinimapZoneGlyph::Upgrade:      return theme.glyphUpgrade;
        case MinimapZoneGlyph::Dropoff:      return theme.glyphDropoff;
        case MinimapZoneGlyph::Objective:    return theme.glyphObjective;
        case MinimapZoneGlyph::GarageExit:   return theme.glyphGarageExit;
        case MinimapZoneGlyph::None:         return 0;
    }
    return 0;
}

void DrawMinimapZoneIcon(ImDrawList* dl, const ImVec2& p, float r, MinimapZoneGlyph glyph,
                         float alpha, const UiThemeColors& theme) {
    const ImU32 rawCol = MinimapGlyphColor(glyph, theme);
    if (rawCol == 0 || alpha <= 0.02f) return;
    const ImU32 col = ScaleAlpha(rawCol, alpha);
    const ImU32 bg = ScaleAlpha(theme.bgZonePlate, alpha);
    const ImU32 halo = ScaleAlpha(theme.bgZoneHalo, alpha);

    auto drawSquarePlate = [&]() {
        const float hs = r * 0.96f;
        const float rnd = std::max(2.0f, r * 0.34f);
        dl->AddRectFilled(ImVec2(p.x - hs - 1.0f, p.y - hs - 1.0f),
                          ImVec2(p.x + hs + 1.0f, p.y + hs + 1.0f), halo, rnd + 0.8f);
        dl->AddRectFilled(ImVec2(p.x - hs, p.y - hs), ImVec2(p.x + hs, p.y + hs), bg, rnd);
        dl->AddRect(ImVec2(p.x - hs, p.y - hs), ImVec2(p.x + hs, p.y + hs), col, rnd, 0, 1.55f);
    };
    auto drawCirclePlate = [&]() {
        dl->AddCircleFilled(p, r + 1.1f, halo, 18);
        dl->AddCircleFilled(p, r, bg, 18);
        dl->AddCircle(p, r, col, 18, 1.55f);
    };

    switch (glyph) {
        case MinimapZoneGlyph::Fuel: {
            drawCirclePlate();
            DrawIconFuelDrop(dl, ImVec2(p.x, p.y + r * 0.04f), r * 0.62f, col);
            break;
        }
        case MinimapZoneGlyph::Garage: {
            drawSquarePlate();
            const ImVec2 roof[3] = {
                ImVec2(p.x - r * 0.56f, p.y - r * 0.04f),
                ImVec2(p.x, p.y - r * 0.56f),
                ImVec2(p.x + r * 0.56f, p.y - r * 0.04f),
            };
            dl->AddPolyline(roof, 3, col, 0, 1.65f);
            dl->AddRectFilled(ImVec2(p.x - r * 0.40f, p.y - r * 0.04f),
                              ImVec2(p.x + r * 0.40f, p.y + r * 0.52f), col, 0.8f);
            dl->AddRectFilled(ImVec2(p.x - r * 0.19f, p.y + r * 0.14f),
                              ImVec2(p.x + r * 0.19f, p.y + r * 0.52f), bg, 0.5f);
            break;
        }
        case MinimapZoneGlyph::TrailerStore: {
            drawSquarePlate();
            dl->AddRectFilled(ImVec2(p.x - r * 0.54f, p.y - r * 0.24f),
                              ImVec2(p.x + r * 0.34f, p.y + r * 0.14f), col, 0.8f);
            dl->AddLine(ImVec2(p.x + r * 0.32f, p.y + r * 0.06f),
                        ImVec2(p.x + r * 0.60f, p.y + r * 0.06f), col, 1.5f);
            dl->AddCircleFilled(ImVec2(p.x - r * 0.26f, p.y + r * 0.34f), r * 0.19f, col, 10);
            dl->AddCircleFilled(ImVec2(p.x + r * 0.12f, p.y + r * 0.34f), r * 0.19f, col, 10);
            break;
        }
        case MinimapZoneGlyph::Gateway: {
            drawCirclePlate();
            const float dx = r * 0.24f;
            const float dy = r * 0.38f;
            for (float ox : {-dx * 0.72f, dx * 0.68f}) {
                const ImVec2 chev[3] = {
                    ImVec2(p.x + ox - dx * 0.65f, p.y - dy),
                    ImVec2(p.x + ox + dx * 0.55f, p.y),
                    ImVec2(p.x + ox - dx * 0.65f, p.y + dy),
                };
                dl->AddPolyline(chev, 3, col, 0, 1.55f);
            }
            break;
        }
        case MinimapZoneGlyph::Warehouse: {
            drawSquarePlate();
            const ImVec2 c0(p.x - r * 0.46f, p.y - r * 0.44f);
            const ImVec2 c1(p.x + r * 0.46f, p.y + r * 0.44f);
            dl->AddRectFilled(c0, c1, col, 1.0f);
            dl->AddLine(ImVec2(c0.x + 1.0f, p.y), ImVec2(c1.x - 1.0f, p.y), bg, 1.35f);
            dl->AddLine(ImVec2(p.x, c0.y + 1.0f), ImVec2(p.x, p.y), bg, 1.25f);
            break;
        }
        case MinimapZoneGlyph::CraftYard: {
            drawSquarePlate();
            const ImVec2 pts[4] = {
                ImVec2(p.x, p.y - r * 0.54f),
                ImVec2(p.x + r * 0.54f, p.y),
                ImVec2(p.x, p.y + r * 0.54f),
                ImVec2(p.x - r * 0.54f, p.y),
            };
            dl->AddConvexPolyFilled(pts, 4, col);
            dl->AddCircleFilled(p, r * 0.20f, ScaleAlpha(theme.emerald, alpha), 10);
            break;
        }
        case MinimapZoneGlyph::Watchtower: {
            drawCirclePlate();
            const ImVec2 top(p.x, p.y - r * 0.42f);
            dl->AddLine(ImVec2(p.x - r * 0.42f, p.y + r * 0.48f), top, col, 1.55f);
            dl->AddLine(ImVec2(p.x + r * 0.42f, p.y + r * 0.48f), top, col, 1.55f);
            dl->AddLine(ImVec2(p.x - r * 0.26f, p.y + r * 0.14f),
                        ImVec2(p.x + r * 0.26f, p.y + r * 0.14f), col, 1.35f);
            dl->AddCircleFilled(top, r * 0.20f, col, 10);
            break;
        }
        case MinimapZoneGlyph::Upgrade: {
            drawCirclePlate();
            DrawShape(dl, p, r * 0.56f, col, MarkerShape::Star, theme);
            break;
        }
        case MinimapZoneGlyph::Dropoff:
            DrawShape(dl, p, r, col, MarkerShape::TriangleDown, theme);
            break;
        case MinimapZoneGlyph::Objective:
            DrawShape(dl, p, r, col, MarkerShape::Diamond, theme);
            break;
        case MinimapZoneGlyph::GarageExit:
            DrawShape(dl, p, r * 0.90f, col, MarkerShape::Square, theme);
            break;
        case MinimapZoneGlyph::None:
            break;
    }
}

void DrawDashedClippedLine(ImDrawList* dl, const ImVec2& a, const ImVec2& b, const ImVec2& center,
                           float maxR, bool circular, ImU32 color, float thickness, float dashLen,
                           float gapLen) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float segLen = std::hypot(dx, dy);
    if (segLen < 4.0f || maxR <= 4.0f) return;

    float t0 = 0.0f;
    float t1 = 1.0f;
    if (!ClipSegmentToMap(a, b, center, maxR, circular, t0, t1)) return;

    const float ux = dx / segLen;
    const float uy = dy / segLen;
    float dist = t0 * segLen;
    const float endDist = t1 * segLen;
    const float step = std::max(2.0f, dashLen + gapLen);
    if (!std::isfinite(dist) || !std::isfinite(endDist) || !std::isfinite(step)) return;
    constexpr int kMaxDashes = 512;
    for (int iter = 0; iter < kMaxDashes && dist < endDist; ++iter) {
        const float dEnd = std::min(endDist, dist + dashLen);
        dl->AddLine(ImVec2(a.x + ux * dist, a.y + uy * dist),
                    ImVec2(a.x + ux * dEnd, a.y + uy * dEnd), color, thickness);
        const float next = dist + step;
        if (!(next > dist)) break;
        dist = next;
    }
}

ImU32 TripBadgeColor(TripBadgeKind b, const UiThemeColors& theme) noexcept {
    switch (b) {
        case TripBadgeKind::GrabHere:
        case TripBadgeKind::SameCargo:
        case TripBadgeKind::Onboard: return theme.emerald;
        case TripBadgeKind::OnRoute: return theme.cyan;
        case TripBadgeKind::QuickWin: return theme.quickWin;
        case TripBadgeKind::Infra: return theme.warn;
        case TripBadgeKind::Accept: return theme.slateBlue;
        case TripBadgeKind::Nearby: return theme.textSecondary;
    }
    return theme.cyan;
}

ImU32 StopKindColor(RouteStopKind kind, const UiThemeColors& theme) noexcept {
    switch (kind) {
        case RouteStopKind::Pickup: return theme.emerald;
        case RouteStopKind::Dropoff: return theme.amber;
        case RouteStopKind::Accept: return theme.cyan;
        case RouteStopKind::Visit: return theme.slateBlue;
    }
    return theme.amber;
}

ImU32 StopKindColor(const RouteStop& st, const UiThemeColors& theme) noexcept {
    if (st.isGateway) return theme.cyan;
    if (st.isCraft) return theme.violet;
    return StopKindColor(st.kind, theme);
}

const char* StopKindVerb(RouteStopKind kind) noexcept {
    switch (kind) {
        case RouteStopKind::Pickup: return "PICKUP";
        case RouteStopKind::Dropoff: return "DELIVER";
        case RouteStopKind::Accept: return "ACCEPT";
        case RouteStopKind::Visit: return "VISIT";
    }
    return "GO";
}

const char* StopKindVerb(const RouteStop& st) noexcept {
    if (st.isGateway) return "GATEWAY";
    if (st.isPreloadedTrailer) return st.completed ? "LOADED" : "TRAILER";
    if (st.isCraft) return st.completed ? "CRAFTED" : "CRAFT";
    return StopKindVerb(st.kind);
}

ImU32 SurfaceLegColor(ImU32 baseCol, RoadSurfaceKind surf, const UiThemeColors& theme) noexcept {
    switch (surf) {
        case RoadSurfaceKind::Tarmac: return baseCol;
        case RoadSurfaceKind::Dirt:
            return (baseCol == theme.amber) ? theme.surfaceDirtAmber : theme.surfaceDirtOther;
        case RoadSurfaceKind::MudOffroad: return theme.surfaceMud;
    }
    return baseCol;
}

void DrawEdgeChevron(ImDrawList* dl, const ImVec2& center, const ImVec2& target, float half,
                     bool circular, ImU32 color, const UiThemeColors& theme) {
    ImVec2 d(target.x - center.x, target.y - center.y);
    const float len = std::sqrt(d.x * d.x + d.y * d.y);
    if (len < 1e-3f) return;
    d.x /= len;
    d.y /= len;
    float rimDist = half - 10.0f;
    if (!circular) {
        const float tx = std::fabs(d.x) > 1e-4f ? (half - 10.0f) / std::fabs(d.x) : 1e6f;
        const float ty = std::fabs(d.y) > 1e-4f ? (half - 10.0f) / std::fabs(d.y) : 1e6f;
        rimDist = std::min(tx, ty);
    }
    const ImVec2 rim(center.x + d.x * rimDist, center.y + d.y * rimDist);
    const ImVec2 side(-d.y, d.x);
    const ImVec2 a(rim.x + d.x * 7.5f, rim.y + d.y * 7.5f);
    const ImVec2 b(rim.x - d.x * 4.5f + side.x * 5.2f, rim.y - d.y * 4.5f + side.y * 5.2f);
    const ImVec2 c(rim.x - d.x * 4.5f - side.x * 5.2f, rim.y - d.y * 4.5f - side.y * 5.2f);
    dl->AddTriangleFilled(a, b, c, color);
    dl->AddTriangle(a, b, c, theme.outlineDark, 1.2f);
}

ImVec2 WorldToMap(float dx, float dz, float c, float s, float mpp, float mirrorX,
                  const ImVec2& center) noexcept {
    return ImVec2(center.x + mirrorX * (c * dx + s * dz) / mpp,
                  center.y + (-s * dx + c * dz) / mpp);
}

bool VisibleInMap(const ImVec2& p, const ImVec2& center, float half, bool circular,
                  float margin) noexcept {
    const float limit = half + margin;
    if (p.x < center.x - limit || p.x > center.x + limit || p.y < center.y - limit ||
        p.y > center.y + limit)
        return false;
    if (!circular) return true;
    const float dx = p.x - center.x;
    const float dy = p.y - center.y;
    return dx * dx + dy * dy <= limit * limit;
}

bool ClipSegmentToMap(const ImVec2& a, const ImVec2& b, const ImVec2& center, float maxR,
                      bool circular, float& t0Out, float& t1Out) noexcept {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float segLen = std::hypot(dx, dy);
    if (segLen < 0.8f || maxR <= 4.0f) return false;

    float t0 = 0.0f;
    float t1 = 1.0f;
    if (circular) {
        const float fx = a.x - center.x;
        const float fy = a.y - center.y;
        const float A = dx * dx + dy * dy;
        const float B = 2.0f * (fx * dx + fy * dy);
        const float C = fx * fx + fy * fy - maxR * maxR;
        const float disc = B * B - 4.0f * A * C;
        if (disc <= 0.0f || A < 1e-6f) return false;
        const float sq = std::sqrt(disc);
        t0 = std::max(0.0f, (-B - sq) / (2.0f * A));
        t1 = std::min(1.0f, (-B + sq) / (2.0f * A));
    } else {
        auto clipAxis = [&](float p0, float d, float minB, float maxB) -> bool {
            if (std::fabs(d) < 1e-6f) return p0 >= minB && p0 <= maxB;
            float u0 = (minB - p0) / d;
            float u1 = (maxB - p0) / d;
            if (u0 > u1) std::swap(u0, u1);
            t0 = std::max(t0, u0);
            t1 = std::min(t1, u1);
            return t0 <= t1;
        };
        if (!clipAxis(a.x, dx, center.x - maxR, center.x + maxR) ||
            !clipAxis(a.y, dy, center.y - maxR, center.y + maxR)) {
            return false;
        }
    }
    if (t1 <= t0) return false;
    t0Out = t0;
    t1Out = t1;
    return true;
}

bool DrawClippedRoadPolyline(ImDrawList* dl, const std::vector<Vec2>& worldPts, float camX,
                             float camZ, float c, float s, float mpp, float mirrorX,
                             const ImVec2& center, float clipR, bool circular, ImU32 col,
                             float thickness, bool dashed, bool withChevrons,
                             HudRuntimeState::FrameScratch& scratch, const UiThemeColors& theme,
                             const RoadNavGrid* roadGrid, uint64_t activeBlockerMask,
                             uint64_t builtBlockerMask, float revealFrac) {
    if (worldPts.size() < 2) return false;

    const bool useSurfaceCoding = (!dashed && roadGrid != nullptr && roadGrid->loaded());

    auto& segs = scratch.clippedSegs;
    segs.clear();
    if (segs.capacity() < worldPts.size() * 2) {
        segs.reserve(worldPts.size() * 2);
    }

    auto emitWorldSubSeg = [&](const Vec2& wa, const Vec2& wb) {
        const ImVec2 pa = WorldToMap(wa.x - camX, wa.z - camZ, c, s, mpp, mirrorX, center);
        const ImVec2 pb = WorldToMap(wb.x - camX, wb.z - camZ, c, s, mpp, mirrorX, center);
        float t0 = 0.0f, t1 = 1.0f;
        if (!ClipSegmentToMap(pa, pb, center, clipR, circular, t0, t1)) return;
        const float dx = pb.x - pa.x;
        const float dy = pb.y - pa.y;
        const ImVec2 c0(pa.x + dx * t0, pa.y + dy * t0);
        const ImVec2 c1(pa.x + dx * t1, pa.y + dy * t1);
        const float clen = std::hypot(c1.x - c0.x, c1.y - c0.y);
        if (clen < 0.7f) return;

        ImU32 segCol = col;
        float widthBoost = 0.0f;
        if (useSurfaceCoding) {
            const float midT = 0.5f * (t0 + t1);
            const float mx = wa.x + (wb.x - wa.x) * midT;
            const float mz = wa.z + (wb.z - wa.z) * midT;
            const float cost =
                roadGrid->SampleEffectiveCostAt(mx, mz, activeBlockerMask, builtBlockerMask);
            const RoadSurfaceKind surf = ClassifyRoadSurfaceCost(cost);
            segCol = SurfaceLegColor(col, surf, theme);
            if (surf == RoadSurfaceKind::MudOffroad) widthBoost = 0.55f;
        }
        segs.push_back(HudPolylineSegScratch{c0.x, c0.y, c1.x, c1.y, clen, segCol, widthBoost});
    };

    for (size_t i = 1; i < worldPts.size(); ++i) {
        const Vec2& wa = worldPts[i - 1];
        const Vec2& wb = worldPts[i];
        if (useSurfaceCoding) {
            const float wLen = std::hypot(wb.x - wa.x, wb.z - wa.z);
            const int divs =
                (wLen > 20.0f) ? std::min(16, static_cast<int>(std::ceil(wLen / 18.0f))) : 1;
            if (divs > 1) {
                Vec2 subPrev = wa;
                for (int d = 1; d <= divs; ++d) {
                    const float frac = static_cast<float>(d) / static_cast<float>(divs);
                    const Vec2 subCur{wa.x + (wb.x - wa.x) * frac, wa.z + (wb.z - wa.z) * frac};
                    emitWorldSubSeg(subPrev, subCur);
                    subPrev = subCur;
                }
                continue;
            }
        }
        emitWorldSubSeg(wa, wb);
    }
    if (segs.empty()) return false;

    if (dashed) {
        constexpr float kDashLen = 6.5f;
        constexpr float kGapLen = 5.0f;
        float phase = 0.0f;
        auto& dashSegs = scratch.dashSegs;
        if (dashSegs.capacity() < 64) dashSegs.reserve(64);
        for (const HudPolylineSegScratch& sg : segs) {
            const float ux = (sg.x1 - sg.x0) / sg.len;
            const float uy = (sg.y1 - sg.y0) / sg.len;
            StepDashSegment(sg.len, phase, kDashLen, kGapLen, dashSegs);
            for (const DashInterval& iv : dashSegs) {
                const ImVec2 d0(sg.x0 + ux * iv.start, sg.y0 + uy * iv.start);
                const ImVec2 d1(sg.x0 + ux * iv.end, sg.y0 + uy * iv.end);
                dl->AddLine(d0, d1, theme.roadCasingDash, thickness + 1.8f);
                dl->AddLine(d0, d1, sg.segCol, thickness);
            }
        }
        return true;
    }

    bool hasRevealTip = false;
    ImVec2 revealTipPos{};
    if (revealFrac < 0.999f) {
        const float rFrac = hud_motion::Clamp01(revealFrac);
        float totalLen = 0.0f;
        for (const HudPolylineSegScratch& sg : segs) totalLen += sg.len;
        const float maxLen = std::max(0.8f, totalLen * rFrac);
        float acc = 0.0f;
        size_t keepCount = 0;
        for (size_t si = 0; si < segs.size(); ++si) {
            HudPolylineSegScratch& sg = segs[si];
            if (acc >= maxLen) break;
            if (acc + sg.len <= maxLen) {
                acc += sg.len;
                revealTipPos = ImVec2(sg.x1, sg.y1);
                ++keepCount;
            } else {
                const float rem = std::max(0.5f, maxLen - acc);
                const float t = std::clamp(rem / std::max(0.01f, sg.len), 0.0f, 1.0f);
                sg.x1 = sg.x0 + (sg.x1 - sg.x0) * t;
                sg.y1 = sg.y0 + (sg.y1 - sg.y0) * t;
                sg.len = std::hypot(sg.x1 - sg.x0, sg.y1 - sg.y0);
                revealTipPos = ImVec2(sg.x1, sg.y1);
                ++keepCount;
                break;
            }
        }
        if (keepCount == 0) return false;
        segs.resize(keepCount);
        hasRevealTip = true;
    }

    const float now = static_cast<float>(ImGui::GetTime());
    const float breathe = 0.5f + 0.5f * std::sin(now * 3.1f);
    const float haloAlpha = 0.18f + 0.14f * breathe;
    const float haloWidth = thickness + 3.8f + 1.4f * breathe;

    for (size_t si = 0; si < segs.size(); ++si) {
        const HudPolylineSegScratch& sg = segs[si];
        const ImVec2 p0(sg.x0, sg.y0);
        const ImVec2 p1(sg.x1, sg.y1);
        const float segTh = thickness + sg.widthBoost;
        dl->AddLine(p0, p1, ScaleAlpha(sg.segCol, haloAlpha), haloWidth + sg.widthBoost);
        dl->AddLine(p0, p1, theme.roadCasingSolid, segTh + 2.2f);
        if (si > 0 && std::hypot(sg.x0 - segs[si - 1].x1, sg.y0 - segs[si - 1].y1) < 1.5f) {
            dl->AddCircleFilled(p0, (segTh + 2.2f) * 0.5f, theme.roadCasingSolid, 8);
        }
    }

    constexpr float kPulsePeriod = 135.0f;
    constexpr float kPulseLen = 34.0f;
    const float pulsePhase = std::fmod(now * 58.0f, kPulsePeriod);
    const ImU32 pulseCol = ScaleAlpha(theme.routePulseBase, (130.0f + 75.0f * breathe) / 255.0f);

    constexpr float kChevSpacing = 56.0f;
    float nextChevAt = 14.0f + std::fmod(now * 22.0f, kChevSpacing);
    float accumPx = 0.0f;
    for (size_t si = 0; si < segs.size(); ++si) {
        const HudPolylineSegScratch& sg = segs[si];
        const ImVec2 p0(sg.x0, sg.y0);
        const ImVec2 p1(sg.x1, sg.y1);
        const float segTh = thickness + sg.widthBoost;
        dl->AddLine(p0, p1, sg.segCol, segTh);
        if (si > 0 && std::hypot(sg.x0 - segs[si - 1].x1, sg.y0 - segs[si - 1].y1) < 1.5f) {
            dl->AddCircleFilled(p0, segTh * 0.5f, sg.segCol, 8);
        }
        const float ux = (sg.x1 - sg.x0) / sg.len;
        const float uy = (sg.y1 - sg.y0) / sg.len;

        float pCursor = 0.0f;
        while (pCursor < sg.len) {
            const float distAlong = accumPx + pCursor;
            float inWave = std::fmod(distAlong - pulsePhase, kPulsePeriod);
            if (inWave < 0.0f) inWave += kPulsePeriod;
            if (inWave >= kPulsePeriod) inWave = 0.0f;
            const float rem = sg.len - pCursor;
            float step = 0.0f;
            if (inWave < kPulseLen) {
                const float span = std::min(rem, kPulseLen - inWave);
                const ImVec2 h0(sg.x0 + ux * pCursor, sg.y0 + uy * pCursor);
                const ImVec2 h1(sg.x0 + ux * (pCursor + span), sg.y0 + uy * (pCursor + span));
                dl->AddLine(h0, h1, pulseCol, segTh + 0.9f);
                step = span;
            } else {
                step = std::min(rem, kPulsePeriod - inWave);
            }
            const float next = pCursor + step;
            if (!(next > pCursor)) break;
            pCursor = next;
        }

        if (withChevrons && std::isfinite(accumPx) && std::isfinite(sg.len) &&
            std::isfinite(nextChevAt)) {
            const float px = -uy;
            const float py = ux;
            constexpr int kMaxChevsPerSeg = 128;
            for (int ci = 0; ci < kMaxChevsPerSeg && accumPx + sg.len >= nextChevAt; ++ci) {
                const float local = nextChevAt - accumPx;
                const ImVec2 tip(sg.x0 + ux * local, sg.y0 + uy * local);
                const ImVec2 lWing(tip.x - ux * 5.8f + px * 4.0f, tip.y - uy * 5.8f + py * 4.0f);
                const ImVec2 rWing(tip.x - ux * 5.8f - px * 4.0f, tip.y - uy * 5.8f - py * 4.0f);
                dl->AddLine(lWing, tip, theme.roadCasingChev, 3.0f);
                dl->AddLine(rWing, tip, theme.roadCasingChev, 3.0f);
                dl->AddLine(lWing, tip, sg.segCol, 1.8f);
                dl->AddLine(rWing, tip, sg.segCol, 1.8f);
                const float next = nextChevAt + kChevSpacing;
                if (!(next > nextChevAt)) break;
                nextChevAt = next;
            }
        }
        accumPx += sg.len;
    }

    if (hasRevealTip) {
        dl->AddCircleFilled(revealTipPos, thickness + 3.4f, ScaleAlpha(col, 0.34f), 14);
        dl->AddCircleFilled(revealTipPos, thickness + 0.7f, theme.routeRevealTip, 12);
    }
    return true;
}

}  // namespace ui_internal

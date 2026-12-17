// SPDX-License-Identifier: MIT
// Unit tests for UiMetrics (DPI & ultrawide safe-zone scaling), HudPalette (WCAG 2.1
// contrast & Okabe-Ito CVD separation), SemanticMarkerStyle, and zero-alloc FitTextCache.
#include "imgui.h"
#include "types.h"
#include "ui_theme.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define TEST_HAS_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define TEST_HAS_ASAN 1
#endif

static std::atomic<bool> g_trackAllocs{false};
static std::atomic<uint64_t> g_allocCount{0};

#if !defined(TEST_HAS_ASAN)
void* operator new(std::size_t sz) {
    if (g_trackAllocs.load(std::memory_order_relaxed)) {
        g_allocCount.fetch_add(1, std::memory_order_relaxed);
    }
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace {

int g_failures = 0;

void CheckImpl(bool cond, const char* expr, int line, const char* detail = nullptr) {
    if (!cond) {
        ++g_failures;
        if (detail) {
            std::fprintf(stderr, "[FAIL] line %d: %s (%s)\n", line, expr, detail);
        } else {
            std::fprintf(stderr, "[FAIL] line %d: %s\n", line, expr);
        }
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)
#define CHECK_MSG(expr, msg) CheckImpl((expr), #expr, __LINE__, (msg))

bool IsValidUtf8(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const uint8_t c0 = static_cast<uint8_t>(s[i]);
        if (c0 < 0x80u) {
            ++i;
        } else if (c0 >= 0xC2u && c0 <= 0xDFu) {
            if (i + 2 > s.size()) return false;
            const uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
            if ((c1 & 0xC0u) != 0x80u) return false;
            i += 2;
        } else if (c0 >= 0xE0u && c0 <= 0xEFu) {
            if (i + 3 > s.size()) return false;
            const uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t c2 = static_cast<uint8_t>(s[i + 2]);
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u) return false;
            if (c0 == 0xE0u && c1 < 0xA0u) return false;
            if (c0 == 0xEDu && c1 >= 0xA0u) return false;
            i += 3;
        } else if (c0 >= 0xF0u && c0 <= 0xF4u) {
            if (i + 4 > s.size()) return false;
            const uint8_t c1 = static_cast<uint8_t>(s[i + 1]);
            const uint8_t c2 = static_cast<uint8_t>(s[i + 2]);
            const uint8_t c3 = static_cast<uint8_t>(s[i + 3]);
            if ((c1 & 0xC0u) != 0x80u || (c2 & 0xC0u) != 0x80u || (c3 & 0xC0u) != 0x80u) {
                return false;
            }
            if (c0 == 0xF0u && c1 < 0x90u) return false;
            if (c0 == 0xF4u && c1 >= 0x90u) return false;
            i += 4;
        } else {
            return false;
        }
    }
    return true;
}

struct RgbLin {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
};

double SrgbToLin(uint8_t v) {
    const double s = static_cast<double>(v) / 255.0;
    return (s <= 0.04045) ? (s / 12.92) : std::pow((s + 0.055) / 1.055, 2.4);
}

double LinToSrgb(double lin) {
    const double c = std::clamp(lin, 0.0, 1.0);
    return (c <= 0.0031308) ? (12.92 * c) : (1.055 * std::pow(c, 1.0 / 2.4) - 0.055);
}

RgbLin UnpackLin(ImU32 col) {
    return {
        SrgbToLin(static_cast<uint8_t>((col >> IM_COL32_R_SHIFT) & 0xFFu)),
        SrgbToLin(static_cast<uint8_t>((col >> IM_COL32_G_SHIFT) & 0xFFu)),
        SrgbToLin(static_cast<uint8_t>((col >> IM_COL32_B_SHIFT) & 0xFFu)),
    };
}

// Machado et al. (2009) severity=1.0 dichromacy simulation matrices in linear RGB.
RgbLin SimulateCvd(RgbLin c, int kind) {
    // 0 = Normal, 1 = Protanopia, 2 = Deuteranopia, 3 = Tritanopia
    if (kind == 1) {
        return {0.152286 * c.r + 1.052583 * c.g - 0.204868 * c.b,
                0.114503 * c.r + 0.786281 * c.g + 0.099216 * c.b,
                -0.003882 * c.r - 0.048116 * c.g + 1.051998 * c.b};
    }
    if (kind == 2) {
        return {0.367322 * c.r + 0.860646 * c.g - 0.227968 * c.b,
                0.280085 * c.r + 0.672501 * c.g + 0.047413 * c.b,
                -0.011820 * c.r + 0.042940 * c.g + 0.968881 * c.b};
    }
    if (kind == 3) {
        return {1.255528 * c.r - 0.076749 * c.g - 0.178779 * c.b,
                -0.078411 * c.r + 0.930809 * c.g + 0.147602 * c.b,
                0.004733 * c.r + 0.691367 * c.g + 0.303900 * c.b};
    }
    return c;
}

double PerceptualColorDist(ImU32 a, ImU32 b, int cvdKind) {
    const RgbLin sa = SimulateCvd(UnpackLin(a), cvdKind);
    const RgbLin sb = SimulateCvd(UnpackLin(b), cvdKind);
    // Weighted sRGB Euclidean distance (redmean-inspired perceptual weighting) in [0..1] space
    const double ar = LinToSrgb(sa.r), ag = LinToSrgb(sa.g), ab = LinToSrgb(sa.b);
    const double br = LinToSrgb(sb.r), bg = LinToSrgb(sb.g), bb = LinToSrgb(sb.b);
    const double dr = ar - br;
    const double dg = ag - bg;
    const double db = ab - bb;
    return std::sqrt(2.0 * dr * dr + 4.0 * dg * dg + 3.0 * db * db);
}

void TestUiMetricsResolutions() {
    struct ResCase {
        const char* name;
        float w;
        float h;
        bool expectClampDefault;
    };

    const ResCase cases[] = {
        {"720p", 1280.0f, 720.0f, false},
        {"SteamDeck", 1280.0f, 800.0f, false},
        {"1080p", 1920.0f, 1080.0f, false},
        {"1440p", 2560.0f, 1440.0f, false},
        {"4K", 3840.0f, 2160.0f, false},
        {"21:9", 3440.0f, 1440.0f, false},
        {"32:9", 5120.0f, 1440.0f, true},
    };

    Config cfg{};  // Default: hudScale=1.0, hudMaxAspect=2.39, minimapSize=320

    std::vector<UiMetrics> results;
    for (const ResCase& rc : cases) {
        const UiMetrics m = ComputeUiMetrics(ImVec2(rc.w, rc.h), cfg);
        results.push_back(m);

        const float expectedBase = rc.h / 1080.0f;
        CHECK_MSG(std::fabs(m.baseScale - expectedBase) < 1e-4f, rc.name);
        CHECK_MSG(std::fabs(m.scale - std::clamp(expectedBase, 0.65f, 2.50f)) < 1e-4f, rc.name);
        CHECK_MSG(m.ultrawideClamped == rc.expectClampDefault, rc.name);

        // Safe zone integrity
        const UiRect safe = m.SafeZoneRect();
        CHECK_MSG(safe.minX >= 0.0f && safe.maxX <= rc.w + 0.01f, rc.name);
        CHECK_MSG(std::fabs(safe.Width() - m.safeWidth) < 0.01f, rc.name);
        CHECK_MSG(std::fabs(safe.CenterX() - rc.w * 0.5f) < 0.01f, rc.name);
        CHECK_MSG(safe.minY == 0.0f && std::fabs(safe.maxY - rc.h) < 0.01f, rc.name);

        // Minimap zoom-step monotonicity and reasonable viewport fraction
        CHECK_MSG(m.minimapSize >= 140.0f, rc.name);
        CHECK_MSG(m.minimapSize < m.minimapRegionalSize, rc.name);
        CHECK_MSG(m.minimapRegionalSize < m.minimapFullMapSize, rc.name);
        CHECK_MSG(m.minimapSize <= rc.h * 0.44f + 0.01f, rc.name);
        CHECK_MSG(m.minimapFullMapSize <= rc.h * 0.64f + 0.01f, rc.name);

        // Board fits cleanly inside safe zone with breathing room
        const UiRect board = m.BoardRect();
        CHECK_MSG(safe.ContainsRect(board), rc.name);
        CHECK_MSG(board.minX >= safe.minX + 20.0f && board.maxX <= safe.maxX - 20.0f, rc.name);
        CHECK_MSG(board.minY >= 20.0f && board.maxY <= rc.h - 20.0f, rc.name);

        // Non-overlapping HUD rects across all zoom steps & default/top-right corners
        const UiRect compass = m.CompassRect();
        const UiRect drawer = m.DrawerRect();
        CHECK_MSG(safe.ContainsRect(compass), rc.name);
        CHECK_MSG(safe.ContainsRect(drawer), rc.name);
        CHECK_MSG(!drawer.Overlaps(compass, 8.0f), rc.name);

        for (int corner = 0; corner < 4; ++corner) {
            for (int z = 0; z <= 2; ++z) {
                const UiRect mm = m.MinimapRectForCorner(corner, z, true, true);
                CHECK_MSG(safe.ContainsRect(mm), rc.name);
                const UiRect adjDrawer = m.DrawerRectAvoidingMinimap(corner, mm);
                CHECK_MSG(!mm.Overlaps(adjDrawer, 0.0f), rc.name);
                // Top-right & bottom-right minimap must never collide with compass or left drawer
                if (corner == 0 || corner == 2) {
                    CHECK_MSG(!mm.Overlaps(compass, 4.0f), rc.name);
                    CHECK_MSG(!mm.Overlaps(drawer, 4.0f), rc.name);
                }
            }
        }

        // Strict font size hierarchy
        CHECK_MSG(m.fontMicroPx < m.fontSmallPx, rc.name);
        CHECK_MSG(m.fontSmallPx < m.fontRegPx, rc.name);
        CHECK_MSG(m.fontRegPx < m.fontBoldPx, rc.name);
        CHECK_MSG(m.rigBayLeftBound < m.rigBayRightBound, rc.name);

        std::printf(
            "  %-9s (%4.0fx%-4.0f) scale=%.3f safe=[%.0f..%.0f] mm=%.0f/%.0f/%.0f "
            "board=%.0fx%.0f fonts=%.0f/%.0f/%.0f\n",
            rc.name, rc.w, rc.h, m.scale, m.safeMinX, m.safeMaxX, m.minimapSize,
            m.minimapRegionalSize, m.minimapFullMapSize, m.boardW, m.boardH, m.fontSmallPx,
            m.fontRegPx, m.fontBoldPx);
    }

    // Proportional monotonic progression: 720p < SteamDeck < 1080p < 1440p < 4K
    const UiMetrics& m720 = results[0];
    const UiMetrics& mDeck = results[1];
    const UiMetrics& m1080 = results[2];
    const UiMetrics& m1440 = results[3];
    const UiMetrics& m4K = results[4];
    const UiMetrics& m219 = results[5];
    const UiMetrics& m329 = results[6];

    CHECK(m720.minimapSize < mDeck.minimapSize);
    CHECK(mDeck.minimapSize < m1080.minimapSize);
    CHECK(m1080.minimapSize < m1440.minimapSize);
    CHECK(m1440.minimapSize < m4K.minimapSize);

    // 4K minimap is exactly 2x 1080p minimap (not stuck at 320px!)
    CHECK(std::fabs(m1080.minimapSize - 320.0f) < 0.01f);
    CHECK(std::fabs(m4K.minimapSize - 640.0f) < 0.01f);

    // Board scales smoothly from 720p -> SteamDeck -> 1080p -> 1440p -> 4K (no fixed 1120x620!)
    CHECK(m720.boardW < mDeck.boardW && mDeck.boardW < m1080.boardW);
    CHECK(m1080.boardW < m1440.boardW && m1440.boardW < m4K.boardW);
    CHECK(m720.boardH < mDeck.boardH && mDeck.boardH < m1080.boardH);
    CHECK(m1080.boardH < m1440.boardH && m1440.boardH < m4K.boardH);
    CHECK(std::fabs(m1080.boardW - 1120.0f) < 0.01f);
    CHECK(std::fabs(m1080.boardH - 620.0f) < 0.01f);
    CHECK(std::fabs(m4K.boardW - 2240.0f) < 0.01f);
    CHECK(std::fabs(m4K.boardH - 1240.0f) < 0.01f);

    // 32:9 ultrawide safe-zone clamping pulls corner HUDs inward symmetrically
    const float expected329SafeW = 1440.0f * cfg.hudMaxAspect;
    CHECK(m329.ultrawideClamped);
    CHECK(std::fabs(m329.safeWidth - expected329SafeW) < 0.1f);
    CHECK(m329.safeMinX > 800.0f);
    CHECK(std::fabs((5120.0f - m329.safeMaxX) - m329.safeMinX) < 0.01f);
    CHECK(m329.DrawerRect().minX >= m329.safeMinX);
    CHECK(m329.MinimapRectForCorner(2, 0, true, true).maxX <= m329.safeMaxX);

    // 21:9 with custom 16:9 comfort band (hudMaxAspect = 1.78f)
    Config cfg169 = cfg;
    cfg169.hudMaxAspect = 1.78f;
    const UiMetrics m219Clamped = ComputeUiMetrics(ImVec2(3440.0f, 1440.0f), cfg169);
    CHECK(m219Clamped.ultrawideClamped);
    CHECK(std::fabs(m219Clamped.safeWidth - 1440.0f * 1.78f) < 0.1f);
    CHECK(m219Clamped.safeMinX > 400.0f);

    // hudMaxAspect = 0 disables ultrawide clamping on 32:9
    Config cfgWide = cfg;
    cfgWide.hudMaxAspect = 0.0f;
    const UiMetrics m329Full = ComputeUiMetrics(ImVec2(5120.0f, 1440.0f), cfgWide);
    CHECK(!m329Full.ultrawideClamped);
    CHECK(m329Full.safeMinX == 0.0f && std::fabs(m329Full.safeMaxX - 5120.0f) < 0.01f);
    CHECK(std::fabs(m219.safeWidth - 3440.0f) < 0.01f);

    // Extreme hudScale=1.75 on Steam Deck & 720p must STILL have zero overlap & stay in viewport
    Config cfgHuge = cfg;
    cfgHuge.hudScale = 2.50f;  // clamped to 1.75
    const UiMetrics mDeckHuge = ComputeUiMetrics(ImVec2(1280.0f, 800.0f), cfgHuge);
    CHECK(std::fabs(mDeckHuge.userScale - 1.75f) < 1e-4f);
    CHECK(!mDeckHuge.DrawerRect().Overlaps(mDeckHuge.CompassRect(), 2.0f));
    CHECK(!mDeckHuge.MinimapRectForCorner(0, 2, true, true).Overlaps(mDeckHuge.CompassRect(), 0.0f));
    CHECK(mDeckHuge.SafeZoneRect().ContainsRect(mDeckHuge.BoardRect()));

    // Extreme hudScale=0.10 on 720p clamps cleanly to userScale=0.70, scale=0.65
    Config cfgTiny = cfg;
    cfgTiny.hudScale = 0.10f;
    const UiMetrics m720Tiny = ComputeUiMetrics(ImVec2(1280.0f, 720.0f), cfgTiny);
    CHECK(std::fabs(m720Tiny.userScale - 0.70f) < 1e-4f);
    CHECK(std::fabs(m720Tiny.scale - 0.65f) < 1e-4f);

    // Extreme hudScale=1.75 on 4K clamps total scale to 2.50
    const UiMetrics m4KHuge = ComputeUiMetrics(ImVec2(3840.0f, 2160.0f), cfgHuge);
    CHECK(std::fabs(m4KHuge.scale - 2.50f) < 1e-4f);

    // Non-finite / zero display sizes safely fall back to 1080p
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const UiMetrics mBad = ComputeUiMetrics(ImVec2(nanVal, 0.0f), cfg);
    CHECK(std::isfinite(mBad.scale) && std::fabs(mBad.displayW - 1920.0f) < 0.1f);
    CHECK(std::fabs(mBad.displayH - 1080.0f) < 0.1f);

    // NeedsFontRebuild (>12% hysteresis threshold)
    CHECK(NeedsFontRebuild(0.0f, 1.0f));
    CHECK(NeedsFontRebuild(-1.0f, 1.0f));
    CHECK(!NeedsFontRebuild(1.0f, 0.0f));
    CHECK(!NeedsFontRebuild(1.0f, nanVal));
    CHECK(!NeedsFontRebuild(1.0f, 1.0f));
    CHECK(!NeedsFontRebuild(1.0f, 1.11f));
    CHECK(!NeedsFontRebuild(1.0f, 0.89f));
    CHECK(NeedsFontRebuild(1.0f, 1.13f));
    CHECK(NeedsFontRebuild(1.0f, 0.87f));
    CHECK(NeedsFontRebuild(1.0f, 2.0f));     // 1080p -> 4K
    CHECK(NeedsFontRebuild(1.0f, 0.6667f));  // 1080p -> 720p
    CHECK(NeedsFontRebuild(2.0f, 1.74f));    // 13% down from 4K
    CHECK(!NeedsFontRebuild(2.0f, 1.80f));   // 10% down from 4K
}

void TestPalettesAndContrast() {
    // WCAG 2.1 math sanity checks
    const ImU32 kWhite = IM_COL32(255, 255, 255, 255);
    const ImU32 kBlack = IM_COL32(0, 0, 0, 255);
    const ImU32 kDaylightSnow = IM_COL32(248, 250, 255, 255);

    CHECK(std::fabs(ContrastRatio(kWhite, kBlack) - 21.0f) < 0.05f);
    CHECK(std::fabs(ContrastRatio(kBlack, kWhite) - 21.0f) < 0.05f);
    CHECK(std::fabs(ContrastRatio(kWhite, kWhite) - 1.0f) < 0.01f);
    CHECK(ContrastRatio(IM_COL32(118, 118, 118, 255), kWhite) >= 4.5f);

    // Fallback safety for out-of-range theme IDs
    CHECK(GetHudPalette(-1).themeId == 0);
    CHECK(GetHudPalette(99).themeId == 0);
    CHECK(std::string_view(GetHudThemeName(0)) == "Industrial Default");
    CHECK(std::string_view(GetHudThemeName(1)) == "Colorblind-Safe");
    CHECK(std::string_view(GetHudThemeName(2)) == "High-Contrast Snow");

    // Verify contrast across all 3 themes
    for (int t = 0; t < static_cast<int>(HudColorTheme::Count); ++t) {
        const HudPalette& p = GetHudPalette(t);
        CHECK_MSG(p.themeId == t, p.name);

        // All palette colors must be populated
        CHECK_MSG(p.glassTint != 0 && p.glassTintSolid != 0 && p.glassModal != 0, p.name);
        CHECK_MSG(p.bgRecessed != 0 && p.bgPill != 0 && p.border != 0 && p.borderStrong != 0,
                  p.name);
        CHECK_MSG(p.divider != 0 && p.scrimBackdrop != 0 && p.panelShadow != 0 &&
                      p.rowHighlightBg != 0,
                  p.name);
        CHECK_MSG(p.textPrimary != 0 && p.textSecondary != 0 && p.textMuted != 0 &&
                      p.textShadow != 0,
                  p.name);
        CHECK_MSG(p.amber != 0 && p.emerald != 0 && p.cyan != 0 && p.slateBlue != 0, p.name);
        CHECK_MSG(p.warn != 0 && p.danger != 0 && p.brass != 0 && p.fuelYellow != 0, p.name);
        CHECK_MSG(p.routeTracked != 0 && p.routePickup != 0 && p.routeGateway != 0 &&
                      p.routeBundled != 0,
                  p.name);
        CHECK_MSG(p.breadcrumbFast != 0 && p.breadcrumbSlow != 0, p.name);
        CHECK_MSG(p.hazardMud != 0 && p.hazardWater != 0 && p.hazardSlope != 0, p.name);

        // WCAG AAA for primary & secondary text against panel backgrounds
        CHECK_MSG(ContrastRatio(p.textPrimary, p.glassTintSolid) >= 12.0f, p.name);
        CHECK_MSG(ContrastRatio(p.textPrimary, p.glassModal) >= 12.0f, p.name);
        CHECK_MSG(ContrastRatio(p.textSecondary, p.glassTintSolid) >= 7.0f, p.name);
        CHECK_MSG(ContrastRatio(p.textSecondary, p.glassModal) >= 7.0f, p.name);

        // WCAG AA (>= 4.5:1) even for muted text
        CHECK_MSG(ContrastRatio(p.textMuted, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.textMuted, p.glassModal) >= 4.5f, p.name);

        // Primary semantic accents readable on dark glass (>= 4.5:1 WCAG AA)
        CHECK_MSG(ContrastRatio(p.amber, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.emerald, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.cyan, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.warn, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.danger, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.brass, p.glassTintSolid) >= 4.5f, p.name);
        CHECK_MSG(ContrastRatio(p.fuelYellow, p.glassTintSolid) >= 4.5f, p.name);

        std::printf(
            "  Theme %d (%-18s): primary=%.2f:1 secondary=%.2f:1 muted=%.2f:1 "
            "(muted-over-snow=%.2f:1)\n",
            t, p.name, ContrastRatio(p.textPrimary, p.glassTintSolid),
            ContrastRatio(p.textSecondary, p.glassTintSolid),
            ContrastRatio(p.textMuted, p.glassTintSolid),
            ContrastRatioOverBackdrop(p.textMuted, p.glassTintSolid, kDaylightSnow));
    }

    // Theme 2: High-Contrast Snow specific requirements against bright daytime Alaska/Kola/Amur snow
    const HudPalette& snow = GetHudPalette(static_cast<int>(HudColorTheme::HighContrastSnow));
    CHECK(snow.highContrast);
    CHECK(((snow.glassTint >> IM_COL32_A_SHIFT) & 0xFFu) >= 230u);
    CHECK(((snow.glassTintSolid >> IM_COL32_A_SHIFT) & 0xFFu) >= 235u);
    CHECK(((snow.glassModal >> IM_COL32_A_SHIFT) & 0xFFu) >= 244u);
    CHECK(((snow.borderStrong >> IM_COL32_A_SHIFT) & 0xFFu) >= 180u);

    // Even when translucent glass scrims sit directly on glaring white snow, ALL text tiers pass AA!
    CHECK(ContrastRatioOverBackdrop(snow.textPrimary, snow.glassTint, kDaylightSnow) >= 12.0f);
    CHECK(ContrastRatioOverBackdrop(snow.textSecondary, snow.glassTint, kDaylightSnow) >= 7.0f);
    CHECK(ContrastRatioOverBackdrop(snow.textMuted, snow.glassTint, kDaylightSnow) >= 4.5f);
    CHECK(ContrastRatioOverBackdrop(snow.textMuted, snow.glassTintSolid, kDaylightSnow) >= 4.5f);
    CHECK(ContrastRatioOverBackdrop(snow.textMuted, snow.glassModal, kDaylightSnow) >= 4.5f);

    // Theme 1: Colorblind-Safe Okabe-Ito anchors & CVD separation verification
    const HudPalette& cb = GetHudPalette(static_cast<int>(HudColorTheme::ColorblindSafe));
    CHECK(cb.cyan == IM_COL32(86, 180, 233, 255));     // #56B4E9 Sky Blue
    CHECK(cb.danger == IM_COL32(213, 94, 0, 255));     // #D55E00 Vermilion
    CHECK(cb.emerald == IM_COL32(0, 158, 115, 255));   // #009E73 Bluish Green
    CHECK(cb.amber == IM_COL32(240, 228, 66, 255));    // #F0E442 Amber Yellow
    CHECK(cb.brass == IM_COL32(204, 121, 167, 255));   // #CC79A7 Reddish Purple

    struct ColorPair {
        const char* label;
        ImU32 a;
        ImU32 b;
    };
    const ColorPair cbPairs[] = {
        {"tracked vs pickup", cb.routeTracked, cb.routePickup},
        {"tracked vs danger", cb.routeTracked, cb.danger},
        {"pickup vs danger", cb.routePickup, cb.danger},
        {"pickup vs gateway", cb.routePickup, cb.routeGateway},
        {"tracked vs gateway", cb.routeTracked, cb.routeGateway},
        {"tracked vs bundled", cb.routeTracked, cb.routeBundled},
        {"danger vs gateway", cb.danger, cb.routeGateway},
        {"mud vs water", cb.hazardMud, cb.hazardWater},
        {"water vs slope", cb.hazardWater, cb.hazardSlope},
    };
    for (const ColorPair& pair : cbPairs) {
        // Check Normal (0), Protanopia (1), Deuteranopia (2), and Tritanopia (3)
        for (int cvd = 0; cvd <= 3; ++cvd) {
            const double dist = PerceptualColorDist(pair.a, pair.b, cvd);
            CHECK_MSG(dist >= 0.30, pair.label);
        }
    }
}

void TestSemanticMarkerStyles() {
    constexpr size_t kRoleCount = static_cast<size_t>(SemanticRole::Count);

    for (int t = 0; t < static_cast<int>(HudColorTheme::Count); ++t) {
        const HudPalette& pal = GetHudPalette(t);
        std::set<std::string> seenTags;

        for (size_t i = 0; i < kRoleCount; ++i) {
            const SemanticRole role = static_cast<SemanticRole>(i);
            const SemanticMarkerStyle st = GetSemanticMarkerStyle(role, pal);
            CHECK(st.color != 0);
            CHECK(st.prefixTag != nullptr && st.prefixTag[0] == '[');
            CHECK(st.shortLabel != nullptr && st.shortLabel[0] != '\0');

            // Ensure prefixTag is strictly printable ASCII so TT Lakes renders zero missing glyphs
            const std::string tag(st.prefixTag);
            for (unsigned char c : tag) {
                CHECK(c >= 0x20u && c <= 0x7Eu);
            }
            CHECK_MSG(seenTags.insert(tag).second, st.prefixTag);
        }

        // Core mission/route/cargo-alert roles must each have a distinct geometric shape
        const SemanticRole coreRoles[] = {
            SemanticRole::TrackedDropoff, SemanticRole::PickupWarehouse,
            SemanticRole::DropoffZone,    SemanticRole::CraftZone,
            SemanticRole::GatewayPortal,  SemanticRole::BundledStop,
            SemanticRole::AcceptTask,     SemanticRole::InfraBridge,
            SemanticRole::CargoSpilled,
        };
        std::set<MarkerGlyphShape> coreShapes;
        for (SemanticRole r : coreRoles) {
            const SemanticMarkerStyle st = GetSemanticMarkerStyle(r, pal);
            CHECK_MSG(coreShapes.insert(st.shape).second, st.shortLabel);
        }
    }

    // Smoke-test DrawSemanticGlyph across all 12 MarkerGlyphShapes onto a real ImDrawList
    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    io.Fonts->AddFontDefault();
    unsigned char* pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    ImGui::NewFrame();

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    CHECK(dl != nullptr);
    const HudPalette& pal = GetHudPalette(1);
    for (size_t i = 0; i < kRoleCount; ++i) {
        const SemanticMarkerStyle st = GetSemanticMarkerStyle(static_cast<SemanticRole>(i), pal);
        const int beforeVtx = dl->VtxBuffer.Size;
        DrawSemanticGlyph(dl, ImVec2(100.0f + static_cast<float>(i) * 24.0f, 100.0f), 8.5f, st,
                          1.0f);
        CHECK(dl->VtxBuffer.Size > beforeVtx);
    }
    // Null / degenerate drawlist calls must be safe no-ops
    DrawSemanticGlyph(nullptr, ImVec2(0, 0), 8.0f,
                      GetSemanticMarkerStyle(SemanticRole::TrackedDropoff, pal));
    DrawSemanticGlyph(dl, ImVec2(0, 0), 0.0f,
                      GetSemanticMarkerStyle(SemanticRole::TrackedDropoff, pal));
    DrawSemanticGlyph(dl, ImVec2(0, 0), 8.0f,
                      GetSemanticMarkerStyle(SemanticRole::TrackedDropoff, pal), 0.0f);
    ImGui::EndFrame();
    ImGui::DestroyContext(ctx);
}

void TestFitTextCache() {
    ImGuiContext* ctx = ImGui::CreateContext();
    CHECK(ctx != nullptr);
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    ImFont* font = io.Fonts->AddFontDefault();
    CHECK(font != nullptr);
    unsigned char* pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    CHECK(pixels != nullptr && texW > 0 && texH > 0);

    FitTextCache cache;
    const float fontSize = 18.0f;

    // Null / empty / tight edge cases
    CHECK(cache.FitText(nullptr, fontSize, "Hello", 100.0f).empty());
    CHECK(cache.FitText(font, 0.0f, "Hello", 100.0f).empty());
    CHECK(cache.FitText(font, fontSize, "", 100.0f).empty());
    CHECK(cache.FitText(font, fontSize, "Hello", 0.0f).empty());
    CHECK(cache.FitText(font, fontSize, "Hello", 4.0f).empty());
    CHECK(cache.FitText(font, fontSize, "Hello", 10.0f).empty());  // narrower than "..."

    // ASCII exact fit vs truncation
    const std::string_view ascii = "Black River Lumber Mill - Wooden Planks x2";
    const std::string_view fullFit = cache.FitText(font, fontSize, ascii, 800.0f);
    CHECK(fullFit == ascii);
    CHECK(fullFit.data()[fullFit.size()] == '\0');

    const std::string_view tightFit = cache.FitText(font, fontSize, ascii, 120.0f);
    CHECK(!tightFit.empty());
    CHECK(tightFit.size() < ascii.size());
    CHECK(tightFit.ends_with("..."));
    CHECK(font->CalcTextSizeA(fontSize, 1e6f, 0.0f, tightFit.data(),
                              tightFit.data() + tightFit.size())
              .x <= 120.0f + 0.01f);

    // Multi-byte UTF-8 corpus: Lithuanian, Cyrillic, CJK, middle-dot, 4-byte emoji
    const std::string utf8Samples[] = {
        "Black River · Sawmill · Metal Beams x2 · 340 m",
        "Ąžuolynas · Šiaulių krovinių bazė · Ūkininkų tiltas · Žemaitija",
        "Таймыр · Болота · Затонувшая станция · Доставка груза",
        "雪地奔驰 · 密歇根黑河木材厂 · 运送木板与金属梁",
        "Convoy \xF0\x9F\x9A\x9A Delivery \xF0\x9F\x93\xA6 Ready \xF0\x9F\x8F\x81",
    };

    for (const std::string& sample : utf8Samples) {
        CHECK(IsValidUtf8(sample));
        for (float w = 5.0f; w <= 420.0f; w += 3.0f) {
            const std::string_view out = cache.FitText(font, fontSize, sample, w);
            CHECK_MSG(IsValidUtf8(out), sample.c_str());
            if (!out.empty()) {
                CHECK(out.data()[out.size()] == '\0');
                const float measured =
                    font->CalcTextSizeA(fontSize, 1e6f, 0.0f, out.data(), out.data() + out.size())
                        .x;
                CHECK_MSG(measured <= w + 0.01f, sample.c_str());
            }
        }
    }

    // Malformed UTF-8 inputs must NEVER produce invalid UTF-8 output
    const std::string malformedSamples[] = {
        std::string("Lumber Mill\xC3"),             // truncated 2-byte lead
        std::string("Bridge\xE2\x82"),              // truncated 3-byte sequence
        std::string("Cargo\xFF\xFE\x80"),           // invalid bytes
        std::string("Overlong\xC0\xAF"),            // overlong '/'
        std::string("Surrogate\xED\xA0\x80tail"),   // UTF-16 surrogate
    };
    for (const std::string& bad : malformedSamples) {
        const std::string_view wideOut = cache.FitText(font, fontSize, bad, 600.0f);
        CHECK(IsValidUtf8(wideOut));
        const std::string_view narrowOut = cache.FitText(font, fontSize, bad, 80.0f);
        CHECK(IsValidUtf8(narrowOut));
    }

    // Cache value stability, zero-growth scratch, and deterministic pointer reuse verification.
    cache.Clear();
    cache.ResetStats();
    CHECK(cache.Size() == 0);

    std::vector<std::string> hudLabels;
    for (int i = 0; i < 48; ++i) {
        hudLabels.push_back("Mission #" + std::to_string(i) + " · Timber Delivery @ Warehouse " +
                            std::to_string(i));
    }

    // Frame 1: cold misses; keep the reference fitted strings for value comparison.
    std::vector<std::string> expectedFitted;
    expectedFitted.reserve(hudLabels.size());
    for (const std::string& lbl : hudLabels) {
        const std::string_view res = cache.FitText(font, fontSize, lbl, 165.0f);
        CHECK(!res.empty());
        CHECK(IsValidUtf8(res));
        expectedFitted.emplace_back(res);
    }
    const uint64_t missesAfterWarmup = cache.Misses();
    const size_t scratchCapAfterWarmup = cache.ScratchCapacity();
    CHECK(missesAfterWarmup == hudLabels.size());
    CHECK(cache.Hits() == 0);
    CHECK(scratchCapAfterWarmup >= 256);

    // Frames 2..201: values must stay stable with ZERO heap allocations. Set-associative
    // collisions are legal and may evict entries, so pointer identity is NOT required here.
    g_allocCount.store(0, std::memory_order_relaxed);
    g_trackAllocs.store(true, std::memory_order_relaxed);
    for (int frame = 0; frame < 200; ++frame) {
        for (size_t i = 0; i < hudLabels.size(); ++i) {
            const std::string_view res = cache.FitText(font, fontSize, hudLabels[i], 165.0f);
            CHECK(res == std::string_view(expectedFitted[i]));
            CHECK(IsValidUtf8(res));
        }
    }
    g_trackAllocs.store(false, std::memory_order_relaxed);
    CHECK(g_allocCount.load(std::memory_order_relaxed) == 0);
    CHECK(cache.ScratchCapacity() == scratchCapAfterWarmup);

    // Pointer stability is guaranteed while entries stay resident (<= kWays per set). Four labels
    // fit even if they all hash to one set, so this deterministic check detects accidental rebuilds.
    cache.Clear();
    cache.ResetStats();
    const std::vector<std::string> pinLabels = {
        "Pin label A · Warehouse", "Pin label B · Sawmill",
        "Pin label C · Gateway", "Pin label D · Fuel Station"};
    std::vector<const char*> pinnedPtrs;
    pinnedPtrs.reserve(pinLabels.size());
    for (const std::string& lbl : pinLabels) {
        const std::string_view res = cache.FitText(font, fontSize, lbl, 165.0f);
        CHECK(!res.empty());
        pinnedPtrs.push_back(res.data());
    }
    for (int frame = 0; frame < 100; ++frame) {
        for (size_t i = 0; i < pinLabels.size(); ++i) {
            const std::string_view res = cache.FitText(font, fontSize, pinLabels[i], 165.0f);
            CHECK(res.data() == pinnedPtrs[i]);
        }
    }
    CHECK(cache.Misses() == pinLabels.size());
    CHECK(cache.Hits() == 100ULL * pinLabels.size());

    // Pre-built strings <= 64 bytes must incur ZERO heap allocations even on cache misses & evictions
    std::vector<std::string> stressStrings;
    stressStrings.reserve(2000);
    for (int i = 0; i < 2000; ++i) {
        stressStrings.push_back("Stress #" + std::to_string(i) + " · Mission Cargo Leg");
    }
    g_allocCount.store(0, std::memory_order_relaxed);
    g_trackAllocs.store(true, std::memory_order_relaxed);
    for (const std::string& s : stressStrings) {
        const std::string_view res = cache.FitText(font, fontSize, s, 140.0f);
        CHECK(!res.empty());
        CHECK(IsValidUtf8(res));
        CHECK(cache.Size() <= FitTextCache::Capacity());
    }
    g_trackAllocs.store(false, std::memory_order_relaxed);
    CHECK(g_allocCount.load(std::memory_order_relaxed) == 0);
    CHECK(cache.Size() == FitTextCache::Capacity());
    CHECK(cache.ScratchCapacity() == scratchCapAfterWarmup);

    cache.Clear();
    CHECK(cache.Size() == 0);

    ImGui::DestroyContext(ctx);
}

void TestHudLayoutPlanKeepouts() {
    // 1. Exact VXNQRQoL-capture.png reproduction: 1080p, hudScale=1.05, Bottom-Right Full-Map,
    //    active tracked objective -> speed plate above full-map must clear native top-right text!
    {
        Config cfg{};
        cfg.hudScale = 1.05f;
        cfg.minimapCorner = 2;  // Bottom-Right
        cfg.minimapSize = 320;
        cfg.bottomClearance = 400.0f;
        cfg.showMinimapHud = true;
        const UiMetrics m = ComputeUiMetrics(ImVec2(1920.0f, 1080.0f), cfg);
        const HudLayoutPlan plan =
            ComputeHudLayoutPlan(m, cfg, /*hasActiveObjective=*/true, /*zoomStep=*/2,
                                 /*circular=*/false, /*showInstruments=*/true);
        CHECK(!plan.nativeTopRightKeepout.Empty());
        CHECK(!plan.minimapOuterRect.Overlaps(plan.nativeTopRightKeepout));
        CHECK(plan.minimapOuterRect.minY >= plan.nativeTopRightKeepout.maxY - 0.5f);
        CHECK(!plan.compassRect.Overlaps(plan.minimapOuterRect));
    }

    // 2. Top-Right corner with active tracked objective -> minimap starts below native objective.
    {
        Config cfg{};
        cfg.minimapCorner = 0;  // Top-Right
        const UiMetrics m = ComputeUiMetrics(ImVec2(1920.0f, 1080.0f), cfg);
        const HudLayoutPlan plan =
            ComputeHudLayoutPlan(m, cfg, /*hasActiveObjective=*/true, /*zoomStep=*/0,
                                 /*circular=*/true, /*showInstruments=*/true);
        CHECK(!plan.minimapOuterRect.Overlaps(plan.nativeTopRightKeepout));
        CHECK(plan.minimapRect.minY >= plan.nativeTopRightKeepout.maxY - 0.5f);
    }

    // 3. No active objective -> keepout is empty so top-right minimap can sit at topClearance.
    {
        Config cfg{};
        cfg.minimapCorner = 0;
        const UiMetrics m = ComputeUiMetrics(ImVec2(1920.0f, 1080.0f), cfg);
        const HudLayoutPlan plan =
            ComputeHudLayoutPlan(m, cfg, /*hasActiveObjective=*/false, /*zoomStep=*/0,
                                 /*circular=*/true, /*showInstruments=*/true);
        CHECK(plan.nativeTopRightKeepout.Empty());
        CHECK(plan.minimapRect.minY < 100.0f);
    }
}

}  // namespace

int main() {
    TestUiMetricsResolutions();
    TestPalettesAndContrast();
    TestSemanticMarkerStyles();
    TestFitTextCache();
    TestHudLayoutPlanKeepouts();

    if (g_failures == 0) {
        std::printf("PASS: all ui_theme tests succeeded (0 failures)\n");
        return 0;
    }
    std::fprintf(stderr, "FAIL: %d ui_theme test assertion(s) failed\n", g_failures);
    return 1;
}

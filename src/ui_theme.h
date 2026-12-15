// SPDX-License-Identifier: MIT
// Unified DPI/ultrawide HUD scaling (UiMetrics), accessible color palettes (HudPalette),
// WCAG contrast measurement, geometric semantic markers, and zero-alloc FitTextCache.
// Pure C++20 + imgui.h + types.h (zero Win32 dependencies).
#pragma once

#include "imgui.h"
#include "types.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Axis-aligned 2D screen-space rectangle in display pixels.
struct UiRect {
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;

    float Width() const noexcept { return maxX > minX ? (maxX - minX) : 0.0f; }
    float Height() const noexcept { return maxY > minY ? (maxY - minY) : 0.0f; }
    float CenterX() const noexcept { return (minX + maxX) * 0.5f; }
    float CenterY() const noexcept { return (minY + maxY) * 0.5f; }
    bool Empty() const noexcept { return maxX <= minX || maxY <= minY; }

    bool Overlaps(const UiRect& other, float pad = 0.0f) const noexcept {
        if (Empty() || other.Empty()) return false;
        return (minX - pad < other.maxX) && (maxX + pad > other.minX) &&
               (minY - pad < other.maxY) && (maxY + pad > other.minY);
    }

    bool ContainsRect(const UiRect& inner, float eps = 0.5f) const noexcept {
        if (Empty() || inner.Empty()) return false;
        return inner.minX >= minX - eps && inner.maxX <= maxX + eps &&
               inner.minY >= minY - eps && inner.maxY <= maxY + eps;
    }
};

// Unified DPI, user HUD scale, and ultrawide safe-zone layout metrics for every HUD surface.
struct UiMetrics {
    // Viewport & scaling factors
    float displayW = 1920.0f;
    float displayH = 1080.0f;
    float aspect = 16.0f / 9.0f;
    float baseScale = 1.0f;   // displayH / 1080.0f
    float userScale = 1.0f;   // clamp(cfg.hudScale, 0.70f, 1.75f)
    float scale = 1.0f;       // clamp(baseScale * userScale, 0.65f, 2.50f)

    // Ultrawide safe-zone horizontal band (centers corner HUDs within comfortable sightlines)
    float safeMinX = 0.0f;
    float safeMaxX = 1920.0f;
    float safeWidth = 1920.0f;
    float safeMinY = 0.0f;
    float safeMaxY = 1080.0f;
    float safeHeight = 1080.0f;
    float safeCenterX = 960.0f;
    bool ultrawideClamped = false;

    // Scaled HUD panel dimensions
    float minimapSize = 320.0f;          // Zoom step 0: Cruising
    float minimapRegionalSize = 358.4f;  // Zoom step 1: Regional
    float minimapFullMapSize = 460.8f;   // Zoom step 2: Full-Map Tactical
    float boardW = 1120.0f;              // F12 Dispatch Board width
    float boardH = 620.0f;               // F12 Dispatch Board height
    float drawerW = 382.0f;              // Stopped Dispatch Drawer width
    float compassW = 460.0f;             // Horizon Compass Bar width
    float compassH = 28.0f;              // Horizon Compass tape height
    float margin = 18.0f;                // Base outer margin
    float topClearance = 28.0f;          // Top edge HUD clearance
    float bottomClearance = 400.0f;      // Bottom clearance above native gearbox/handbrake HUD
    float panelPad = 12.0f;              // Standard interior panel padding
    float boardPad = 18.0f;              // F12 board interior padding
    float toastMaxW = 560.0f;            // Toast / milestone max text width
    float markerScale = 1.0f;            // Effective scaled marker multiplier
    float rigBayLeftBound = 216.0f;      // Safe left X bound for bottom-center cargo bay
    float rigBayRightBound = 1662.0f;    // Safe right X bound for bottom-center cargo bay

    // Target rasterized font sizes (rounded integer pixels for sharp atlas baking)
    float fontMicroPx = 16.0f;
    float fontSmallPx = 19.0f;
    float fontRegPx = 22.0f;
    float fontBoldPx = 26.0f;

    float MinimapSizeForZoomStep(int zoomStep) const noexcept;
    UiRect SafeZoneRect() const noexcept;
    UiRect CompassRect() const noexcept;
    UiRect DrawerRect() const noexcept;
    UiRect DrawerRectAvoidingMinimap(int minimapCorner, const UiRect& minimapRect) const noexcept;
    UiRect BoardRect() const noexcept;
    UiRect MinimapRectForCorner(int corner, int zoomStep = 0, bool circular = true,
                                bool showInstruments = true) const noexcept;
};

// Computes unified resolution-, user-scale-, and ultrawide-aware layout metrics.
UiMetrics ComputeUiMetrics(ImVec2 displaySize, const Config& cfg) noexcept;

// Unified HUD layout plan reserving native SnowRunner HUD keepouts (top-right tracked
// objective text and bottom-right handbrake/gearbox cluster) so overlay panels stay clear.
struct HudLayoutPlan {
    UiRect minimapRect;
    UiRect minimapOuterRect;  // Includes speed/map plate (above box for bottom square/full-map)
    UiRect compassRect;
    UiRect drawerRect;
    UiRect nativeTopRightKeepout;
    UiRect nativeBottomRightKeepout;
};

HudLayoutPlan ComputeHudLayoutPlan(const UiMetrics& m, const Config& cfg,
                                   bool hasActiveObjective, int zoomStep = 0,
                                   bool circular = true, bool showInstruments = true) noexcept;

// Returns true when the ImGui font atlas should be rebuilt because display/HUD scale
// shifted by more than 12% relative to the scale the atlas was rasterized for.
bool NeedsFontRebuild(float loadedForScale, float currentScale) noexcept;

// --- Semantic Color Palettes & Accessibility ---

enum class HudColorTheme : int {
    Industrial = 0,        // SnowRunner Field-Instrument default palette
    ColorblindSafe = 1,    // Okabe-Ito derived high-distinction CVD-safe palette
    HighContrastSnow = 2,  // High-opacity charcoal scrims & bright edges for bright snowfields
    Count = 3,
};

struct HudPalette {
    int themeId = 0;
    const char* name = "Industrial Default";
    bool highContrast = false;

    // Surfaces
    ImU32 glassTint = 0;
    ImU32 glassTintSolid = 0;
    ImU32 glassModal = 0;
    ImU32 bgRecessed = 0;
    ImU32 bgPill = 0;
    ImU32 border = 0;
    ImU32 borderStrong = 0;
    ImU32 divider = 0;
    ImU32 scrimBackdrop = 0;
    ImU32 panelShadow = 0;
    ImU32 rowHighlightBg = 0;

    // Text
    ImU32 textPrimary = 0;
    ImU32 textSecondary = 0;
    ImU32 textMuted = 0;
    ImU32 textShadow = 0;

    // Semantic accents
    ImU32 amber = 0;       // tracked / primary mission
    ImU32 emerald = 0;     // pickup / match / positive
    ImU32 cyan = 0;        // info / available / nav
    ImU32 slateBlue = 0;   // garage / neutral service
    ImU32 warn = 0;        // amber-orange caution
    ImU32 danger = 0;      // critical / tip / spill
    ImU32 brass = 0;       // unlocks / progression / craft
    ImU32 fuelYellow = 0;  // fuel stations & range

    // Minimap terrain & route accents
    ImU32 routeTracked = 0;
    ImU32 routePickup = 0;
    ImU32 routeGateway = 0;
    ImU32 routeBundled = 0;
    ImU32 breadcrumbFast = 0;
    ImU32 breadcrumbSlow = 0;
    ImU32 hazardMud = 0;
    ImU32 hazardWater = 0;
    ImU32 hazardSlope = 0;
};

// Returns the immutable palette for the requested theme (0=Industrial, 1=Colorblind-Safe,
// 2=High-Contrast Snow; unknown values safely fall back to Industrial Default).
const HudPalette& GetHudPalette(int colorTheme) noexcept;
const char* GetHudThemeName(int colorTheme) noexcept;

// Alpha-composites `fg` over opaque RGB of `bg` (standard SRC_ALPHA / INV_SRC_ALPHA blend).
ImU32 CompositeOver(ImU32 fg, ImU32 bg) noexcept;

// WCAG 2.1 relative luminance in [0.0, 1.0] (ignores alpha; composite first if translucent).
float RelativeLuminance(ImU32 color) noexcept;

// WCAG 2.1 contrast ratio in [1.0, 21.0]. Translucent `fg` is alpha-composited onto `bg`'s RGB
// prior to luminance evaluation so semi-transparent muted inks are measured honestly.
float ContrastRatio(ImU32 fg, ImU32 bg) noexcept;

// WCAG 2.1 contrast ratio of `fg` rendered atop translucent `panelBg` over `sceneBg`
// (e.g. evaluating High-Contrast Snow legibility against bright white daylight snowfields).
float ContrastRatioOverBackdrop(ImU32 fg, ImU32 panelBg, ImU32 sceneBg) noexcept;

// --- Accessible Shape/Glyph Mapping (never rely on color alone) ---

enum class MarkerGlyphShape : uint8_t {
    Star = 0,
    TriangleUp,
    TriangleDown,
    Diamond,
    DoubleChevron,
    Hexagon,
    Square,
    Circle,
    Cross,
    Flag,
    WarningTriangle,
    Shield,
};

enum class SemanticRole : uint8_t {
    TrackedDropoff = 0,
    PickupWarehouse,
    DropoffZone,
    CraftZone,
    GatewayPortal,
    BundledStop,
    AcceptTask,
    VisitScout,
    InfraBridge,
    CargoOnboardPacked,
    CargoOnboardLoose,
    CargoSpilled,
    CargoUnlockBlocked,
    FuelStation,
    Garage,
    TrailerStore,
    RepairRecover,
    Watchtower,
    Upgrade,
    HazardMud,
    HazardWater,
    HazardSlope,
    Count,
};

struct SemanticMarkerStyle {
    ImU32 color = 0;
    MarkerGlyphShape shape = MarkerGlyphShape::Circle;
    const char* prefixTag = "";   // Distinct ASCII badge tag, e.g. "[TRK]", "[LOAD]", "[MUD]"
    const char* shortLabel = "";  // Concise role label, e.g. "TRACKED", "PICKUP"
    bool highPriority = false;    // Elevated border/halo emphasis for active/critical markers
};

// Maps every mission, cargo, service, and hazard role to a theme-aware color + distinct
// geometric shape + unique ASCII prefix tag so color is never the sole channel.
SemanticMarkerStyle GetSemanticMarkerStyle(SemanticRole role, const HudPalette& palette) noexcept;

// Renders the geometric silhouette of `style` onto `dl` (pure ImDrawList vector primitives).
void DrawSemanticGlyph(ImDrawList* dl, const ImVec2& center, float radius,
                       const SemanticMarkerStyle& style, float alpha = 1.0f,
                       ImU32 outlineCol = IM_COL32(6, 10, 14, 235)) noexcept;

// --- Zero-Alloc Bounded Set-Associative LRU FitTextCache ---
// Replaces per-frame std::vector + substring allocations during ellipsis fitting.
// 64 sets x 4 ways (256 entries) gives O(1) lookups with deterministic LRU eviction,
// a single-pass O(N) RFC 3629 UTF-8 codepoint boundary scanner, and reusable scratch memory.
class FitTextCache {
public:
    static constexpr size_t kNumSets = 64;
    static constexpr size_t kWays = 4;
    static constexpr size_t kCapacity = kNumSets * kWays;

    FitTextCache();

    // Fits `text` inside `maxWidth` pixels with "..." truncation on valid UTF-8 codepoint
    // boundaries. Returned std::string_view is NUL-terminated and backed by internal cache
    // storage (valid until evicted by subsequent misses in the same set or Clear()).
    std::string_view FitText(ImFont* font, float fontSize, std::string_view text, float maxWidth);

    // Clears all cached entries (call after rebuilding/destroying ImFontAtlas!).
    void Clear() noexcept;

    void ResetStats() noexcept {
        hits_ = 0;
        misses_ = 0;
    }

    uint64_t Hits() const noexcept { return hits_; }
    uint64_t Misses() const noexcept { return misses_; }
    size_t Size() const noexcept { return occupiedCount_; }
    static constexpr size_t Capacity() noexcept { return kCapacity; }

    // Exposes scratch buffer capacity for unit-test allocation-stability assertions.
    size_t ScratchCapacity() const noexcept { return scratchBounds_.capacity(); }

private:
    struct Entry {
        const ImFont* font = nullptr;
        int32_t fontSizeQ = 0;  // quarter-pixel quantized fontSize
        int32_t maxWidthQ = 0;  // half-pixel floored maxWidth
        uint64_t hash = 0;
        uint64_t lastUsedTick = 0;
        bool occupied = false;
        std::string keyText;
        std::string fittedText;
    };

    static uint64_t HashKey(const ImFont* font, int32_t fontSizeQ, int32_t maxWidthQ,
                            std::string_view text) noexcept;
    static void CollectUtf8Boundaries(std::string_view text, std::vector<size_t>& outBounds);
    void ComputeFittedText(ImFont* font, float fontSize, std::string_view text, float maxWidth,
                           std::string& out);

    std::array<Entry, kCapacity> entries_{};
    std::vector<size_t> scratchBounds_;
    uint64_t clock_ = 0;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
    size_t occupiedCount_ = 0;
};

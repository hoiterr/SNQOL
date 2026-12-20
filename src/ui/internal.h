// SPDX-License-Identifier: MIT
// Shared internal UI theme palette, layout metrics, and modular panel declarations.
#pragma once

#include "../hud_motion.h"
#include "../hud_state.h"
#include "../ui.h"
#include "../ui_art.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

// Declared in ../copilot_advisors.h (global namespace). Forward-declared here so UI
// translation units can reference hazard badges without pulling the advisor header.
struct RouteHazardPoint;

namespace ui_internal {

struct UiThemeColors {
    // Surfaces & containers
    ImU32 glassTint = 0;
    ImU32 glassTintSolid = 0;
    ImU32 glassModal = 0;
    ImU32 modalBackdrop = 0;
    ImU32 bgRecessed = 0;
    ImU32 bgPill = 0;
    ImU32 bgPlateDark = 0;
    ImU32 bgBadgeDark = 0;
    ImU32 bgBadgeTracked = 0;
    ImU32 bgMicroLabel = 0;
    ImU32 bgQuickWinBadge = 0;
    ImU32 bgZonePlate = 0;
    ImU32 bgZoneHalo = 0;
    ImU32 bgPinFill = 0;
    ImU32 bgNorthBadge = 0;
    ImU32 bgScaleBar = 0;
    ImU32 bgZoomBadge = 0;
    ImU32 bgKeycap = 0;
    ImU32 bgKeycapBoard = 0;
    ImU32 bgSlotEmpty = 0;
    ImU32 bgRingFill = 0;
    ImU32 bgCheckFill = 0;
    ImU32 bgCrateBorder = 0;
    ImU32 bgCrateSeam = 0;

    // Shadows, casings & borders
    ImU32 shadowTextFar = 0;
    ImU32 shadowTextNear = 0;
    ImU32 shadowDiscOuter = 0;
    ImU32 shadowDiscInner = 0;
    ImU32 shadowRectDrop = 0;
    ImU32 shadowInsetLine = 0;
    ImU32 outlineDark = 0;
    ImU32 arrowOutline = 0;
    ImU32 roadCasingDash = 0;
    ImU32 roadCasingSolid = 0;
    ImU32 roadCasingChev = 0;
    ImU32 breadcrumbCasing = 0;
    ImU32 border = 0;
    ImU32 borderStrong = 0;
    ImU32 divider = 0;

    // Typography
    ImU32 textPrimary = 0;
    ImU32 textSecondary = 0;
    ImU32 textMuted = 0;
    ImU32 dangerTextBright = 0;

    // Semantic accents
    ImU32 amber = 0;
    ImU32 emerald = 0;
    ImU32 cyan = 0;
    ImU32 slateBlue = 0;
    ImU32 warn = 0;
    ImU32 danger = 0;
    ImU32 violet = 0;
    ImU32 fuelYellow = 0;
    ImU32 quickWin = 0;
    ImU32 white = 0;

    // Ribbons, tags & chrome
    ImU32 ribbonSpeedTop = 0;
    ImU32 ribbonSpeedBot = 0;
    ImU32 ribbonSpeedBorder = 0;
    ImU32 ribbonSpeedStripe = 0;
    ImU32 ribbonArrowTop = 0;
    ImU32 ribbonArrowBot = 0;
    ImU32 ribbonPinTop = 0;
    ImU32 ribbonPinBot = 0;
    ImU32 ribbonRankTop = 0;
    ImU32 ribbonRankBot = 0;
    ImU32 ribbonGoldBot = 0;
    ImU32 tagOverloadBot = 0;
    ImU32 tagUnpackedBot = 0;
    ImU32 tagBorderLight = 0;
    ImU32 tagStripeDark = 0;
    ImU32 looseSlotTint = 0;
    ImU32 progressTrack = 0;
    ImU32 topoAccentTint = 0;
    ImU32 topoHeaderTint = 0;

    // Minimap disc, bezel & player
    ImU32 mapDiscBg = 0;
    ImU32 bezelRing = 0;
    ImU32 bezelInner = 0;
    ImU32 bezelOuter = 0;
    ImU32 bezelTickMajor = 0;
    ImU32 bezelTickMid = 0;
    ImU32 bezelTickMinor = 0;
    ImU32 arcTrack = 0;
    ImU32 arcTickZero = 0;
    ImU32 arcTickMinor = 0;
    ImU32 tiltNeutral = 0;
    ImU32 playerAtlasTint = 0;
    ImU32 playerFill = 0;
    ImU32 playerStroke = 0;
    ImU32 playerOutline = 0;

    // Compass tape gradient
    ImU32 tapeBgEdge = 0;
    ImU32 tapeBgCenter = 0;
    ImU32 tapeRuleEdge = 0;
    ImU32 tapeRuleCenter = 0;
    ImU32 tapeWing = 0;

    // Route legs, terrain surfaces & breadcrumbs
    ImU32 trackedFallbackLeg = 0;
    ImU32 routePulseBase = 0;
    ImU32 routeRevealTip = 0;
    ImU32 surfaceDirtAmber = 0;
    ImU32 surfaceDirtOther = 0;
    ImU32 surfaceMud = 0;
    ImU32 surfaceTarmacLegend = 0;
    ImU32 surfaceDirtLegend = 0;
    ImU32 surfaceMudLegend = 0;
    ImU32 breadcrumbClean = 0;
    ImU32 breadcrumbMud = 0;
    ImU32 breadcrumbTilt = 0;
    ImU32 breadcrumbLegend = 0;
    ImU32 mudDotBg = 0;
    ImU32 mudDotOuter = 0;
    ImU32 mudDotInner = 0;
    ImU32 builtBridge = 0;

    // Minimap zone glyphs & waypoints
    ImU32 glyphFuel = 0;
    ImU32 glyphGarage = 0;
    ImU32 glyphTrailerStore = 0;
    ImU32 glyphGateway = 0;
    ImU32 glyphWarehouse = 0;
    ImU32 glyphCraftYard = 0;
    ImU32 glyphWatchtower = 0;
    ImU32 glyphUpgrade = 0;
    ImU32 glyphDropoff = 0;
    ImU32 glyphObjective = 0;
    ImU32 glyphGarageExit = 0;
    ImU32 waypointDefault = 0;
    ImU32 flagPole = 0;
};

struct UiLayoutMetrics {
    float displayW = 1920.0f;
    float displayH = 1080.0f;
    float safeX0 = 0.0f;
    float safeX1 = 1920.0f;
    float safeW = 1920.0f;
    float safeCenterX = 960.0f;
    float resScale = 1.0f;
    float userScale = 1.0f;
    float uiScale = 1.0f;
    float hudScale = 1.0f;        // Panel scale matching resScale * userScale, clamped [0.65..2.25]
    float fontBakedScale = 1.0f;  // Scale factor baked into UiFonts atlas

    ImVec2 DisplaySize() const noexcept { return ImVec2(displayW, displayH); }
    float ScaleFont(float bakedFontSize) const noexcept {
        const float logicalBase = bakedFontSize / std::max(0.5f, fontBakedScale);
        return std::max(10.0f, logicalBase * uiScale);
    }
};

struct UiContext {
    UiThemeColors theme;
    UiLayoutMetrics layout;
};

struct MinimapRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    bool drawn = false;
};

struct MicroLabel {
    ImVec2 anchor;
    std::string text;
    ImU32 accent = 0;
    int priority = 0;
};

enum class MarkerShape { TriangleUp, TriangleDown, Diamond, Square, Circle, Ring, Star, Flag };

// --- Theme & Layout Builders (primitives.cpp) ---
UiThemeColors BuildThemeColors(int colorTheme) noexcept;
UiLayoutMetrics ComputeLayoutMetrics(const ImVec2& displaySize, const Config& cfg) noexcept;

// --- Shared Primitives & Helpers (primitives.cpp) ---
bool HasType(const Zone& z, const char* type);
std::string Shorten(const std::string& value, size_t limit);
std::string FitText(ImFont* font, float fontSize, const std::string& text, float maxWidth);
std::string FormatDist(float meters, bool metric);
std::string FormatDistCompact(float meters, bool metric);
std::string FormatSpeed(float kmh, bool metric);
std::string FormatSlotsTag(int totalSlots, bool hasLogs);

void DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, ImU32 col,
                    const char* text, const UiThemeColors& theme);
void DrawHairline(ImDrawList* dl, float x0, float x1, float y, const UiThemeColors& theme,
                  float alpha = 1.0f);
ImVec2 DrawBadge(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, const char* text,
                 ImU32 bg, ImU32 fg, ImU32 border);

void DrawIconPortal(ImDrawList* dl, const ImVec2& c, float r, ImU32 col, const UiThemeColors& theme,
                    ImTextureID atlasTex = 0);
void DrawIconCheck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col, const UiThemeColors& theme,
                   ImTextureID atlasTex = 0);
void DrawBearingArrow(ImDrawList* dl, const ImVec2& center, float radius, float relAngleRad,
                      ImU32 color, const UiThemeColors& theme);

void DrawTexturedMapPoly(ImDrawList* dl, ImTextureID texture, const ImVec2& center, float half,
                         bool circular, float mapPx, float mapPz, float c, float s, float mpp,
                         float mirrorX, float mapX, float mapZ, ImU32 tint,
                         HudRuntimeState::FrameScratch& scratch);

void DrawShape(ImDrawList* dl, const ImVec2& p, float r, ImU32 color, MarkerShape shape,
               const UiThemeColors& theme);
ImU32 MinimapGlyphColor(MinimapZoneGlyph glyph, const UiThemeColors& theme) noexcept;
void DrawMinimapZoneIcon(ImDrawList* dl, const ImVec2& p, float r, MinimapZoneGlyph glyph,
                         float alpha, const UiThemeColors& theme);

void DrawDashedClippedLine(ImDrawList* dl, const ImVec2& a, const ImVec2& b, const ImVec2& center,
                           float maxR, bool circular, ImU32 color, float thickness, float dashLen,
                           float gapLen);
ImU32 TripBadgeColor(TripBadgeKind b, const UiThemeColors& theme) noexcept;
ImU32 StopKindColor(RouteStopKind kind, const UiThemeColors& theme) noexcept;
ImU32 StopKindColor(const RouteStop& st, const UiThemeColors& theme) noexcept;
const char* StopKindVerb(RouteStopKind kind) noexcept;
const char* StopKindVerb(const RouteStop& st) noexcept;
ImU32 SurfaceLegColor(ImU32 baseCol, RoadSurfaceKind surf, const UiThemeColors& theme) noexcept;

void DrawEdgeChevron(ImDrawList* dl, const ImVec2& center, const ImVec2& target, float half,
                     bool circular, ImU32 color, const UiThemeColors& theme);
ImVec2 WorldToMap(float dx, float dz, float c, float s, float mpp, float mirrorX,
                  const ImVec2& center) noexcept;
bool VisibleInMap(const ImVec2& p, const ImVec2& center, float half, bool circular,
                  float margin) noexcept;
bool ClipSegmentToMap(const ImVec2& a, const ImVec2& b, const ImVec2& center, float maxR,
                      bool circular, float& t0Out, float& t1Out) noexcept;
bool DrawClippedRoadPolyline(ImDrawList* dl, const std::vector<Vec2>& worldPts, float camX,
                             float camZ, float c, float s, float mpp, float mirrorX,
                             const ImVec2& center, float clipR, bool circular, ImU32 col,
                             float thickness, bool dashed, bool withChevrons,
                             HudRuntimeState::FrameScratch& scratch, const UiThemeColors& theme,
                             const RoadNavGrid* roadGrid = nullptr,
                             uint64_t activeBlockerMask = 0ULL,
                             uint64_t builtBlockerMask = 0ULL, float revealFrac = 1.0f);

// Semantic route-hazard badge (mud / water / snow / steep) drawn on the minimap and in the
// F12 legend so the glyph vocabulary is self-documenting.
void DrawMinimapHazardMarker(ImDrawList* dl, float uiScale, const ImVec2& p,
                             const RouteHazardPoint& hp, const UiThemeColors& theme,
                             float markerScale = 1.0f);

// --- Cohesive HUD Panels ---
MinimapRect DrawMinimap(ImDrawList* dl, const GameState& gs, const SaveState& save,
                        const Config& cfg, const LevelInfo& level, ImTextureID mapTex,
                        const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                        ImTextureID blurTex, ImTextureID atlasTex, HudRuntimeState& state,
                        const UiContext& ctx, const DroppedCargoAlert* droppedCargo = nullptr,
                        const RouteSurfaceProfile* activeSurfProf = nullptr,
                        const CoPilotAdvisoryBundle* advisories = nullptr);

float DrawHorizonCompassBar(ImDrawList* dl, const GameState& gs, const SaveState& save,
                            const Config& cfg, const LevelInfo* level, const MapLogistics& logi,
                            const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                            bool showStatus, bool showQuest, HudRuntimeState& state,
                            const UiContext& ctx, const DroppedCargoAlert* droppedCargo = nullptr,
                            const RouteSurfaceProfile* activeSurfProf = nullptr,
                            const CoPilotAdvisoryBundle* advisories = nullptr);

void DrawRigCargoBay(ImDrawList* dl, const SaveState& save, const Config& cfg,
                     const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                     ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                     HudRuntimeState& state, const UiContext& ctx);

void DrawStoppedDrawer(ImDrawList* dl, float anim, float openTimeSec, const SaveState& save,
                       const Config& cfg, const MapLogistics& logi, const UiFonts& fonts,
                       ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                       HudRuntimeState& state, const UiContext& ctx,
                       const RoutePlannerState* planner = nullptr);

int DrawLogisticsBoard(ImDrawList* dl, const LevelInfo& level, const SaveState& save,
                       const StringTable& strings, const MapLogistics& logi, const Config& cfg,
                       const UiFonts& fonts, int boardPage, ImTextureID blurTex,
                       ImTextureID atlasTex, const UiContext& ctx,
                       const SessionHaulStats* session = nullptr,
                       const RoutePlannerState* planner = nullptr,
                       HudRuntimeState::BoardState* boardState = nullptr,
                       const BoardNavState* boardNav = nullptr,
                       Config* mutableCfg = nullptr,
                       OverlayFeedback* feedback = nullptr);

void DrawMilestoneRibbon(ImDrawList* dl, const MilestoneBanner& banner, const Config& cfg,
                         const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                         const UiContext& ctx, float minTopY = 0.0f);

float DrawToastPill(ImDrawList* dl, const UiToast& toast, const Config& cfg, const UiFonts& fonts,
                    ImTextureID blurTex, ImTextureID atlasTex, const UiContext& ctx,
                    float minTopY = 0.0f, HudRuntimeState::ToastStackState* stack = nullptr);

void DrawMenuHiddenNotice(ImDrawList* dl, const GameState& gs, const Config& cfg,
                          const UiFonts& fonts, const UiContext& ctx);

void DrawFirstRunShortcutHint(ImDrawList* dl, const Config& cfg, const UiFonts& fonts,
                              const UiContext& ctx, float minTopY);

}  // namespace ui_internal

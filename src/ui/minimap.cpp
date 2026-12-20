// SPDX-License-Identifier: MIT
// Minimap renderer: disc + terrain, breadcrumbs, road polylines, 4-tier markers,
// collision-free micro-labels, machined bezel ring, curved tilt/fuel gauges & speed plate.
#include "internal.h"
#include "../copilot_advisors.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <set>
#include <string>
#include <vector>

namespace ui_internal {

namespace {

using ui_art::ChamferSpec;
using ui_art::DrawArcStroke;
using ui_art::DrawAtlasSprite;
using ui_art::DrawAtlasSpriteRotated;
using ui_art::DrawAttitudeBubble;
using ui_art::DrawChamferedPanel;
using ui_art::DrawOdometerText;
using ui_art::DrawSkewedRibbon;
using ui_art::DrawStopLockRipple;
using ui_art::HudSprite;
using ui_art::MeasureOdometerTextWidth;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;
using ui_art::kPi;
using ui_art::kTwoPi;

constexpr size_t kMaxMicroLabels = 64;

struct LabelBuffer {
    MicroLabel items[kMaxMicroLabels];
    size_t count = 0;

    void Push(const ImVec2& anchor, std::string text, ImU32 accent, int priority) {
        if (count < kMaxMicroLabels) {
            items[count++] = MicroLabel{anchor, std::move(text), accent, priority};
            return;
        }
        // Replace lowest-priority entry when full so highest-priority labels never drop.
        size_t minIdx = 0;
        for (size_t i = 1; i < count; ++i) {
            if (items[i].priority < items[minIdx].priority) minIdx = i;
        }
        if (priority > items[minIdx].priority) {
            items[minIdx] = MicroLabel{anchor, std::move(text), accent, priority};
        }
    }
};

struct MinimapView {
    int zoomStep = 0;
    bool isRegional = false;
    bool isFullMap = false;
    bool useCircle = true;
    bool effRotate = true;
    bool onLeft = false;
    bool onBottom = true;
    bool metric = true;
    bool hasRouteGuide = false;

    float uiScale = 1.0f;
    float dt = 0.0f;
    float size = 320.0f;
    float half = 160.0f;
    float mirrorX = -1.0f;
    float effZoomMeters = 180.0f;
    float camX = 0.0f;
    float camZ = 0.0f;
    float c = 1.0f;
    float s = 0.0f;
    float mpp = 1.0f;
    float activeLegRevealFrac = 1.0f;

    ImVec2 center{};
    ImVec2 pmin{};
    ImVec2 pmax{};
    ImVec2 playerScreenPos{};
    MinimapRect outRect{};
};

MinimapView ComputeMinimapView(const GameState& gs, const SaveState& save, const Config& cfg,
                               const LevelInfo& level, const MapLogistics& logi,
                               HudRuntimeState& state, const UiLayoutMetrics& layout) {
    MinimapView v;
    auto& mm = state.minimap;
    const ImGuiIO& io = ImGui::GetIO();

    v.dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    v.uiScale = layout.uiScale;
    v.metric = save.metricSystem;
    v.zoomStep = std::clamp(cfg.minimapZoomStep, 0, 2);
    v.isRegional = (v.zoomStep == 1);
    v.isFullMap = (v.zoomStep == 2);
    v.useCircle = v.isFullMap ? false : cfg.circularMinimap;
    v.effRotate = v.isFullMap ? false : cfg.rotateWithPlayer;
    v.onLeft = (cfg.minimapCorner == 1 || cfg.minimapCorner == 3);
    v.onBottom = (cfg.minimapCorner >= 2);
    v.mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;

    // Animate in 1080p-logical pixels so MinimapSizeAnimator's [140, 560] bounds never choke 4K,
    // then scale cleanly with layout.uiScale and clamp inside the active safe-zone.
    const float baseLogical = static_cast<float>(cfg.minimapSize);
    const float targetLogical = v.isFullMap
                                    ? std::clamp(baseLogical * 1.44f, 420.0f, 520.0f)
                                    : (v.isRegional ? std::min(baseLogical * 1.10f, 380.0f)
                                                    : baseLogical);
    const float animLogical = mm.sizeAnim.Update(level.id, targetLogical, v.dt);
    const float maxSafeDiameter = std::min(layout.safeW * 0.48f, layout.displayH * 0.72f);
    v.size = std::max(100.0f, std::min(animLogical * v.uiScale, maxSafeDiameter));
    v.half = v.size * 0.5f;

    const float scaledMargin = cfg.minimapMargin * v.uiScale;
    const float topMargin = std::max(scaledMargin, cfg.topClearance * v.uiScale);
    const float bottomMargin = std::max(scaledMargin, cfg.bottomClearance * v.uiScale);
    const bool hasNativeObjective = logi.tracked.hasTracked || !save.tracked.empty();
    const float nativeObjKeepoutY =
        (!v.onLeft && hasNativeObjective) ? (174.0f * (layout.displayH / 1080.0f)) : 0.0f;
    const float topPlateH =
        (v.onBottom && !v.useCircle && (cfg.showMinimapHud || cfg.showInstruments))
            ? (36.0f * v.uiScale + (cfg.showPositionCoords ? 18.0f * v.uiScale : 0.0f))
            : 0.0f;
    const float effectiveTopFloor =
        std::max(topMargin, nativeObjKeepoutY) + topPlateH;
    const float rawCy = v.onBottom ? (layout.displayH - v.half - bottomMargin)
                                   : (v.half + std::max(topMargin, nativeObjKeepoutY));
    const float minCy =
        v.half + std::max(effectiveTopFloor, topMargin + (v.onBottom ? 62.0f * v.uiScale : 0.0f));
    const float maxCy = std::max(minCy, layout.displayH - v.half - 22.0f * v.uiScale);

    const float leftBezelPad =
        (v.useCircle && cfg.showInstruments) ? std::max(scaledMargin, 96.0f * v.uiScale)
                                             : scaledMargin;
    const float rightBezelPad =
        (v.useCircle && cfg.showInstruments) ? std::max(scaledMargin, 44.0f * v.uiScale)
                                             : scaledMargin;

    v.center = ImVec2(v.onLeft ? (layout.safeX0 + leftBezelPad + v.half)
                               : (layout.safeX1 - v.half - rightBezelPad),
                      std::clamp(rawCy, minCy, maxCy));
    v.pmin = ImVec2(v.center.x - v.half, v.center.y - v.half);
    v.pmax = ImVec2(v.center.x + v.half, v.center.y + v.half);
    v.outRect = MinimapRect{v.pmin.x - 16.0f * v.uiScale,
                            v.pmin.y - std::max(8.0f * v.uiScale, topPlateH),
                            v.pmax.x + 16.0f * v.uiScale, v.pmax.y + 38.0f * v.uiScale, true};

    v.hasRouteGuide = logi.route.active && logi.route.activeStopIndex >= 0 &&
                      logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
    float activeStopDistForZoom = -1.0f;
    if (v.hasRouteGuide) {
        activeStopDistForZoom =
            logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)].distFromPlayer;
    }
    const float adaptiveCruiseZoom = mm.adaptiveZoom.Update(
        level.id, v.zoomStep, cfg.zoomMeters, gs.valid ? gs.speedKmh : 0.0f, activeStopDistForZoom,
        v.dt);
    v.effZoomMeters =
        v.isFullMap ? (0.52f * std::max(level.mapX, level.mapZ))
                    : (v.isRegional ? std::max(cfg.zoomMeters, 520.0f) : adaptiveCruiseZoom);
    v.camX = v.isFullMap ? 0.0f : gs.position.x;
    v.camZ = v.isFullMap ? 0.0f : gs.position.z;

    if (v.effRotate && std::hypot(gs.forward.x, gs.forward.z) > 1e-3f) {
        mm.lastValidRotAng =
            std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * (kPi / 180.0f);
    }
    const float targetAng = v.effRotate ? mm.lastValidRotAng : kPi;
    if (!mm.haveSmooth || mm.lastLevelId != level.id || mm.lastRotate != v.effRotate ||
        mm.lastZoomStep != v.zoomStep) {
        mm.smoothAng = targetAng;
        mm.haveSmooth = true;
        mm.lastLevelId = level.id;
        mm.lastRotate = v.effRotate;
        mm.lastZoomStep = v.zoomStep;
    } else if (cfg.smoothHeading) {
        const float diff = std::remainder(targetAng - mm.smoothAng, kTwoPi);
        mm.smoothAng += diff * ExpSmoothAlpha(v.dt, 14.0f);
    } else {
        mm.smoothAng = targetAng;
    }

    v.c = std::cos(mm.smoothAng);
    v.s = std::sin(mm.smoothAng);
    v.mpp = v.effZoomMeters / v.half;
    v.playerScreenPos =
        WorldToMap(gs.position.x - v.camX, gs.position.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX,
                   v.center);

    if (!v.hasRouteGuide) {
        mm.routeRevealKey = "__NONE__|" + level.id;
        mm.routeRevealSec = 2.0f;
    } else {
        const RouteStop& revStop =
            logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        const std::string revealKey = level.id + "|" + std::to_string(revStop.stepNumber) + "|" +
                                      revStop.zoneId + "|" +
                                      std::to_string(logi.route.stops.size());
        const bool sameLevelPrev =
            mm.routeRevealKey.size() > level.id.size() &&
            mm.routeRevealKey.compare(0, level.id.size(), level.id) == 0 &&
            mm.routeRevealKey[level.id.size()] == '|';
        const bool wasNoneOnSameLvl = (mm.routeRevealKey == ("__NONE__|" + level.id));
        if (mm.routeRevealKey != revealKey) {
            if ((sameLevelPrev || wasNoneOnSameLvl) && v.dt > 0.001f) {
                mm.routeRevealSec = v.dt;
            } else {
                mm.routeRevealSec = 2.0f;
            }
            mm.routeRevealKey = revealKey;
        } else if (mm.routeRevealSec < 2.0f) {
            mm.routeRevealSec = (v.dt <= 0.001f) ? 2.0f : std::min(2.0f, mm.routeRevealSec + v.dt);
        }
    }
    v.activeLegRevealFrac =
        (mm.routeRevealSec < 0.52f) ? hud_motion::EaseOutCubic(mm.routeRevealSec / 0.52f) : 1.0f;

    return v;
}

void DrawMinimapDiscAndTerrain(ImDrawList* dl, const MinimapView& v, const Config& cfg,
                               const LevelInfo& level, ImTextureID mapTex,
                               HudRuntimeState::FrameScratch& scratch,
                               const UiThemeColors& theme) {
    const ImU32 bg = ScaleAlpha(theme.mapDiscBg, cfg.opacity);
    if (v.useCircle) {
        dl->AddCircleFilled(ImVec2(v.center.x, v.center.y + 4.0f), v.half + 8.0f,
                            theme.shadowDiscOuter, 72);
        dl->AddCircleFilled(ImVec2(v.center.x, v.center.y + 2.5f), v.half + 4.0f,
                            theme.shadowDiscInner, 72);
        dl->AddCircleFilled(v.center, v.half, bg, 72);
    } else {
        dl->AddRectFilled(ImVec2(v.pmin.x - 3.0f, v.pmin.y + 3.0f),
                          ImVec2(v.pmax.x + 3.0f, v.pmax.y + 6.0f), theme.shadowRectDrop, 12.0f);
        dl->AddRectFilled(v.pmin, v.pmax, bg, 10.0f);
    }

    const float mapPx = v.camX + cfg.mapOffsetX;
    const float mapPz = v.camZ + cfg.mapOffsetZ;
    DrawTexturedMapPoly(dl, mapTex, v.center, v.half, v.useCircle, mapPx, mapPz, v.c, v.s, v.mpp,
                        v.mirrorX, level.mapX, level.mapZ, ScaleAlpha(theme.white, cfg.opacity),
                        scratch);
}

void DrawMinimapBreadcrumbs(ImDrawList* dl, const MinimapView& v, const GameState& gs,
                            const Config& cfg, const LevelInfo& level, HudRuntimeState& state,
                            const UiThemeColors& theme) {
    if (!cfg.showBreadcrumbs) return;
    auto& trail = state.minimap.trail;
    trail.Update(level.id, gs);
    const auto& pts = trail.samples;
    const size_t nPts = pts.size();
    for (size_t i = 1; i < nPts; ++i) {
        const float age = static_cast<float>(i) / static_cast<float>(nPts);
        const ImVec2 p0 = WorldToMap(pts[i - 1].x - v.camX, pts[i - 1].z - v.camZ, v.c, v.s, v.mpp,
                                     v.mirrorX, v.center);
        const ImVec2 p1 = WorldToMap(pts[i].x - v.camX, pts[i].z - v.camZ, v.c, v.s, v.mpp,
                                     v.mirrorX, v.center);
        float t0 = 0.0f, t1 = 1.0f;
        if (!ClipSegmentToMap(p0, p1, v.center, v.half - 4.0f, v.useCircle, t0, t1)) continue;
        const ImVec2 c0(p0.x + (p1.x - p0.x) * t0, p0.y + (p1.y - p0.y) * t0);
        const ImVec2 c1(p0.x + (p1.x - p0.x) * t1, p0.y + (p1.y - p0.y) * t1);

        const BreadcrumbHazard hz = pts[i].hazard;
        const float alphaF = 0.30f + 0.60f * age;
        ImU32 segCol = ScaleAlpha(theme.breadcrumbClean, alphaF);
        float segW = 1.7f;
        float casingScale = (120.0f / 255.0f) * alphaF;
        if (hz == BreadcrumbHazard::SteepTilt) {
            segCol = ScaleAlpha(theme.breadcrumbTilt, std::min(1.0f, alphaF + 0.14f));
            segW = 2.4f;
            casingScale = (175.0f / 255.0f) * alphaF;
        } else if (hz == BreadcrumbHazard::SlowMud) {
            segCol = ScaleAlpha(theme.breadcrumbMud, std::min(1.0f, alphaF + 0.10f));
            segW = 2.1f;
            casingScale = (165.0f / 255.0f) * alphaF;
        }
        dl->AddLine(c0, c1, ScaleAlpha(theme.breadcrumbCasing, casingScale), segW + 1.5f);
        dl->AddLine(c0, c1, segCol, segW);
        if (hz != BreadcrumbHazard::Clean && VisibleInMap(p1, v.center, v.half, v.useCircle, -5.0f)) {
            dl->AddCircleFilled(p1, hz == BreadcrumbHazard::SteepTilt ? 2.6f : 2.1f, segCol, 8);
        }
    }
}

void DrawStraightRouteLeg(ImDrawList* dl, const MinimapView& v, ImVec2 a, ImVec2 b, ImU32 col,
                          float thickness, bool dashed, bool withChevrons) {
    if (dashed) {
        DrawDashedClippedLine(dl, a, b, v.center, v.half - 4.0f, v.useCircle, col, thickness, 7.0f,
                              5.0f);
        return;
    }
    float t0 = 0.0f, t1 = 1.0f;
    if (!ClipSegmentToMap(a, b, v.center, v.half - 4.0f, v.useCircle, t0, t1)) return;
    const ImVec2 startP(a.x + (b.x - a.x) * t0, a.y + (b.y - a.y) * t0);
    const ImVec2 endP(a.x + (b.x - a.x) * t1, a.y + (b.y - a.y) * t1);
    dl->AddLine(startP, endP, ScaleAlpha(col, 0.30f), thickness + 3.0f);
    dl->AddLine(startP, endP, col, thickness);

    if (withChevrons) {
        const float segLen = std::hypot(endP.x - startP.x, endP.y - startP.y);
        if (segLen >= 28.0f) {
            const float ux = (endP.x - startP.x) / segLen;
            const float uy = (endP.y - startP.y) / segLen;
            const float px = -uy;
            const float py = ux;
            const int steps = segLen >= 72.0f ? 2 : 1;
            for (int si = 1; si <= steps; ++si) {
                const float t = static_cast<float>(si) / static_cast<float>(steps + 1);
                const ImVec2 tip(startP.x + (endP.x - startP.x) * t,
                                 startP.y + (endP.y - startP.y) * t);
                const ImVec2 lWing(tip.x - ux * 6.0f + px * 4.2f, tip.y - uy * 6.0f + py * 4.2f);
                const ImVec2 rWing(tip.x - ux * 6.0f - px * 4.2f, tip.y - uy * 6.0f - py * 4.2f);
                dl->AddLine(lWing, tip, col, 1.8f);
                dl->AddLine(rWing, tip, col, 1.8f);
            }
        }
    }
}

void DrawMinimapRoutes(ImDrawList* dl, const MinimapView& v, const GameState& gs,
                       const LevelInfo& level, const MapLogistics& logi, HudRuntimeState& state,
                       const UiThemeColors& theme, const RouteSurfaceProfile* activeSurfProf) {
    if (v.hasRouteGuide) {
        if (logi.route.isOffRoute) {
            const ImVec2 backP = WorldToMap(logi.route.backToRouteX - v.camX,
                                            logi.route.backToRouteZ - v.camZ, v.c, v.s, v.mpp,
                                            v.mirrorX, v.center);
            DrawStraightRouteLeg(dl, v, v.playerScreenPos, backP, theme.warn, 2.2f, true, false);
        }
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        ImVec2 prevP = v.playerScreenPos;
        for (size_t i = firstIdx; i < logi.route.stops.size(); ++i) {
            const RouteStop& st = logi.route.stops[i];
            const ImVec2 curP =
                WorldToMap(st.x - v.camX, st.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            const bool isLeg0 = (i == firstIdx);
            const ImU32 legCol =
                isLeg0 ? (logi.route.autoSuggested ? theme.cyan : StopKindColor(st, theme))
                       : ScaleAlpha(theme.cyan, 0.80f);
            if (st.legPoints.size() >= 2) {
                const RoadNavGrid* surfaceGrid =
                    (isLeg0 && level.roadGrid && level.roadGrid->loaded()) ? level.roadGrid.get()
                                                                           : nullptr;
                const std::vector<Vec2>* drawPts = &st.legPoints;
                if (isLeg0 && !v.isFullMap && gs.valid && !logi.route.isOffRoute) {
                    TrimPolylineFromPlayerInto(st.legPoints, gs.position.x, gs.position.z,
                                               state.scratch.trimmedLeg, 85.0f);
                    if (state.scratch.trimmedLeg.size() >= 2) {
                        drawPts = &state.scratch.trimmedLeg;
                    }
                }
                DrawClippedRoadPolyline(dl, *drawPts, v.camX, v.camZ, v.c, v.s, v.mpp, v.mirrorX,
                                        v.center, v.half - 4.0f, v.useCircle, legCol,
                                        isLeg0 ? 2.6f : 1.9f, !isLeg0 && !v.isFullMap,
                                        isLeg0 || v.isFullMap, state.scratch, theme, surfaceGrid,
                                        logi.activeBlockerMask, logi.builtBlockerMask,
                                        isLeg0 ? v.activeLegRevealFrac : 1.0f);
                // Estimated mud dot: legacy v1 grids only. On v2 grids the real terrain
                // layers drive the precise hazard markers above, so the estimate would
                // duplicate/contradict them.
                const bool realTerrainLayers =
                    isLeg0 && level.roadGrid && level.roadGrid->loaded() &&
                    level.roadGrid->HasTerrainLayers();
                if (isLeg0 && !realTerrainLayers && activeSurfProf && activeSurfProf->hasNearestMud &&
                    activeSurfProf->nearestMudAheadMeters > 16.0f &&
                    activeSurfProf->mudMeters >= 35.0f) {
                    const ImVec2 mp = WorldToMap(activeSurfProf->nearestMudX - v.camX,
                                                 activeSurfProf->nearestMudZ - v.camZ, v.c, v.s,
                                                 v.mpp, v.mirrorX, v.center);
                    if (VisibleInMap(mp, v.center, v.half, v.useCircle, -6.0f)) {
                        dl->AddCircleFilled(mp, 5.2f, theme.mudDotBg, 14);
                        dl->AddCircle(mp, 4.4f, theme.mudDotOuter, 14, 1.6f);
                        dl->AddCircleFilled(mp, 2.0f, theme.mudDotInner, 10);
                    }
                }
            } else {
                DrawStraightRouteLeg(dl, v, prevP, curP, legCol, isLeg0 ? 2.3f : 1.7f, !isLeg0,
                                     isLeg0);
            }
            prevP = curP;
        }
    } else if (logi.tracked.hasTargetZone) {
        if (const Zone* tz = level.FindZone(logi.tracked.targetZoneId)) {
            const ImVec2 p =
                WorldToMap(tz->x - v.camX, tz->z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if (logi.tracked.targetDist < v.effZoomMeters * 1.8f) {
                DrawStraightRouteLeg(dl, v, v.playerScreenPos, p, theme.trackedFallbackLeg, 1.9f,
                                     false, true);
            }
        }
    }
}

void DrawCratePin(ImDrawList* dl, const ImVec2& cp, float r, ImU32 pinCol, bool isDropped,
                  const UiThemeColors& theme) {
    if (isDropped) {
        const float pulse =
            0.5f + 0.5f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 1.4));
        dl->AddCircleFilled(cp, r + 3.4f + pulse * 2.2f, ScaleAlpha(pinCol, 0.24f + 0.18f * pulse),
                            18);
        dl->AddCircle(cp, r + 3.6f + pulse * 2.6f, ScaleAlpha(pinCol, 0.55f * pulse), 18, 1.2f);
    }
    const ImVec2 sq0(cp.x - r * 0.78f, cp.y - r * 0.78f);
    const ImVec2 sq1(cp.x + r * 0.78f, cp.y + r * 0.78f);
    dl->AddRectFilled(ImVec2(sq0.x - 1.2f, sq0.y - 1.2f), ImVec2(sq1.x + 1.2f, sq1.y + 1.2f),
                      theme.bgCrateBorder, 2.0f);
    dl->AddRectFilled(sq0, sq1, ScaleAlpha(pinCol, isDropped ? 0.94f : 0.85f), 1.5f);
    dl->AddLine(ImVec2(sq0.x + 1.5f, cp.y), ImVec2(sq1.x - 1.5f, cp.y), theme.bgCrateSeam, 1.1f);
    dl->AddLine(ImVec2(cp.x, sq0.y + 1.5f), ImVec2(cp.x, sq1.y - 1.5f), theme.bgCrateSeam, 1.1f);
}

void DrawMinimapZonesAndMarkers(ImDrawList* dl, const MinimapView& v, const GameState& gs,
                                const SaveState& save, const Config& cfg, const LevelInfo& level,
                                const StringTable& strings, const MapLogistics& logi,
                                ImFont* fSmall, float szSmall, HudRuntimeState& state,
                                const UiContext& ctx, const DroppedCargoAlert* droppedCargo,
                                LabelBuffer& labels) {
    const UiThemeColors& theme = ctx.theme;
    const auto& wpMap = save.DiscoveredWatchpoints();
    const auto& upgMap = save.CollectedUpgrades();
    const auto wpIt = wpMap.find(level.id);
    const auto upgIt = upgMap.find(level.id);
    const bool focusJob = cfg.focusTrackedJob && logi.tracked.hasTracked && logi.tracked.onCurrentMap;

    // Collect visible zones into zero-churn scratch buffer
    auto& visZones = state.scratch.visibleZones;
    visZones.clear();
    for (size_t zi = 0; zi < level.zones.size(); ++zi) {
        const Zone& z = level.zones[zi];
        if (cfg.hideCompletedMarkers) {
            const bool isWp =
                z.typeMask ? ((z.typeMask & kZoneBitWatchpoint) != 0) : HasType(z, "watchpoint");
            if (isWp && wpIt != wpMap.end() && wpIt->second.count(z.name)) continue;
            const bool isUpg =
                z.typeMask ? ((z.typeMask & kZoneBitUpgrade) != 0) : HasType(z, "upgrade");
            if (isUpg && upgIt != upgMap.end() && upgIt->second.count(z.name)) continue;
        }

        const ClassifiedZoneIcon cls = ClassifyZoneIcon(z, cfg);
        const bool giver =
            (!z.task.empty() && cfg.showTaskGiver && !save.HasFinishedQuest(z.task)) ||
            (!z.contract.empty() && cfg.showContractGiver && !save.HasFinishedQuest(z.contract));
        if (!cls.visible && !giver) continue;

        const bool isMajor =
            cls.visible && (cls.category == MinimapIconCategory::Service ||
                            cls.category == MinimapIconCategory::Logistics);
        const bool isTrackedZone =
            std::find(logi.tracked.stageZoneIds.begin(), logi.tracked.stageZoneIds.end(), z.name) !=
            logi.tracked.stageZoneIds.end();
        if (v.isFullMap && !isMajor && !isTrackedZone) continue;

        const float dx = z.x - v.camX;
        const float dz = z.z - v.camZ;
        const float distFromCam = std::sqrt(dx * dx + dz * dz);
        if (!v.isFullMap && distFromCam > v.effZoomMeters * 1.06f) continue;
        const ImVec2 p = WorldToMap(dx, dz, v.c, v.s, v.mpp, v.mirrorX, v.center);
        if (!VisibleInMap(p, v.center, v.half, v.useCircle, -4.0f)) continue;

        float alpha = MinimapRimEdgeAlpha(distFromCam, v.effZoomMeters, v.isFullMap);
        if (!isMajor && !isTrackedZone) {
            if (v.isRegional) alpha *= 0.42f;
            else if (focusJob) alpha *= 0.50f;
            else alpha *= 0.72f;
        }

        HudZoneDrawScratch item;
        item.zoneIdx = zi;
        item.px = p.x;
        item.py = p.y;
        item.distFromCam = distFromCam;
        item.alpha = alpha;
        item.category = cls.visible ? cls.category : MinimapIconCategory::Ambient;
        item.glyph = cls.visible ? cls.glyph : MinimapZoneGlyph::None;
        item.shortTag = cls.shortTag;
        item.hasGiver = giver;
        item.giverIsContract = !z.contract.empty();
        item.isTrackedZone = isTrackedZone;
        visZones.push_back(item);
    }

    auto isActiveRouteStopZone = [&](const std::string& zoneId) -> bool {
        if (!v.hasRouteGuide || zoneId.empty()) return false;
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        for (size_t i = firstIdx; i < logi.route.stops.size(); ++i) {
            if (logi.route.stops[i].zoneId == zoneId) return true;
        }
        return false;
    };

    // Layers 0 -> 1 -> 2 in strict bottom-to-top category order (zoom-stable sizes)
    struct PassByCand {
        float dist;
        ImVec2 pos;
        std::string text;
        ImU32 col;
        int prio;
    };
    PassByCand passByCands[2];
    int passByCount = 0;

    for (MinimapIconCategory passCat : {MinimapIconCategory::Ambient,
                                        MinimapIconCategory::Logistics,
                                        MinimapIconCategory::Service}) {
        const float r = MinimapIconRadiusPx(passCat, v.zoomStep, cfg.markerScale);
        for (const HudZoneDrawScratch& item : visZones) {
            if (item.category != passCat) continue;
            const ImVec2 p(item.px, item.py);
            if (item.glyph != MinimapZoneGlyph::None) {
                DrawMinimapZoneIcon(dl, p, r, item.glyph, item.alpha, theme);
            }
            if (item.hasGiver && !v.isFullMap) {
                dl->AddCircle(p, r + 2.8f,
                              ScaleAlpha(item.giverIsContract ? theme.slateBlue : theme.cyan,
                                         item.alpha),
                              16, 1.35f);
            }
            if (cfg.showMinimapLabels && v.zoomStep == 0 &&
                (passCat == MinimapIconCategory::Service ||
                 passCat == MinimapIconCategory::Logistics) &&
                item.distFromCam <= 140.0f) {
                const Zone& z = level.zones[item.zoneIdx];
                if (!isActiveRouteStopZone(z.name)) {
                    const std::string zLbl = strings.ZoneName(z);
                    const std::string passLbl =
                        Shorten(FormatPassByLandmarkLabel(item.shortTag, zLbl), 18);
                    const int prio = (passCat == MinimapIconCategory::Service) ? 64 : 58;
                    PassByCand cand{item.distFromCam, p, passLbl,
                                    MinimapGlyphColor(item.glyph, theme), prio};
                    if (passByCount < 2) {
                        passByCands[passByCount++] = std::move(cand);
                        if (passByCount == 2 && passByCands[1].dist < passByCands[0].dist) {
                            std::swap(passByCands[0], passByCands[1]);
                        }
                    } else if (cand.dist < passByCands[1].dist) {
                        passByCands[1] = std::move(cand);
                        if (passByCands[1].dist < passByCands[0].dist) {
                            std::swap(passByCands[0], passByCands[1]);
                        }
                    }
                }
            }
        }
    }
    for (int pi = 0; pi < passByCount; ++pi) {
        labels.Push(passByCands[pi].pos, std::move(passByCands[pi].text), passByCands[pi].col,
                    passByCands[pi].prio);
    }

    // Layer 3: Mission & Tactical Intel
    const float rMission =
        MinimapIconRadiusPx(MinimapIconCategory::Mission, v.zoomStep, cfg.markerScale);

    // 3a. Road blockers & built-bridge deck crossings
    if (v.hasRouteGuide && level.roadGrid && level.roadGrid->loaded()) {
        const uint64_t activeBlockerMask = logi.activeBlockerMask;
        const auto& blockers = level.roadGrid->blockers();
        if (logi.route.hasRoadDetour) {
            std::set<std::string> labeledBlockers;
            for (size_t bi = 0; bi < blockers.size(); ++bi) {
                if (bi < 64 && (activeBlockerMask & (uint64_t(1) << bi)) == 0) continue;
                const RoadBlocker& rb = blockers[bi];
                const ImVec2 bp =
                    WorldToMap(rb.x - v.camX, rb.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
                if (!VisibleInMap(bp, v.center, v.half, v.useCircle, -5.0f)) continue;
                DrawShape(dl, bp, rMission * 0.92f, theme.warn, MarkerShape::Diamond, theme);
                dl->AddLine(ImVec2(bp.x - 4.0f, bp.y - 4.0f), ImVec2(bp.x + 4.0f, bp.y + 4.0f),
                            theme.danger, 2.0f);
                dl->AddLine(ImVec2(bp.x + 4.0f, bp.y - 4.0f), ImVec2(bp.x - 4.0f, bp.y + 4.0f),
                            theme.danger, 2.0f);
                if (cfg.showMinimapLabels && !rb.questId.empty() &&
                    labeledBlockers.insert(rb.questId).second) {
                    const Quest* bq = level.FindQuest(rb.questId);
                    const std::string bTitle =
                        strings.QuestName(rb.questId, bq ? bq->name : std::string{});
                    labels.Push(bp, "OUT: " + Shorten(bTitle, 14), theme.warn, 106);
                }
            }
        }
        if (logi.route.crossedBuiltBridge) {
            const uint64_t builtMask = logi.builtBlockerMask;
            for (size_t bi = 0; bi < blockers.size() && bi < 64; ++bi) {
                if ((builtMask & (uint64_t(1) << bi)) == 0) continue;
                const RoadBlocker& rb = blockers[bi];
                const ImVec2 bp =
                    WorldToMap(rb.x - v.camX, rb.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
                if (!VisibleInMap(bp, v.center, v.half, v.useCircle, -5.0f)) continue;
                DrawShape(dl, bp, rMission * 0.72f, theme.builtBridge, MarkerShape::Diamond, theme);
            }
        }
    }

    // 3b. Open mission pins
    if (cfg.showQuestZones) {
        int drawn = 0;
        for (const OpenPin& pin : logi.pins) {
            if (v.isFullMap && pin.status != QuestStatus::Active && !pin.sharesTrackedCargo &&
                !pin.onRoute) {
                continue;
            }
            const ImVec2 p =
                WorldToMap(pin.x - v.camX, pin.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if (!VisibleInMap(p, v.center, v.half, v.useCircle, -4.0f)) {
                if (pin.sharesTrackedCargo && pin.dist < v.effZoomMeters * 3.0f) {
                    DrawEdgeChevron(dl, v.center, p, v.half, v.useCircle, theme.emerald, theme);
                } else if (pin.onRoute && pin.dist < v.effZoomMeters * 2.5f) {
                    DrawEdgeChevron(dl, v.center, p, v.half, v.useCircle, theme.cyan, theme);
                }
                continue;
            }
            const ImU32 ringCol = pin.sharesTrackedCargo
                                      ? theme.emerald
                                      : (pin.status == QuestStatus::Active
                                             ? theme.amber
                                             : (pin.status == QuestStatus::Contract
                                                    ? theme.cyan
                                                    : theme.textSecondary));
            const float rad =
                pin.sharesTrackedCargo ? rMission
                                       : (pin.status == QuestStatus::Active ? rMission * 0.90f
                                                                            : rMission * 0.76f);
            dl->AddCircleFilled(p, rad, theme.bgPinFill, 16);
            dl->AddCircle(p, rad, ringCol, 16,
                          (pin.sharesTrackedCargo || pin.status == QuestStatus::Active) ? 2.0f
                                                                                        : 1.5f);
            if (pin.sharesTrackedCargo) {
                dl->AddCircle(p, rad + 2.5f, ScaleAlpha(theme.emerald, 0.55f), 16, 1.1f);
            }

            if (cfg.showMinimapLabels && !v.isFullMap &&
                (pin.sharesTrackedCargo || pin.onRoute || pin.status == QuestStatus::Active)) {
                std::string lbl;
                if (!pin.cargos.empty()) {
                    lbl = Shorten(pin.cargos[0].cargoName, 16) + " x" +
                          std::to_string(pin.cargos[0].remaining);
                } else {
                    lbl = Shorten(pin.questTitle, 16);
                }
                labels.Push(p, std::move(lbl), ringCol,
                            pin.sharesTrackedCargo ? 85 : (pin.onRoute ? 70 : 50));
            }
            if (++drawn > 36) break;
        }
    }

    if (logi.hasSameCargoSource) {
        const ImVec2 sp = WorldToMap(logi.sameCargoSourceX - v.camX, logi.sameCargoSourceZ - v.camZ,
                                     v.c, v.s, v.mpp, v.mirrorX, v.center);
        if (!VisibleInMap(sp, v.center, v.half, v.useCircle, -4.0f)) {
            DrawEdgeChevron(dl, v.center, sp, v.half, v.useCircle, theme.emerald, theme);
        } else if (cfg.showMinimapLabels) {
            labels.Push(sp, "Load " + Shorten(logi.sameCargoSourceLabel, 13), theme.emerald, 78);
        }
    }

    // 3c. Quick-win trip legs & ranked dropoff badges
    if (cfg.showQuestZones && !logi.quickWins.empty()) {
        const size_t shownLegs = std::min<size_t>(logi.quickWins.size(), v.isFullMap ? 2 : 3);
        const float dimAlpha = logi.route.hasBundled ? 0.36f : 0.72f;
        for (size_t qi = 0; qi < shownLegs; ++qi) {
            const TripSuggestion& qw = logi.quickWins[qi];
            if (qw.selected && v.hasRouteGuide) continue;
            const ImU32 qcol = TripBadgeColor(qw.badge, theme);
            const ImVec2 dp = WorldToMap(qw.dropoffX - v.camX, qw.dropoffZ - v.camZ, v.c, v.s,
                                         v.mpp, v.mirrorX, v.center);
            bool ppVisible = false;
            ImVec2 pp{};
            if (qw.hasPickup) {
                pp = WorldToMap(qw.pickupX - v.camX, qw.pickupZ - v.camZ, v.c, v.s, v.mpp,
                                v.mirrorX, v.center);
                if (qw.haulRoadPoints.size() >= 2) {
                    DrawClippedRoadPolyline(dl, qw.haulRoadPoints, v.camX, v.camZ, v.c, v.s, v.mpp,
                                            v.mirrorX, v.center, v.half - 4.0f, v.useCircle,
                                            ScaleAlpha(qcol, dimAlpha), 1.6f, true, false,
                                            state.scratch, theme);
                } else {
                    DrawDashedClippedLine(dl, pp, dp, v.center, v.half - 4.0f, v.useCircle,
                                          ScaleAlpha(qcol, dimAlpha), 1.6f, 6.0f, 5.0f);
                }
                ppVisible = VisibleInMap(pp, v.center, v.half, v.useCircle, -5.0f);
                if (ppVisible) {
                    DrawShape(dl, pp, rMission * 0.72f,
                              ScaleAlpha(qcol, logi.route.hasBundled ? 0.55f : 1.0f),
                              MarkerShape::Diamond, theme);
                }
            }

            if (!VisibleInMap(dp, v.center, v.half, v.useCircle, -5.0f)) {
                if (!logi.route.hasBundled) {
                    DrawEdgeChevron(dl, v.center, dp, v.half, v.useCircle, qcol, theme);
                }
                if (cfg.showMinimapLabels && !logi.route.hasBundled && qi == 0 && ppVisible) {
                    const char* verb = qw.isVehicleRecovery ? " Tow " : " Grab ";
                    const std::string& pName =
                        qw.cargoName.empty() ? qw.pickupZoneName : qw.cargoName;
                    labels.Push(pp, "#" + std::to_string(qw.rank) + verb + Shorten(pName, 11),
                                qcol, 92);
                }
            } else {
                char rbuf[8];
                std::snprintf(rbuf, sizeof(rbuf), "#%d", qw.rank);
                const float rsz = std::max(12.5f * v.uiScale, szSmall - 4.0f * v.uiScale);
                const ImVec2 ts = fSmall->CalcTextSizeA(rsz, 40.0f, 0.0f, rbuf);
                const float hw = std::max(9.0f, ts.x * 0.5f + 4.0f);
                const float hh = std::max(8.5f, ts.y * 0.5f + 2.0f);
                const ImVec2 rmin(dp.x - hw, dp.y - hh);
                const ImVec2 rmax(dp.x + hw, dp.y + hh);
                const ImU32 badgeCol = ScaleAlpha(qcol, logi.route.hasBundled ? 0.55f : 1.0f);
                dl->AddRectFilled(rmin, rmax, theme.bgQuickWinBadge, 2.5f);
                dl->AddRect(rmin, rmax, badgeCol, 2.5f, 0, 1.4f);
                dl->AddText(fSmall, rsz, ImVec2(dp.x - ts.x * 0.5f, dp.y - ts.y * 0.5f), badgeCol,
                            rbuf);

                if (cfg.showMinimapLabels && !logi.route.hasBundled && qi < 2) {
                    const std::string& dLbl =
                        (qw.hasPickup && !qw.cargoName.empty()) ? qw.cargoName : qw.questTitle;
                    labels.Push(dp, "#" + std::to_string(qw.rank) + " " + Shorten(dLbl, 14), qcol,
                                qi == 0 ? 92 : 84);
                }
            }
        }
    }

    // 3d. Loose world mission crates (capped at 12 pins)
    if (save.worldCargoPositionsValid && !save.worldCargoPositions.empty()) {
        std::set<std::string> wantedCargos;
        if (logi.tracked.hasTracked) {
            for (const TrackedCargoRow& row : logi.tracked.cargoRows) {
                if (row.kind == TrackedRowKind::Cargo && !row.completed && !row.cargoId.empty()) {
                    wantedCargos.insert(row.cargoId);
                }
            }
        }
        if (v.hasRouteGuide) {
            for (const RouteStop& st : logi.route.stops) {
                if (st.completed) continue;
                for (const RouteStopItem& it : st.items) {
                    if (!it.cargoId.empty()) wantedCargos.insert(it.cargoId);
                }
            }
        }

        if (!wantedCargos.empty()) {
            struct CrateCandidate {
                std::string cargoId;
                float wx = 0.0f;
                float wz = 0.0f;
                float dist = 0.0f;
            };
            std::vector<CrateCandidate> cands;
            for (const std::string& cid : wantedCargos) {
                const auto wIt = save.worldCargoPositions.find(cid);
                if (wIt == save.worldCargoPositions.end()) continue;
                for (const Vec3& wp : wIt->second) {
                    if (droppedCargo && droppedCargo->active && droppedCargo->cargoId == cid &&
                        std::hypot(wp.x - droppedCargo->worldX, wp.z - droppedCargo->worldZ) <
                            8.0f) {
                        continue;
                    }
                    const float d = std::hypot(wp.x - gs.position.x, wp.z - gs.position.z);
                    cands.push_back(CrateCandidate{cid, wp.x, wp.z, d});
                }
            }
            std::sort(cands.begin(), cands.end(),
                      [](const CrateCandidate& a, const CrateCandidate& b) {
                          return a.dist < b.dist;
                      });
            const size_t cap = std::min<size_t>(cands.size(), 12);
            const bool hasDropped = (droppedCargo && droppedCargo->active);
            bool labeledOne = false;
            for (size_t ci = 0; ci < cap; ++ci) {
                const CrateCandidate& cc = cands[ci];
                const ImVec2 cp = WorldToMap(cc.wx - v.camX, cc.wz - v.camZ, v.c, v.s, v.mpp,
                                             v.mirrorX, v.center);
                if (!VisibleInMap(cp, v.center, v.half, v.useCircle, -4.0f)) continue;
                DrawCratePin(dl, cp, rMission * 0.72f, theme.amber, false, theme);
                if (cfg.showMinimapLabels && !hasDropped && !labeledOne && cc.dist <= 180.0f) {
                    labels.Push(cp, Shorten(strings.CargoName(cc.cargoId), 14), theme.amber, 88);
                    labeledOne = true;
                }
            }
        }
    }

    // 3e. Player custom waypoints
    if (cfg.showWaypoints) {
        for (const Waypoint& wp : save.waypoints) {
            if (wp.map != level.id) continue;
            const float wx = wp.x * cfg.waypointScale;
            const float wz = wp.z * cfg.waypointScale;
            const float dx = wx - v.camX;
            const float dz = wz - v.camZ;
            const float dist = std::sqrt(dx * dx + dz * dz);
            const ImU32 col = wp.type == 0 ? theme.waypointDefault : theme.amber;
            const ImVec2 p = WorldToMap(dx, dz, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if ((!v.isFullMap && dist > v.effZoomMeters * 1.15f) ||
                !VisibleInMap(p, v.center, v.half, v.useCircle, -4.0f)) {
                DrawEdgeChevron(dl, v.center, p, v.half, v.useCircle, col, theme);
                continue;
            }
            DrawShape(dl, p, rMission * 0.82f, col, MarkerShape::Flag, theme);
        }
    }

    // Layer 4 (Top Priority): Active Navigation & Urgent Alerts
    const float rActive =
        MinimapIconRadiusPx(MinimapIconCategory::ActiveNav, v.zoomStep, cfg.markerScale);

    // 4a. Low-fuel urgent beacon
    const bool tankLow = gs.fuelValid && gs.fuelMax > 1.0f && (gs.fuelCur / gs.fuelMax) < 0.25f;
    if (logi.hasNearestFuel && (logi.route.lowFuelForRoute || tankLow)) {
        const ImVec2 fp = WorldToMap(logi.nearestFuelX - v.camX, logi.nearestFuelZ - v.camZ, v.c,
                                     v.s, v.mpp, v.mirrorX, v.center);
        if (!VisibleInMap(fp, v.center, v.half, v.useCircle, -4.0f)) {
            DrawEdgeChevron(dl, v.center, fp, v.half, v.useCircle, theme.fuelYellow, theme);
        } else {
            const float pulse =
                0.5f + 0.5f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 1.1));
            const float fRad = rActive * 0.82f;
            dl->AddCircleFilled(fp, fRad + 2.5f + pulse * 1.6f,
                                ScaleAlpha(theme.fuelYellow, 0.22f + 0.14f * pulse), 18);
            DrawMinimapZoneIcon(dl, fp, fRad, MinimapZoneGlyph::Fuel, 1.0f, theme);
            if (cfg.showMinimapLabels) {
                const std::string tag = logi.nearestFuelIsTrailer ? "Fuel Trl " : "Fuel ";
                labels.Push(fp, tag + FormatDistCompact(logi.nearestFuelDist, v.metric),
                            theme.fuelYellow, 105);
            }
        }
    }

    // 4b. Active Route numbered stops (reverse-order so Stop #1 sits on top)
    if (v.hasRouteGuide) {
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        for (size_t rev = logi.route.stops.size(); rev > firstIdx; --rev) {
            const size_t i = rev - 1;
            const RouteStop& st = logi.route.stops[i];
            const bool isNext = (i == firstIdx);
            const ImU32 col =
                (isNext && logi.route.autoSuggested) ? theme.cyan : StopKindColor(st, theme);
            const ImVec2 p =
                WorldToMap(st.x - v.camX, st.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if (!VisibleInMap(p, v.center, v.half, v.useCircle, -4.0f)) {
                if (isNext || i <= firstIdx + 2) {
                    DrawEdgeChevron(dl, v.center, p, v.half, v.useCircle, col, theme);
                }
                continue;
            }
            const float rad = isNext ? rActive : (rActive * 0.82f);
            if (isNext) {
                const float breath =
                    0.5f + 0.5f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 0.85));
                dl->AddCircleFilled(p, rad + 3.2f + breath * 1.8f,
                                    ScaleAlpha(col, 0.22f + 0.14f * breath), 20);
                dl->AddCircle(p, rad + 3.2f + breath * 2.2f, ScaleAlpha(col, 0.42f * breath), 20,
                              1.1f);
                if (state.minimap.routeRevealSec > 0.34f && state.minimap.routeRevealSec < 0.96f) {
                    DrawStopLockRipple(dl, p, rad, (state.minimap.routeRevealSec - 0.34f) / 0.62f,
                                       col, ctx.layout.DisplaySize());
                }
            }
            dl->AddCircleFilled(p, rad, theme.bgBadgeDark, 20);
            dl->AddCircle(p, rad, col, 20, isNext ? 2.3f : 1.7f);
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%d", st.stepNumber);
            const float nsz = isNext ? szSmall : std::max(13.0f * v.uiScale, szSmall - 3.0f * v.uiScale);
            const ImVec2 ts = fSmall->CalcTextSizeA(nsz, 40.0f, 0.0f, numBuf);
            dl->AddText(fSmall, nsz, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), col, numBuf);

            if (cfg.showMinimapLabels && (isNext || i == firstIdx + 1 || v.isFullMap)) {
                const char* verb = st.isGateway
                                       ? "GATEWAY "
                                       : (st.isPreloadedTrailer
                                              ? "TRAILER "
                                              : (st.isCraft
                                                     ? "CRAFT "
                                                     : (st.kind == RouteStopKind::Pickup
                                                            ? "PICKUP "
                                                            : (st.kind == RouteStopKind::Dropoff
                                                                   ? "DROP "
                                                                   : (st.kind == RouteStopKind::Accept
                                                                          ? "ACCEPT "
                                                                          : "VISIT ")))));
                labels.Push(p, std::to_string(st.stepNumber) + ". " + verb + Shorten(st.zoneName, 14),
                            col, isNext ? 112 : 98);
            }
        }
    } else if (cfg.showQuestZones && logi.tracked.hasTracked && logi.tracked.onCurrentMap) {
        int number = 1;
        for (const std::string& name : logi.tracked.stageZoneIds) {
            const Zone* z = level.FindZone(name);
            if (!z) continue;
            const ImVec2 p =
                WorldToMap(z->x - v.camX, z->z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if (!VisibleInMap(p, v.center, v.half, v.useCircle, -4.0f)) {
                DrawEdgeChevron(dl, v.center, p, v.half, v.useCircle, theme.amber, theme);
                ++number;
                continue;
            }
            dl->AddCircleFilled(p, rActive + 1.4f, ScaleAlpha(theme.amber, 0.25f), 20);
            dl->AddCircleFilled(p, rActive * 0.86f, theme.bgBadgeTracked, 20);
            dl->AddCircle(p, rActive * 0.92f, theme.amber, 20, 2.0f);
            char numBuf[16];
            std::snprintf(numBuf, sizeof(numBuf), "%d", number++);
            const ImVec2 ts = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, numBuf);
            dl->AddText(fSmall, szSmall, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), theme.amber,
                        numBuf);
            if (cfg.showMinimapLabels) {
                labels.Push(p, Shorten(strings.ZoneName(*z), 16), theme.amber, 100);
            }
        }
    }

    // 4c. Active Dropped / Spilled Cargo emergency beacon
    if (droppedCargo && droppedCargo->active) {
        const ImVec2 dp = WorldToMap(droppedCargo->worldX - v.camX, droppedCargo->worldZ - v.camZ,
                                     v.c, v.s, v.mpp, v.mirrorX, v.center);
        if (!VisibleInMap(dp, v.center, v.half, v.useCircle, -4.0f)) {
            DrawEdgeChevron(dl, v.center, dp, v.half, v.useCircle, theme.danger, theme);
        } else {
            DrawCratePin(dl, dp, rActive * 0.72f, theme.danger, true, theme);
            if (cfg.showMinimapLabels) {
                labels.Push(dp, "LOST: " + Shorten(droppedCargo->cargoName, 14), theme.danger, 118);
            }
        }
    }
}

struct NorthChromeInfo {
    ImVec2 dir{};
    float nlen = 0.0f;
    bool hasBadge = false;
    ImVec2 pos{};
    float rad = 9.0f;
    float fontSz = 14.0f;
};

NorthChromeInfo DrawMinimapLabelsAndInteriorChrome(ImDrawList* dl, const MinimapView& v,
                                                   const GameState& gs, const Config& cfg,
                                                   ImFont* fSmall, float szSmall,
                                                   ImTextureID atlasTex, HudRuntimeState& state,
                                                   const UiThemeColors& theme,
                                                   LabelBuffer& labels) {
    NorthChromeInfo north;
    north.dir = ImVec2(v.mirrorX * v.s, v.c);
    north.nlen = std::sqrt(north.dir.x * north.dir.x + north.dir.y * north.dir.y);
    north.fontSz = std::max(14.0f * v.uiScale, szSmall - 2.0f * v.uiScale);
    if (north.nlen > 1e-4f) {
        north.dir.x /= north.nlen;
        north.dir.y /= north.nlen;
        north.hasBadge = true;
        north.rad = std::max(9.0f * v.uiScale, north.fontSz * 0.58f);
        const float northInset =
            v.useCircle ? (north.dir.y > 0.55f ? 13.0f
                                               : (v.zoomStep > 0 && north.dir.y < -0.65f ? 11.0f : 7.0f))
                        : 7.0f;
        north.pos = v.useCircle
                        ? ImVec2(v.center.x + north.dir.x * (v.half - north.rad - northInset),
                                 v.center.y + north.dir.y * (v.half - north.rad - northInset))
                        : ImVec2(v.pmax.x - north.rad - 9.0f, v.pmin.y + north.rad + 9.0f);
    }

    bool hasScaleBar = false;
    float scaleBarPx = 0.0f;
    std::string scaleStr;
    const float scaleFontSz = std::max(14.0f * v.uiScale, szSmall - 2.0f * v.uiScale);
    ImVec2 scaleTextSz{};
    ImVec2 scaleMin{};
    ImVec2 scaleMax{};
    {
        float scaleMeters = 50.0f;
        if (v.effZoomMeters >= 850.0f) scaleMeters = 500.0f;
        else if (v.effZoomMeters >= 320.0f) scaleMeters = 200.0f;
        else if (v.effZoomMeters >= 150.0f) scaleMeters = 100.0f;
        scaleBarPx = scaleMeters / v.mpp;
        if (scaleBarPx >= 24.0f && scaleBarPx <= v.half * 0.75f) {
            hasScaleBar = true;
            scaleStr = FormatDist(scaleMeters, v.metric);
            if (v.zoomStep == 0 && state.minimap.adaptiveZoom.manualOverride) {
                scaleStr += " · MAN";
            }
            const float pillH = scaleFontSz + 7.5f;
            scaleTextSz = fSmall->CalcTextSizeA(scaleFontSz, 120.0f, 0.0f, scaleStr.c_str());
            const float bx = v.center.x - v.half + 12.0f;
            const float by = v.center.y + v.half - pillH - 8.0f;
            const float pillW = std::max(scaleBarPx, scaleTextSz.x) + 12.0f;
            const bool northAtBottom = v.useCircle && north.hasBadge && north.dir.y > 0.55f;
            scaleMin = v.useCircle ? ImVec2(v.center.x - pillW * 0.5f,
                                            northAtBottom ? (v.center.y + v.half - pillH - 44.0f)
                                                          : (v.center.y + v.half - pillH - 18.0f))
                                   : ImVec2(bx, by);
            scaleMax = ImVec2(scaleMin.x + pillW, scaleMin.y + pillH);
        }
    }

    // Collision-free micro-labels
    if (cfg.showMinimapLabels && labels.count > 0) {
        std::sort(labels.items, labels.items + labels.count,
                  [](const MicroLabel& a, const MicroLabel& b) { return a.priority > b.priority; });
        auto& placed = state.scratch.placedLabels;
        placed.clear();
        placed.push_back(LabelRect2D{v.playerScreenPos.x - 16.0f, v.playerScreenPos.y - 16.0f,
                                     v.playerScreenPos.x + 16.0f, v.playerScreenPos.y + 16.0f});
        if (north.hasBadge) {
            placed.push_back(LabelRect2D{north.pos.x - north.rad - 3.0f,
                                         north.pos.y - north.rad - 3.0f,
                                         north.pos.x + north.rad + 3.0f,
                                         north.pos.y + north.rad + 3.0f});
        }
        if (hasScaleBar) {
            placed.push_back(LabelRect2D{scaleMin.x - 4.0f, scaleMin.y - 4.0f, scaleMax.x + 4.0f,
                                         scaleMax.y + 4.0f});
        }
        for (const HudZoneDrawScratch& item : state.scratch.visibleZones) {
            if (item.category != MinimapIconCategory::Service &&
                item.category != MinimapIconCategory::Logistics) {
                continue;
            }
            const float pad = MinimapIconRadiusPx(item.category, v.zoomStep, cfg.markerScale) + 1.5f;
            placed.push_back(LabelRect2D{item.px - pad, item.py - pad, item.px + pad, item.py + pad});
        }
        const float lblSize = std::max(14.0f * v.uiScale, szSmall - 2.0f * v.uiScale);
        const int maxLabels = v.isFullMap ? 8 : (v.isRegional ? 6 : 5);
        int count = 0;
        for (size_t li = 0; li < labels.count && count < maxLabels; ++li) {
            const MicroLabel& lb = labels.items[li];
            const ImVec2 ts = fSmall->CalcTextSizeA(lblSize, 220.0f, 0.0f, lb.text.c_str());
            const float bw = ts.x + 17.0f;
            const float bh = ts.y + 4.0f;
            ImVec2 candPos(lb.anchor.x - bw * 0.5f, lb.anchor.y - 12.0f - bh);
            const float rimPad = v.useCircle ? 12.0f : 8.0f;
            const float rLim = std::max(16.0f, v.half - rimPad);
            if (v.useCircle) {
                const CircularLabelPlacement pl = PlaceCircularLabelRect(
                    lb.anchor.x, lb.anchor.y, bw, bh, v.center.x, v.center.y, rLim, placed);
                if (!pl.ok) continue;
                candPos = ImVec2(pl.x, pl.y);
            } else {
                candPos.x = std::clamp(candPos.x, v.pmin.x + rimPad, v.pmax.x - rimPad - bw);
                if (candPos.y < v.pmin.y + rimPad + (v.zoomStep > 0 ? 22.0f : 0.0f)) {
                    candPos.y = lb.anchor.y + 12.0f;
                }
                if (candPos.y < v.pmin.y + rimPad || candPos.y + bh > v.pmax.y - rimPad) continue;
                const LabelRect2D r{candPos.x - 2.0f, candPos.y - 2.0f, candPos.x + bw + 2.0f,
                                    candPos.y + bh + 2.0f};
                bool clash = false;
                for (const LabelRect2D& pr : placed) {
                    if (r.Overlaps(pr)) {
                        clash = true;
                        break;
                    }
                }
                if (clash) continue;
            }
            placed.push_back(LabelRect2D{candPos.x - 2.0f, candPos.y - 2.0f,
                                         candPos.x + bw + 2.0f, candPos.y + bh + 2.0f});
            const ImVec2 bmax(candPos.x + bw, candPos.y + bh);
            dl->AddRectFilled(candPos, bmax, theme.bgMicroLabel, 2.0f);
            dl->AddRect(candPos, bmax, theme.borderStrong, 2.0f, 0, 1.0f);
            dl->AddRectFilled(ImVec2(candPos.x, candPos.y + 1.0f),
                              ImVec2(candPos.x + 2.5f, bmax.y - 1.0f), lb.accent, 0.5f);
            dl->AddText(fSmall, lblSize, ImVec2(candPos.x + 8.0f, candPos.y + 2.0f),
                        theme.textPrimary, lb.text.c_str());
            ++count;
        }
    }

    // Player chevron
    const float fx = gs.forward.x;
    const float fz = gs.forward.z;
    ImVec2 dir(v.mirrorX * (v.c * fx + v.s * fz), -v.s * fx + v.c * fz);
    const float dlen = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (dlen > 1e-4f) {
        dir.x /= dlen;
        dir.y /= dlen;
    } else {
        dir = ImVec2(0.0f, -1.0f);
    }
    if (v.isFullMap && VisibleInMap(v.playerScreenPos, v.center, v.half, false, 0.0f)) {
        dl->AddCircleFilled(v.playerScreenPos, 13.5f, ScaleAlpha(theme.cyan, 0.24f), 20);
        dl->AddCircle(v.playerScreenPos, 13.5f, ScaleAlpha(theme.cyan, 0.72f), 20, 1.4f);
    }
    if (atlasTex) {
        DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                        ImVec2(v.playerScreenPos.x - 18.0f, v.playerScreenPos.y - 18.0f),
                        ImVec2(v.playerScreenPos.x + 18.0f, v.playerScreenPos.y + 18.0f),
                        ScaleAlpha(theme.cyan, v.isFullMap ? 0.45f : 0.25f));
        DrawAtlasSpriteRotated(dl, atlasTex, HudSprite::CompassArrow, v.playerScreenPos, 13.5f,
                               dir.x, dir.y, theme.playerAtlasTint);
    } else {
        const ImVec2 right(-dir.y, dir.x);
        const ImVec2 tip(v.playerScreenPos.x + dir.x * 11.5f, v.playerScreenPos.y + dir.y * 11.5f);
        const ImVec2 left(v.playerScreenPos.x - dir.x * 7.5f + right.x * 6.5f,
                          v.playerScreenPos.y - dir.y * 7.5f + right.y * 6.5f);
        const ImVec2 tail(v.playerScreenPos.x - dir.x * 4.0f, v.playerScreenPos.y - dir.y * 4.0f);
        const ImVec2 rightP(v.playerScreenPos.x - dir.x * 7.5f - right.x * 6.5f,
                            v.playerScreenPos.y - dir.y * 7.5f - right.y * 6.5f);
        const ImVec2 playerPoly[4] = {tip, left, tail, rightP};
        dl->AddPolyline(playerPoly, 4, theme.playerOutline, ImDrawFlags_Closed, 3.2f);
        dl->AddConvexPolyFilled(playerPoly, 4, theme.playerFill);
        dl->AddPolyline(playerPoly, 4, theme.playerStroke, ImDrawFlags_Closed, 1.1f);
    }

    if (v.zoomStep > 0 && !v.useCircle) {
        const char* zText = v.isFullMap ? "FULL MAP · 0" : "REGIONAL · 0";
        const float zSz = std::max(13.0f * v.uiScale, szSmall - 3.0f * v.uiScale);
        DrawBadge(dl, fSmall, zSz, ImVec2(v.pmin.x + 10.0f, v.pmin.y + 9.0f), zText,
                  theme.bgZoomBadge, theme.cyan, ScaleAlpha(theme.cyan, 0.55f));
    }

    if (north.hasBadge) {
        const ImVec2 ts = fSmall->CalcTextSizeA(north.fontSz, 40.0f, 0.0f, "N");
        dl->AddCircleFilled(north.pos, north.rad, theme.bgNorthBadge, 16);
        dl->AddCircle(north.pos, north.rad, theme.borderStrong, 16, 1.0f);
        dl->AddText(fSmall, north.fontSz,
                    ImVec2(north.pos.x - ts.x * 0.5f, north.pos.y - ts.y * 0.5f),
                    theme.textPrimary, "N");
    }

    if (hasScaleBar) {
        const float pillW = scaleMax.x - scaleMin.x;
        dl->AddRectFilled(scaleMin, scaleMax, theme.bgScaleBar, 4.0f);
        dl->AddRect(scaleMin, scaleMax, theme.borderStrong, 4.0f, 0, 1.0f);
        const float lx = scaleMin.x + (pillW - scaleBarPx) * 0.5f;
        const float ly = scaleMax.y - 3.0f;
        dl->AddLine(ImVec2(lx, ly), ImVec2(lx + scaleBarPx, ly), theme.textPrimary, 1.4f);
        dl->AddLine(ImVec2(lx, ly - 3.0f), ImVec2(lx, ly), theme.textPrimary, 1.2f);
        dl->AddLine(ImVec2(lx + scaleBarPx, ly - 3.0f), ImVec2(lx + scaleBarPx, ly),
                    theme.textPrimary, 1.2f);
        dl->AddText(fSmall, scaleFontSz,
                    ImVec2(scaleMin.x + (pillW - scaleTextSz.x) * 0.5f, scaleMin.y + 1.0f),
                    theme.textSecondary, scaleStr.c_str());
    }

    return north;
}

void DrawMinimapBezelAndGauges(ImDrawList* dl, MinimapView& v, const GameState& gs,
                               const Config& cfg, const LevelInfo& level,
                               const StringTable& strings, const MapLogistics& logi,
                               const UiFonts& fonts, ImFont* fSmall, float szSmall,
                               ImTextureID blurTex, ImTextureID atlasTex, HudRuntimeState& state,
                               const UiContext& ctx, const NorthChromeInfo& north) {
    const UiThemeColors& theme = ctx.theme;
    const UiLayoutMetrics& layout = ctx.layout;
    auto& mm = state.minimap;

    // Outer machined instrument bezel ring
    if (v.useCircle) {
        dl->AddCircle(v.center, v.half + 4.2f, theme.bezelRing, 80, 5.8f);
        dl->AddCircle(v.center, v.half + 1.2f, theme.bezelInner, 80, 1.2f);
        dl->AddCircle(v.center, v.half + 7.2f, theme.bezelOuter, 80, 1.1f);
        const float northBase = std::atan2(v.c, v.mirrorX * v.s);
        for (int i = 0; i < 24; ++i) {
            const float a = northBase + static_cast<float>(i) * (kTwoPi / 24.0f);
            const bool cardinal = (i % 6 == 0);
            const bool mid = (i % 3 == 0);
            const float r0 = v.half + (cardinal ? 1.5f : (mid ? 2.4f : 3.2f));
            const float r1 = v.half + (cardinal ? 7.4f : (mid ? 6.6f : 5.8f));
            const ImU32 tkCol = (i == 0) ? theme.amber
                                         : (cardinal ? theme.bezelTickMajor
                                                     : (mid ? theme.bezelTickMid
                                                            : theme.bezelTickMinor));
            dl->AddLine(ImVec2(v.center.x + std::cos(a) * r0, v.center.y + std::sin(a) * r0),
                        ImVec2(v.center.x + std::cos(a) * r1, v.center.y + std::sin(a) * r1), tkCol,
                        cardinal ? 1.8f : 1.0f);
        }
        if (north.nlen > 1e-4f) {
            const ImVec2 perp(-north.dir.y, north.dir.x);
            const ImVec2 tip(v.center.x + north.dir.x * (v.half + 2.0f),
                             v.center.y + north.dir.y * (v.half + 2.0f));
            const ImVec2 bL(v.center.x + north.dir.x * (v.half + 9.5f) - perp.x * 4.5f,
                            v.center.y + north.dir.y * (v.half + 9.5f) - perp.y * 4.5f);
            const ImVec2 bR(v.center.x + north.dir.x * (v.half + 9.5f) + perp.x * 4.5f,
                            v.center.y + north.dir.y * (v.half + 9.5f) + perp.y * 4.5f);
            dl->AddTriangleFilled(tip, bL, bR, theme.amber);
        }
        if (v.zoomStep > 0) {
            const char* zText = v.isFullMap ? "FULL MAP · 0" : "REGIONAL · 0";
            const float zSz = std::max(13.0f * v.uiScale, szSmall - 3.0f * v.uiScale);
            const ImVec2 zts = fSmall->CalcTextSizeA(zSz, 200.0f * v.uiScale, 0.0f, zText);
            const float zw = zts.x + 18.0f * v.uiScale;
            const float zh = zts.y + 5.0f * v.uiScale;
            const float zy = std::max(4.0f, v.pmin.y - zh * 0.5f - 2.0f);
            const ImVec2 zmin(
                std::clamp(v.center.x - zw * 0.5f, 8.0f, layout.displayW - zw - 8.0f), zy);
            const ImVec2 zmax(zmin.x + zw, zmin.y + zh);
            DrawChamferedPanel(
                dl, zmin, zmax,
                ChamferSpec{4.0f * v.uiScale, 4.0f * v.uiScale, 6.0f * v.uiScale, 6.0f * v.uiScale},
                PanelMaterial::Carbon, 1.0f, theme.cyan, false, 0, atlasTex, layout.DisplaySize(),
                false, true);
            dl->AddText(fSmall, zSz, ImVec2(zmin.x + 9.0f * v.uiScale, zmin.y + 2.5f * v.uiScale),
                        theme.cyan, zText);
            v.outRect.y0 = std::min(v.outRect.y0, zmin.y - 2.0f);
        }
    } else {
        dl->AddRect(v.pmin, v.pmax, v.isFullMap ? ScaleAlpha(theme.cyan, 0.58f) : theme.borderStrong,
                    10.0f, 0, 1.5f);
    }

    // Curved Bezel Rim Arcs (Left = Roll Inclinometer, Right = Fuel Range)
    if (v.useCircle && cfg.showInstruments) {
        const float arcR = v.half + 12.8f * v.uiScale;
        const float rSz = std::max(14.0f * v.uiScale, szSmall - 2.5f * v.uiScale);
        const double nowSec = ImGui::GetTime();
        const float pulse = 0.72f + 0.28f * static_cast<float>(std::sin(nowSec * kTwoPi * 2.5));

        const float targetRoll = std::clamp(gs.rollDeg, -35.0f, 35.0f);
        const float targetPitch = std::clamp(gs.pitchDeg, -35.0f, 35.0f);
        const float targetFuelFrac =
            (gs.fuelValid && gs.fuelMax > 1.0f) ? std::clamp(gs.fuelCur / gs.fuelMax, 0.0f, 1.0f)
                                                : 1.0f;
        if (!mm.bezelInit || mm.bezelLevel != level.id || v.dt <= 0.001f) {
            mm.bezelLevel = level.id;
            mm.rollSpring.Snap(targetRoll);
            mm.pitchSpring.Snap(targetPitch);
            mm.fuelSpring.Snap(targetFuelFrac);
            mm.smoothRoll = mm.rollSpring.value;
            mm.smoothPitch = mm.pitchSpring.value;
            mm.smoothFuelFrac = mm.fuelSpring.value;
            mm.bezelInit = true;
        } else {
            mm.smoothRoll = mm.rollSpring.Step(targetRoll, v.dt, 190.0f, 22.0f);
            mm.smoothPitch = mm.pitchSpring.Step(targetPitch, v.dt, 190.0f, 22.0f);
            mm.smoothFuelFrac = mm.fuelSpring.Step(targetFuelFrac, v.dt, 120.0f, 22.0f, 0.002f, 0.01f);
        }

        const TiltStability tilt =
            EvaluateTiltStability(gs.rollDeg, gs.rollRateDegPerSec, gs.pitchDeg);
        const bool tiltDanger = tilt.danger;
        const bool tiltWarn = tilt.warn;
        const ImU32 tiltCol =
            tiltDanger ? ScaleAlpha(theme.danger, pulse)
                       : (tiltWarn ? theme.amber : theme.tiltNeutral);
        const float trackA0 = kPi - 0.56f;
        const float trackA1 = kPi + 0.56f;
        DrawArcStroke(dl, v.center, arcR, trackA0, trackA1, theme.arcTrack, 3.2f * v.uiScale, 20);
        for (float tDeg : {-25.0f, -15.0f, 0.0f, 15.0f, 25.0f}) {
            const float ta = kPi + (tDeg / 35.0f) * 0.54f;
            const float rIn = arcR - 3.0f * v.uiScale;
            const float rOut = arcR + 3.0f * v.uiScale;
            dl->AddLine(ImVec2(v.center.x + std::cos(ta) * rIn, v.center.y + std::sin(ta) * rIn),
                        ImVec2(v.center.x + std::cos(ta) * rOut, v.center.y + std::sin(ta) * rOut),
                        tDeg == 0.0f ? theme.arcTickZero : theme.arcTickMinor, 1.0f);
        }
        const float rollNorm = std::clamp(mm.smoothRoll / 35.0f, -1.0f, 1.0f);
        const float needleA = kPi + rollNorm * 0.54f;
        DrawArcStroke(dl, v.center, arcR, std::min(kPi, needleA), std::max(kPi, needleA), tiltCol,
                      3.6f * v.uiScale, 16);
        dl->AddCircleFilled(
            ImVec2(v.center.x + std::cos(needleA) * arcR, v.center.y + std::sin(needleA) * arcR),
            (tiltDanger ? 4.0f : 3.2f) * v.uiScale, tiltCol, 10);

        char tBuf[32];
        if (tilt.dynamicTipPredicted) {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f° TIP!", gs.rollDeg);
        } else if (tilt.pitchHazard && std::fabs(gs.rollDeg) < 12.0f) {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f° PITCH", gs.pitchDeg);
        } else {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f°", gs.rollDeg);
        }
        const ImVec2 ts = fSmall->CalcTextSizeA(rSz, 120.0f, 0.0f, tBuf);
        const float platePadX = 5.0f * v.uiScale;
        const float platePadY = 2.0f * v.uiScale;
        const float plateW = ts.x + platePadX * 2.0f;
        const float plateH = ts.y + platePadY * 2.0f;
        const float plateX = std::max(layout.safeX0 + 6.0f,
                                      v.center.x - arcR - plateW - 6.0f * v.uiScale);
        const float plateY = v.center.y + 7.0f * v.uiScale;
        const ImVec2 tMin(plateX, plateY);
        const ImVec2 tMax(plateX + plateW, plateY + plateH);
        dl->AddRectFilled(tMin, tMax, theme.bgPlateDark, 3.0f);
        dl->AddRect(tMin, tMax,
                    (tiltDanger || tiltWarn) ? ScaleAlpha(tiltCol, 0.72f) : theme.borderStrong,
                    3.0f, 0, 1.0f);
        dl->AddText(fSmall, rSz, ImVec2(plateX + platePadX, plateY + platePadY),
                    (tiltDanger || tiltWarn) ? tiltCol : theme.textPrimary, tBuf);

        const float bubbleR = 14.5f * v.uiScale;
        const float bubbleX = std::max(layout.safeX0 + bubbleR + 8.0f,
                                       v.center.x - arcR - bubbleR - 10.0f * v.uiScale);
        const float bubbleY =
            std::min(v.center.y - bubbleR + 2.0f * v.uiScale, plateY - bubbleR - 4.0f);
        const ImU32 bubbleCol =
            tiltDanger ? ScaleAlpha(theme.danger, pulse) : (tiltWarn ? theme.amber : theme.cyan);
        DrawAttitudeBubble(dl, ImVec2(bubbleX, bubbleY), bubbleR, mm.smoothRoll, mm.smoothPitch,
                           bubbleCol, tiltDanger);
        v.outRect.x0 = std::min(v.outRect.x0, std::min(plateX - 2.0f, bubbleX - bubbleR - 4.0f));

        // Right Rim Arc (Fuel Range)
        if (gs.fuelValid && gs.fuelMax > 1.0f) {
            const float frac = mm.smoothFuelFrac;
            const bool lowFuel =
                (gs.fuelRangeKm > 0.0f && logi.nearestFuelDist < 1e29f &&
                 gs.fuelRangeKm * 1000.0f < logi.nearestFuelDist * 1.3f) ||
                (frac < 0.25f && logi.nearestFuelDist >= 1e29f);
            const ImU32 fuelCol =
                frac < 0.16f ? ScaleAlpha(theme.danger, pulse)
                             : (lowFuel || frac < 0.30f ? ScaleAlpha(theme.amber, pulse)
                                                        : theme.fuelYellow);
            const float fStart = 0.56f;
            const float fEnd = -0.56f;
            DrawArcStroke(dl, v.center, arcR, fEnd, fStart, theme.arcTrack, 3.2f * v.uiScale, 20);
            for (float q : {0.25f, 0.50f, 0.75f}) {
                const float qa = fStart - 1.12f * q;
                dl->AddLine(ImVec2(v.center.x + std::cos(qa) * (arcR - 2.5f * v.uiScale),
                                   v.center.y + std::sin(qa) * (arcR - 2.5f * v.uiScale)),
                            ImVec2(v.center.x + std::cos(qa) * (arcR + 2.5f * v.uiScale),
                                   v.center.y + std::sin(qa) * (arcR + 2.5f * v.uiScale)),
                            theme.arcTickMinor, 1.0f);
            }
            const float fTop = fStart - 1.12f * std::max(0.04f, frac);
            DrawArcStroke(dl, v.center, arcR, fTop, fStart,
                          ScaleAlpha(fuelCol, (lowFuel || frac < 0.25f) ? 1.0f : 0.76f),
                          3.6f * v.uiScale, 18);

            char fBuf[24];
            if (v.metric) {
                if (gs.fuelRangeKm > 0.0f) {
                    std::snprintf(fBuf, sizeof(fBuf),
                                  gs.fuelRangeKm < 10.0f ? "%.1fkm" : "%.0fkm", gs.fuelRangeKm);
                } else {
                    std::snprintf(fBuf, sizeof(fBuf), "%.0fL", gs.fuelCur);
                }
            } else {
                if (gs.fuelRangeKm > 0.0f) {
                    const float mi = gs.fuelRangeKm * 0.621371f;
                    std::snprintf(fBuf, sizeof(fBuf), mi < 10.0f ? "%.1fmi" : "%.0fmi", mi);
                } else {
                    std::snprintf(fBuf, sizeof(fBuf), "%.0fg", gs.fuelCur * 0.264172f);
                }
            }
            const float fxPos = v.center.x + (arcR + 5.0f * v.uiScale) * std::cos(0.68f);
            const float fyPos = v.center.y + (arcR + 5.0f * v.uiScale) * std::sin(0.68f);
            const ImVec2 fs = fSmall->CalcTextSizeA(rSz, 80.0f, 0.0f, fBuf);
            const float fPlateW = fs.x + platePadX * 2.0f;
            const float fPlateH = fs.y + platePadY * 2.0f;
            const float clampedFx = std::min(layout.safeX1 - fPlateW - 6.0f, fxPos);
            const ImVec2 fMin(clampedFx, fyPos - fPlateH * 0.5f);
            const ImVec2 fMax(clampedFx + fPlateW, fMin.y + fPlateH);
            dl->AddRectFilled(fMin, fMax, theme.bgPlateDark, 3.0f);
            dl->AddRect(fMin, fMax,
                        (lowFuel || frac < 0.16f) ? ScaleAlpha(fuelCol, 0.76f)
                                                  : ScaleAlpha(theme.fuelYellow, 0.36f),
                        3.0f, 0, 1.0f);
            dl->AddText(fSmall, rSz, ImVec2(fMin.x + platePadX, fMin.y + platePadY),
                        (lowFuel || frac < 0.16f) ? fuelCol : theme.textPrimary, fBuf);
            v.outRect.x1 = std::max(v.outRect.x1, fMax.x + 2.0f);
        }
    }

    // Integrated Bottom Bezel Speed + Map Chamfered Telemetry Plate
    if (cfg.showMinimapHud || cfg.showInstruments) {
        ImFont* fBold = fonts.bold ? fonts.bold : fSmall;
        const std::string spdStr = FormatSpeed(gs.speedKmh, v.metric);
        const float dispSpd = v.metric ? std::max(0.0f, gs.speedKmh)
                                       : std::max(0.0f, gs.speedKmh * 0.621371f);
        mm.speedOdo.Update(spdStr.c_str(), dispSpd, v.dt, 0.20f);
        const std::string mapPart = strings.LevelName(level.id);
        const float notchSz = std::max(15.0f * v.uiScale, szSmall - 1.5f * v.uiScale);
        const ImVec2 sTs = fBold->CalcTextSizeA(notchSz, 140.0f * v.uiScale, 0.0f, spdStr.c_str());
        const float spdW = MeasureOdometerTextWidth(fBold, notchSz, spdStr.c_str());
        const ImVec2 mTs =
            fSmall->CalcTextSizeA(notchSz, 240.0f * v.uiScale, 0.0f, mapPart.c_str());
        const float hudH = std::max(26.0f * v.uiScale, notchSz + 8.0f * v.uiScale);
        const float speedCellW = std::max(spdW, sTs.x) + 18.0f * v.uiScale;
        const float pillW = std::min(v.size + 32.0f * v.uiScale, speedCellW + mTs.x + 28.0f * v.uiScale);
        const float notchY = v.useCircle
                                 ? (v.pmax.y - 8.0f * v.uiScale)
                                 : (v.onBottom ? (v.pmin.y - hudH - 6.0f * v.uiScale)
                                               : (v.pmax.y + 5.0f * v.uiScale));
        const ImVec2 hmin(std::clamp(v.center.x - pillW * 0.5f, layout.safeX0 + 8.0f,
                                     layout.safeX1 - pillW - 8.0f),
                          notchY);
        const ImVec2 hmax(hmin.x + pillW, hmin.y + hudH);

        DrawChamferedPanel(
            dl, hmin, hmax,
            ChamferSpec{8.0f * v.uiScale, 8.0f * v.uiScale, 3.0f * v.uiScale, 3.0f * v.uiScale},
            PanelMaterial::Carbon, 1.0f, theme.amber, false, blurTex, atlasTex,
            layout.DisplaySize(), true, true);

        const float midNotchY = hmin.y + hudH * 0.5f;
        const ImVec2 sp0(hmin.x + 6.0f * v.uiScale, hmin.y + 3.0f * v.uiScale);
        const ImVec2 sp1(hmin.x + 6.0f * v.uiScale + speedCellW, hmax.y - 3.0f * v.uiScale);
        DrawSkewedRibbon(dl, sp0, sp1, 3.5f * v.uiScale, theme.ribbonSpeedTop, theme.ribbonSpeedBot,
                         theme.ribbonSpeedBorder, atlasTex, theme.ribbonSpeedStripe);
        DrawOdometerText(dl, fBold, notchSz, ImVec2(sp0.x + 9.0f * v.uiScale, midNotchY - sTs.y * 0.5f),
                         theme.textPrimary, spdStr.c_str(), mm.speedOdo, false);

        const float mapX = sp1.x + 8.0f * v.uiScale;
        const std::string fitMap = FitText(fSmall, notchSz, mapPart, hmax.x - 10.0f * v.uiScale - mapX);
        const ImVec2 fms = fSmall->CalcTextSizeA(notchSz, 240.0f * v.uiScale, 0.0f, fitMap.c_str());
        dl->AddText(fSmall, notchSz, ImVec2(mapX, midNotchY - fms.y * 0.5f), theme.textSecondary,
                    fitMap.c_str());

        const float coordTop =
            (v.onBottom && !v.useCircle) ? (hmin.y - 16.0f * v.uiScale) : (hmax.y + 3.0f * v.uiScale);
        v.outRect.y1 = std::max(v.outRect.y1, hmax.y + 3.0f * v.uiScale);
        if (cfg.showPositionCoords && cfg.showMinimapHud) {
            char coordBuf[48];
            std::snprintf(coordBuf, sizeof(coordBuf), "X %.0f   Z %.0f", gs.position.x,
                          gs.position.z);
            const float csz = std::max(14.5f * v.uiScale, szSmall - 3.5f * v.uiScale);
            const ImVec2 cs = fSmall->CalcTextSizeA(csz, 200.0f * v.uiScale, 0.0f, coordBuf);
            DrawShadowText(dl, fSmall, csz, ImVec2(v.center.x - cs.x * 0.5f, coordTop),
                           theme.textMuted, coordBuf, theme);
            v.outRect.y1 = std::max(v.outRect.y1, coordTop + csz + 3.0f * v.uiScale);
        }
    }
}

}  // namespace

// Semantic minimap hazard pill: a compact rounded badge drawn on the route line, with a
// hazard-specific icon (mud squiggle / water waves / snowflake / steep chevrons) instead of
// a generic floating triangle. Size grows mildly with severity; color follows the same
// hazard palette as the compass pill and the semantic glyph map.
void DrawMinimapHazardMarker(ImDrawList* dl, float uiScale, const ImVec2& p,
                             const RouteHazardPoint& hp, const UiThemeColors& theme,
                             float markerScale) {
    const HazardKind kind = hp.kind;
    ImU32 col = theme.warn;
    switch (kind) {
        case HazardKind::DeepWater: col = theme.danger; break;
        case HazardKind::SteepSlope: col = theme.amber; break;
        case HazardKind::HeavySnow: col = theme.cyan; break;
        case HazardKind::DeepMud: col = theme.warn; break;
    }
    const float sev = std::clamp(hp.severity, 0.0f, 1.0f);
    const float baseR = 5.3f * uiScale * markerScale;
    const float r = std::clamp(baseR * (0.88f + 0.32f * sev), 4.2f, 8.8f);

    // Soft dark halo so the badge reads over bright snow and dark mud alike.
    dl->AddCircleFilled(p, r + 2.2f, ScaleAlpha(theme.outlineDark, 0.82f), 18);
    dl->AddCircle(p, r + 2.2f, ScaleAlpha(col, 0.62f), 18, 1.2f);
    // Rounded square badge (consistent with the minimap's glyph language).
    const ImVec2 bMin(p.x - r, p.y - r);
    const ImVec2 bMax(p.x + r, p.y + r);
    dl->AddRectFilled(bMin, bMax, theme.bgBadgeDark, r * 0.58f);
    dl->AddRect(bMin, bMax, col, r * 0.58f, 0, 1.45f);

    const float ir = r * 0.68f;  // icon half-extent
    const float strokeW = std::max(1.7f, r * 0.30f);
    if (kind == HazardKind::DeepMud) {
        // Two fat stacked mud swells with a droplet below (reads as soft ground / bog,
        // never a flat "menu" stack of lines).
        const ImVec2 w0(p.x - ir, p.y - ir * 0.30f);
        const ImVec2 w1(p.x - ir * 0.30f, p.y - ir * 1.05f);
        const ImVec2 w2(p.x + ir * 0.30f, p.y + ir * 0.35f);
        const ImVec2 w3(p.x + ir, p.y - ir * 0.30f);
        dl->AddBezierCubic(w0, w1, w2, w3, col, strokeW, 0);
        const ImVec2 drop(p.x, p.y + ir * 0.72f);
        dl->AddCircleFilled(drop, ir * 0.24f, col, 8);
    } else if (kind == HazardKind::DeepWater) {
        // Two bold horizontal waves (classic water glyph).
        for (int wi = 0; wi < 2; ++wi) {
            const float wy = p.y - ir * 0.40f + static_cast<float>(wi) * ir * 0.80f;
            const ImVec2 w0(p.x - ir, wy);
            const ImVec2 w1(p.x - ir * 0.30f, wy - ir * 0.75f);
            const ImVec2 w2(p.x + ir * 0.30f, wy + ir * 0.75f);
            const ImVec2 w3(p.x + ir, wy);
            dl->AddBezierCubic(w0, w1, w2, w3, col, strokeW, 0);
        }
    } else if (kind == HazardKind::HeavySnow) {
        // Bold six-spoke snowflake with a solid core.
        for (int si = 0; si < 3; ++si) {
            const float ang = static_cast<float>(si) * kPi / 3.0f;
            const float cx = std::cos(ang) * ir;
            const float sy = std::sin(ang) * ir;
            dl->AddLine(ImVec2(p.x - cx, p.y - sy), ImVec2(p.x + cx, p.y + sy), col,
                        strokeW * 0.9f);
        }
        dl->AddCircleFilled(p, ir * 0.34f, col, 8);
    } else {
        // Steep slope: two bold upward chevrons.
        for (int ci = 0; ci < 2; ++ci) {
            const float off = (static_cast<float>(ci) - 0.5f) * ir * 0.62f;
            const ImVec2 l(p.x - ir, p.y + off + ir * 0.42f);
            const ImVec2 t(p.x, p.y + off - ir * 0.42f);
            const ImVec2 r2(p.x + ir, p.y + off + ir * 0.42f);
            dl->AddLine(l, t, col, strokeW);
            dl->AddLine(t, r2, col, strokeW);
        }
    }
}

MinimapRect DrawMinimap(ImDrawList* dl, const GameState& gs, const SaveState& save,
                        const Config& cfg, const LevelInfo& level, ImTextureID mapTex,
                        const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                        ImTextureID blurTex, ImTextureID atlasTex, HudRuntimeState& state,
                        const UiContext& ctx, const DroppedCargoAlert* droppedCargo,
                        const RouteSurfaceProfile* activeSurfProf,
                        const CoPilotAdvisoryBundle* advisories) {
    if (!level.loaded || !mapTex) return MinimapRect{};

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szSmall = ctx.layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);

    MinimapView v = ComputeMinimapView(gs, save, cfg, level, logi, state, ctx.layout);

    DrawMinimapDiscAndTerrain(dl, v, cfg, level, mapTex, state.scratch, ctx.theme);

    dl->PushClipRect(v.pmin, v.pmax, true);
    DrawMinimapBreadcrumbs(dl, v, gs, cfg, level, state, ctx.theme);
    DrawMinimapRoutes(dl, v, gs, level, logi, state, ctx.theme, activeSurfProf);

    if (advisories && cfg.showRouteHazards && advisories->routeHazards.valid &&
        !advisories->routeHazards.hazards.empty()) {
        for (const RouteHazardPoint& hp : advisories->routeHazards.hazards) {
            const ImVec2 p =
                WorldToMap(hp.x - v.camX, hp.z - v.camZ, v.c, v.s, v.mpp, v.mirrorX, v.center);
            if (!VisibleInMap(p, v.center, v.half, v.useCircle, -5.0f)) continue;
            DrawMinimapHazardMarker(dl, v.uiScale, p, hp, ctx.theme, cfg.markerScale);
        }
    }

    LabelBuffer labels;
    DrawMinimapZonesAndMarkers(dl, v, gs, save, cfg, level, strings, logi, fSmall, szSmall, state,
                               ctx, droppedCargo, labels);
    const NorthChromeInfo north = DrawMinimapLabelsAndInteriorChrome(
        dl, v, gs, cfg, fSmall, szSmall, atlasTex, state, ctx.theme, labels);
    dl->PopClipRect();

    DrawMinimapBezelAndGauges(dl, v, gs, cfg, level, strings, logi, fonts, fSmall, szSmall,
                              blurTex, atlasTex, state, ctx, north);

    return v.outRect;
}

}  // namespace ui_internal

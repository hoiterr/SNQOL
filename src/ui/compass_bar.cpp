// SPDX-License-Identifier: MIT
// Top-center live scrolling horizon compass tape, rally co-driver pill, and priority alert strips.
#include "internal.h"
#include "../copilot_advisors.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace ui_internal {

namespace {

using ui_art::CargoVisualKind;
using ui_art::ChamferSpec;
using ui_art::ClassifyCargoVisual;
using ui_art::DrawAtlasSprite;
using ui_art::DrawCargoSprite;
using ui_art::DrawChamferedPanel;
using ui_art::DrawIconFuelDrop;
using ui_art::DrawIconLock;
using ui_art::DrawMultiStopPips;
using ui_art::DrawOdometerText;
using ui_art::DrawShimmerSweep;
using ui_art::DrawSkewedRibbon;
using ui_art::HudSprite;
using ui_art::MeasureOdometerTextWidth;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;
using ui_art::kPi;
using ui_art::kTwoPi;

float DrawCompassTape(ImDrawList* dl, float y, const GameState& gs, const Config& cfg,
                      const LevelInfo* level, const MapLogistics& logi, ImFont* fBold,
                      ImFont* fSmall, float szSmall, float microSz, float dt,
                      HudRuntimeState::CompassState& csState, const UiContext& ctx,
                      const DroppedCargoAlert* droppedCargo) {
    const UiThemeColors& theme = ctx.theme;
    const UiLayoutMetrics& layout = ctx.layout;
    const float uiScale = layout.uiScale;
    const float cx = layout.safeCenterX;

    const float tapeW = std::min(460.0f * uiScale, layout.safeW * 0.38f);
    const float tapeH = 30.0f * uiScale;
    const float halfW = tapeW * 0.5f;
    constexpr float kFovHalfRad = 68.0f * (kPi / 180.0f);

    const std::string curCompassLvl = (level && level->loaded) ? level->id : std::string{};
    const float targetNorth = RelativeBearingRad(gs, cfg, 0.0f, 1.0f);
    if (!csState.compassInit || curCompassLvl != csState.compassLevel || dt <= 0.001f) {
        csState.compassLevel = curCompassLvl;
        csState.smoothNorthRad = targetNorth;
        csState.compassInit = true;
    } else {
        const float diff = std::remainder(targetNorth - csState.smoothNorthRad, kTwoPi);
        csState.smoothNorthRad =
            std::remainder(csState.smoothNorthRad + diff * ExpSmoothAlpha(dt, 14.0f), kTwoPi);
    }
    const float northBearing = csState.smoothNorthRad;

    auto bearingToX = [&](float relRad) -> float { return cx + (relRad / kFovHalfRad) * halfW; };
    auto edgeFade = [&](float relRad) -> float {
        const float norm = std::fabs(relRad) / kFovHalfRad;
        if (norm <= 0.70f) return 1.0f;
        return std::clamp(1.0f - (norm - 0.70f) / 0.30f, 0.0f, 1.0f);
    };

    const float baseY = y + tapeH;
    dl->AddRectFilledMultiColor(ImVec2(cx - halfW, y), ImVec2(cx, baseY), theme.tapeBgEdge,
                                theme.tapeBgCenter, theme.tapeBgCenter, theme.tapeBgEdge);
    dl->AddRectFilledMultiColor(ImVec2(cx, y), ImVec2(cx + halfW, baseY), theme.tapeBgCenter,
                                theme.tapeBgEdge, theme.tapeBgEdge, theme.tapeBgCenter);
    const ImU32 topRuleEdge = ScaleAlpha(theme.tapeRuleEdge, 0.82f);
    const ImU32 topRuleCenter = ScaleAlpha(theme.tapeRuleCenter, 0.71f);
    dl->AddRectFilledMultiColor(ImVec2(cx - halfW, y), ImVec2(cx, y + 1.0f), topRuleEdge,
                                topRuleCenter, topRuleCenter, topRuleEdge);
    dl->AddRectFilledMultiColor(ImVec2(cx, y), ImVec2(cx + halfW, y + 1.0f), topRuleCenter,
                                topRuleEdge, topRuleEdge, topRuleCenter);
    dl->AddRectFilledMultiColor(ImVec2(cx - halfW, baseY), ImVec2(cx, baseY + 1.0f),
                                theme.tapeRuleEdge, theme.tapeRuleCenter, theme.tapeRuleCenter,
                                theme.tapeRuleEdge);
    dl->AddRectFilledMultiColor(ImVec2(cx, baseY), ImVec2(cx + halfW, baseY + 1.0f),
                                theme.tapeRuleCenter, theme.tapeRuleEdge, theme.tapeRuleEdge,
                                theme.tapeRuleCenter);

    // Machined wing-end chamfer brackets framing compass rail
    dl->AddLine(ImVec2(cx - halfW + 8.0f * uiScale, y + 3.0f * uiScale),
                ImVec2(cx - halfW + 2.0f * uiScale, y + 9.0f * uiScale), theme.tapeWing, 1.3f);
    dl->AddLine(ImVec2(cx - halfW + 2.0f * uiScale, y + 9.0f * uiScale),
                ImVec2(cx - halfW + 2.0f * uiScale, baseY - 2.0f), theme.tapeWing, 1.3f);
    dl->AddLine(ImVec2(cx + halfW - 8.0f * uiScale, y + 3.0f * uiScale),
                ImVec2(cx + halfW - 2.0f * uiScale, y + 9.0f * uiScale), theme.tapeWing, 1.3f);
    dl->AddLine(ImVec2(cx + halfW - 2.0f * uiScale, y + 9.0f * uiScale),
                ImVec2(cx + halfW - 2.0f * uiScale, baseY - 2.0f), theme.tapeWing, 1.3f);

    auto clampTapeX = [&](float rawX) -> float {
        return std::clamp(rawX, cx - halfW + 18.0f * uiScale, cx + halfW - 18.0f * uiScale);
    };
    const bool hasRoute = logi.route.active && logi.route.activeStopIndex >= 0 &&
                          logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
    float primaryPinX[2] = {0.0f, 0.0f};
    int primaryPinCount = 0;
    float stop1PinX = cx;
    if (hasRoute) {
        const RouteStop& st1 = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        stop1PinX = clampTapeX(bearingToX(st1.relAngleFromPlayer));
        primaryPinX[primaryPinCount++] = stop1PinX;
    }
    float droppedPinX = cx;
    const bool hasDroppedPin = (droppedCargo && droppedCargo->active);
    if (hasDroppedPin) {
        const float dropAng =
            RelativeBearingRad(gs, cfg, droppedCargo->worldX - gs.position.x,
                               droppedCargo->worldZ - gs.position.z);
        droppedPinX = clampTapeX(bearingToX(dropAng));
        primaryPinX[primaryPinCount++] = droppedPinX;
    }

    // 5-deg micro-ticks, 15-deg ticks, and 8 cardinal/intercardinal labels
    static constexpr const char* kCardinals[8] = {"N", "NE", "E", "SE", "S", "SW", "W", "NW"};
    for (int k = 0; k < 72; ++k) {
        const float tickWorldRad = static_cast<float>(k) * (kPi / 36.0f);
        const float rel = std::remainder(northBearing + tickWorldRad, kTwoPi);
        if (std::fabs(rel) > kFovHalfRad) continue;
        const float fade = edgeFade(rel);
        const float tx = bearingToX(rel);
        if (k % 9 == 0) {
            const int idx = k / 9;
            const bool major = (idx % 2 == 0);
            float pinClear = 1.0f;
            for (int pi = 0; pi < primaryPinCount; ++pi) {
                pinClear = std::min(pinClear, CompassLabelClearanceAlpha(
                                                  tx, primaryPinX[pi], 14.0f * uiScale,
                                                  28.0f * uiScale));
            }
            const float lblAlpha = fade * pinClear;
            if (lblAlpha >= 0.05f) {
                ImFont* lblFont = major ? fBold : fSmall;
                const float lsz = major ? szSmall : microSz;
                const ImVec2 ls = lblFont->CalcTextSizeA(lsz, 44.0f * uiScale, 0.0f, kCardinals[idx]);
                DrawShadowText(dl, lblFont, lsz,
                               ImVec2(tx - ls.x * 0.5f, y + (major ? 1.0f : 3.0f) * uiScale),
                               ScaleAlpha(major ? theme.textPrimary : theme.textMuted, lblAlpha),
                               kCardinals[idx], theme);
            }
            dl->AddLine(ImVec2(tx, baseY - (major ? 6.5f : 4.5f) * uiScale), ImVec2(tx, baseY),
                        ScaleAlpha(theme.textSecondary, fade * 0.72f), major ? 1.4f : 1.0f);
        } else if (k % 3 == 0) {
            dl->AddLine(ImVec2(tx, baseY - 4.5f * uiScale), ImVec2(tx, baseY),
                        ScaleAlpha(theme.textMuted, fade * 0.50f), 1.0f);
        } else {
            dl->AddLine(ImVec2(tx, baseY - 2.2f * uiScale), ImVec2(tx, baseY),
                        ScaleAlpha(theme.textMuted, fade * 0.28f), 1.0f);
        }
    }

    // Center gold reticle triangle
    dl->AddTriangleFilled(ImVec2(cx, baseY + 2.0f * uiScale),
                          ImVec2(cx - 4.5f * uiScale, baseY - 5.5f * uiScale),
                          ImVec2(cx + 4.5f * uiScale, baseY - 5.5f * uiScale), theme.amber);

    // Nearby fuel, upgrade, watchpoint, route stop, and dropped cargo pins
    if (logi.hasNearestFuel) {
        const float fRel = logi.nearestFuelAngle;
        const float fx = clampTapeX(bearingToX(fRel));
        const bool fuelWarn = logi.route.lowFuelForRoute ||
                              (gs.fuelValid && gs.fuelMax > 1.0f && gs.fuelCur / gs.fuelMax < 0.25f);
        if (fuelWarn || std::fabs(fRel) <= kFovHalfRad * 0.90f) {
            DrawIconFuelDrop(dl, ImVec2(fx, baseY - 5.5f * uiScale),
                             (fuelWarn ? 4.8f : 3.6f) * uiScale,
                             fuelWarn ? theme.danger : ScaleAlpha(theme.fuelYellow, 0.72f));
        }
    }

    if (logi.hasNearbyUpgrade && std::fabs(logi.nearbyUpgradeAngle) <= kFovHalfRad * 0.90f) {
        DrawShape(dl, ImVec2(clampTapeX(bearingToX(logi.nearbyUpgradeAngle)), baseY - 5.5f * uiScale),
                  4.2f * uiScale, theme.violet, MarkerShape::Star, theme);
    }
    if (logi.hasNearbyWatchpoint && std::fabs(logi.nearbyWatchpointAngle) <= kFovHalfRad * 0.90f) {
        DrawShape(dl,
                  ImVec2(clampTapeX(bearingToX(logi.nearbyWatchpointAngle)), baseY - 5.5f * uiScale),
                  4.4f * uiScale, theme.cyan, MarkerShape::TriangleUp, theme);
    }

    if (hasRoute) {
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        if (firstIdx + 1 < logi.route.stops.size()) {
            const RouteStop& st2 = logi.route.stops[firstIdx + 1];
            if (std::fabs(st2.relAngleFromPlayer) <= kFovHalfRad * 0.90f) {
                const float x2 = clampTapeX(bearingToX(st2.relAngleFromPlayer));
                DrawShape(dl, ImVec2(x2, baseY - 5.5f * uiScale), 4.6f * uiScale,
                          StopKindColor(st2, theme), MarkerShape::Diamond, theme);
            }
        }
        const RouteStop& st1 = logi.route.stops[firstIdx];
        const float x1 = stop1PinX;
        const ImU32 c1 = logi.route.autoSuggested ? theme.cyan : StopKindColor(st1, theme);
        const float tagW = 16.0f * uiScale;
        const float tagH = 15.0f * uiScale;
        const ImVec2 tmin(x1 - tagW * 0.5f, baseY - tagH - 1.5f);
        const ImVec2 tmax(x1 + tagW * 0.5f, baseY - 1.5f);
        DrawSkewedRibbon(dl, tmin, tmax, 2.5f * uiScale, theme.ribbonPinTop, theme.ribbonPinBot, c1);
        char nbuf[8];
        std::snprintf(nbuf, sizeof(nbuf), "%d", st1.stepNumber);
        const float nsz = std::max(10.0f, microSz - 1.5f * uiScale);
        const ImVec2 nts = fBold->CalcTextSizeA(nsz, 30.0f * uiScale, 0.0f, nbuf);
        dl->AddText(fBold, nsz, ImVec2(x1 - nts.x * 0.5f, (tmin.y + tmax.y) * 0.5f - nts.y * 0.5f),
                    c1, nbuf);
    } else if (logi.tracked.hasTracked && logi.tracked.hasTargetZone) {
        const float xt = clampTapeX(bearingToX(logi.tracked.targetRelAngle));
        DrawShape(dl, ImVec2(xt, baseY - 5.5f * uiScale), 5.2f * uiScale, theme.amber,
                  MarkerShape::Diamond, theme);
    }
    if (hasDroppedPin) {
        DrawShape(dl, ImVec2(droppedPinX, baseY - 6.0f * uiScale), 5.4f * uiScale, theme.danger,
                  MarkerShape::Diamond, theme);
    }

    return baseY + 6.0f * uiScale;
}

struct CoDriverCue {
    bool drawPill = false;
    bool hasRoute = false;
    bool hasSprite = false;
    bool isArriving = false;
    bool isOffMap = false;
    ImU32 accentCol = 0;
    CargoVisualKind spriteKind = CargoVisualKind::Generic;
    float fallbackAngle = 0.0f;
    float activeStopDist = -1.0f;
    std::string verbStr;
    std::string zoneStr;
    std::string cargoCountStr;
    std::string distStr;
    std::string etaStr;
    std::string activeStopKey;
};

CoDriverCue ResolveCoDriverCue(const GameState& gs, const SaveState& save, const LevelInfo* level,
                               const MapLogistics& logi, float dt,
                               HudRuntimeState::CompassState& csState, const UiThemeColors& theme,
                               const RouteSurfaceProfile* activeSurfProf) {
    CoDriverCue cue;
    cue.accentCol = theme.amber;
    cue.hasRoute = logi.route.active && logi.route.activeStopIndex >= 0 &&
                   logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
    const bool metric = save.metricSystem;

    auto& eta = csState.eta;
    const std::string curLvlForEta = (level && level->loaded) ? level->id : std::string{};
    if (gs.valid) {
        eta.Update(curLvlForEta, gs.speedKmh, dt);
    }

    if (cue.hasRoute && gs.valid) {
        cue.drawPill = true;
        const RouteStop& st = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        const bool haulingMode = (logi.route.routeMode == RouteMode::Hauling && !logi.onboardHold);
        if (st.isGateway) {
            const bool hasHaulCargo = !st.items.empty() && !st.items[0].cargoId.empty();
            cue.accentCol = hasHaulCargo ? theme.slateBlue : theme.warn;
            cue.verbStr = haulingMode ? "BULK · GATEWAY" : "GATEWAY";
        } else if (haulingMode) {
            cue.accentCol =
                (st.kind == RouteStopKind::Pickup) ? theme.cyan : StopKindColor(st, theme);
            cue.verbStr = std::string("BULK · ") + StopKindVerb(st);
        } else {
            cue.accentCol = logi.route.autoSuggested ? theme.cyan : StopKindColor(st, theme);
            cue.verbStr = logi.route.autoSuggested ? (std::string("NEXT · ") + StopKindVerb(st))
                                                   : std::string(StopKindVerb(st));
        }
        cue.zoneStr = st.zoneName;
        cue.activeStopDist = st.distFromPlayer;
        cue.distStr = FormatDistCompact(st.distFromPlayer, metric);
        cue.fallbackAngle = st.relAngleFromPlayer;
        cue.activeStopKey = std::to_string(st.stepNumber) + ":" + st.zoneId;
        cue.isArriving = (cue.activeStopDist >= 0.0f && cue.activeStopDist <= 55.0f);
        if (cue.isArriving) {
            cue.etaStr = "ARRIVE";
        } else {
            float etaSec = 0.0f;
            if (activeSurfProf && activeSurfProf->totalMeters >= 15.0f) {
                etaSec = eta.EstimateSurfaceSeconds(activeSurfProf->tarmacMeters,
                                                    activeSurfProf->dirtMeters,
                                                    activeSurfProf->mudMeters);
            } else if (level && level->loaded && level->roadGrid && level->roadGrid->loaded() &&
                       st.legPoints.size() >= 2) {
                const RouteSurfaceProfile prof = ComputeRouteSurfaceProfile(
                    st.legPoints, gs.position.x, gs.position.z, true, *level->roadGrid,
                    logi.activeBlockerMask, logi.builtBlockerMask);
                if (prof.totalMeters >= 15.0f) {
                    etaSec = eta.EstimateSurfaceSeconds(prof.tarmacMeters, prof.dirtMeters,
                                                        prof.mudMeters);
                }
            }
            if (etaSec <= 0.0f) {
                etaSec = eta.EstimateSeconds(st.distFromPlayer);
            }
            if (etaSec > 0.0f) cue.etaStr = "~" + RouteEtaEstimator::FormatCompact(etaSec);
        }
        if (st.isGateway) {
            if (!st.reason.empty()) {
                cue.cargoCountStr = Shorten(st.reason, 44);
            } else if (!st.items.empty() && !st.items[0].note.empty()) {
                cue.cargoCountStr = Shorten(st.items[0].note, 44);
            } else if (!st.items.empty() && !st.items[0].questTitle.empty()) {
                cue.cargoCountStr = Shorten(st.items[0].questTitle, 38);
            }
        } else if (!st.items.empty()) {
            const RouteStopItem& it = st.items[0];
            if (!it.cargoId.empty()) {
                cue.hasSprite = true;
                cue.spriteKind = ClassifyCargoVisual(it.cargoId, it.cargoName);
                if (logi.tracked.hasTracked) {
                    for (const TrackedCargoRow& r : logi.tracked.cargoRows) {
                        if (r.cargoId == it.cargoId && r.aim > 0) {
                            const int have =
                                std::min(r.aim, r.cur + r.onTruckPacked + r.onTruckLoose);
                            cue.cargoCountStr = std::to_string(have) + "/" + std::to_string(r.aim);
                            break;
                        }
                    }
                }
                if (cue.cargoCountStr.empty() && it.count > 0) {
                    cue.cargoCountStr = "x" + std::to_string(it.count);
                }
            } else if (!it.note.empty()) {
                cue.cargoCountStr = it.note;
            }
        }
        if (cue.cargoCountStr.empty() && logi.route.autoSuggested &&
            !logi.route.autoSuggestedTitle.empty()) {
            cue.cargoCountStr = Shorten(logi.route.autoSuggestedTitle, 24);
        }
    } else if (logi.tracked.hasTracked) {
        cue.drawPill = true;
        if (!logi.tracked.onCurrentMap && !logi.tracked.mapName.empty()) {
            cue.isOffMap = true;
            cue.accentCol = theme.warn;
            cue.verbStr = "SWITCH MAP";
            cue.zoneStr = logi.tracked.mapName;
            cue.cargoCountStr = "Tracked: " + Shorten(logi.tracked.title, 26);
            if (!logi.tracked.cargoRows.empty() && logi.tracked.cargoRows.front().aim > 0) {
                const TrackedCargoRow& r = logi.tracked.cargoRows.front();
                cue.cargoCountStr +=
                    " (" + std::to_string(r.cur) + "/" + std::to_string(r.aim) + ")";
            }
        } else {
            cue.accentCol = theme.amber;
            cue.verbStr = logi.tracked.readyNow ? "DELIVER" : "TRACKED";
            cue.zoneStr =
                logi.tracked.hasTargetZone ? logi.tracked.targetZoneName : logi.tracked.title;
            if (logi.tracked.hasTargetZone) {
                cue.activeStopDist = logi.tracked.targetDist;
                cue.distStr = FormatDistCompact(logi.tracked.targetDist, metric);
                cue.fallbackAngle = logi.tracked.targetRelAngle;
                cue.isArriving = (cue.activeStopDist >= 0.0f && cue.activeStopDist <= 55.0f);
                if (cue.isArriving) {
                    cue.etaStr = "ARRIVE";
                } else {
                    const float etaSec = eta.EstimateSeconds(cue.activeStopDist);
                    if (etaSec > 0.0f) cue.etaStr = "~" + RouteEtaEstimator::FormatCompact(etaSec);
                }
            }
            if (!logi.tracked.cargoRows.empty()) {
                const TrackedCargoRow& r = logi.tracked.cargoRows.front();
                if (r.kind == TrackedRowKind::Cargo) {
                    cue.hasSprite = true;
                    cue.spriteKind = ClassifyCargoVisual(r.cargoId, r.cargoName);
                    cue.cargoCountStr = std::to_string(r.cur) + "/" + std::to_string(r.aim);
                }
            }
        }
    } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
        cue.drawPill = true;
        cue.accentCol = theme.emerald;
        cue.verbStr = "ONBOARD";
        cue.zoneStr = logi.onboardSummary;
    } else if (!gs.valid) {
        cue.drawPill = true;
        cue.accentCol = theme.warn;
        cue.verbStr = "STATUS";
        cue.zoneStr = gs.error.empty() ? "Waiting for vehicle..." : gs.error;
    }

    return cue;
}

float DrawCoDriverPill(ImDrawList* dl, float y, const GameState& gs, const LevelInfo* level,
                       const MapLogistics& logi, const CoDriverCue& cue, ImFont* fBold,
                       ImFont* fSmall, float szReg, float szSmall, float microSz, float dt,
                       ImTextureID blurTex, ImTextureID atlasTex,
                       HudRuntimeState::CompassState& csState, const UiContext& ctx) {
    const UiThemeColors& theme = ctx.theme;
    const UiLayoutMetrics& layout = ctx.layout;
    const float uiScale = layout.uiScale;
    const float cx = layout.safeCenterX;

    const std::string curLvl = (level && level->loaded) ? level->id : std::string{};
    if (curLvl != csState.pillLevel) {
        csState.pillW = 0.0f;
        csState.pillWidthOla.Reset();
        csState.distOdo.Reset();
        csState.lastStopKey.clear();
        csState.curVerbStr.clear();
        csState.curZoneStr.clear();
        csState.prevVerbStr.clear();
        csState.prevZoneStr.clear();
        csState.stopSwapSec = 1.0f;
        csState.pillLevel = curLvl;
    }
    if (!cue.activeStopKey.empty() && cue.activeStopKey != csState.lastStopKey) {
        if (!csState.lastStopKey.empty() && !csState.curZoneStr.empty() && dt > 0.001f) {
            csState.stopPulse = 0.65f;
            csState.prevVerbStr = csState.curVerbStr;
            csState.prevZoneStr = csState.curZoneStr;
            csState.stopSwapSec = dt;
        } else {
            csState.stopSwapSec = 1.0f;
        }
        csState.lastStopKey = cue.activeStopKey;
    } else if (csState.stopSwapSec < 1.0f) {
        csState.stopSwapSec = (dt <= 0.001f) ? 1.0f : std::min(1.0f, csState.stopSwapSec + dt);
    }
    if (cue.drawPill) {
        csState.curVerbStr = cue.verbStr;
        csState.curZoneStr = cue.zoneStr;
    }
    if (csState.stopPulse > 0.0f) csState.stopPulse = std::max(0.0f, csState.stopPulse - dt);

    if (!cue.drawPill) return y;

    if (!cue.distStr.empty()) {
        csState.distOdo.Update(cue.distStr.c_str(),
                               cue.activeStopDist >= 0.0f ? cue.activeStopDist : 0.0f, dt, 0.24f);
    }
    const bool showMultiPips = cue.hasRoute && logi.route.stops.size() >= 2;
    const float pillH = std::max(43.0f * uiScale, szReg + 17.0f * uiScale);
    const float maxPillW = std::min(820.0f * uiScale, layout.safeW * 0.64f);
    const float padX = 14.0f * uiScale;
    const float leftW = 34.0f * uiScale;
    const float spriteW = cue.hasSprite ? (38.0f * uiScale) : 0.0f;
    const float verbTextW =
        fBold->CalcTextSizeA(microSz, 210.0f * uiScale, 0.0f, cue.verbStr.c_str()).x;
    const float verbBoxW = verbTextW + 18.0f * uiScale;
    const float zoneW = fBold->CalcTextSizeA(szReg, 360.0f * uiScale, 0.0f, cue.zoneStr.c_str()).x;
    const float cntW =
        cue.cargoCountStr.empty()
            ? 0.0f
            : fBold->CalcTextSizeA(szSmall, 340.0f * uiScale, 0.0f, cue.cargoCountStr.c_str()).x +
                  12.0f * uiScale + (!cue.hasSprite ? 12.0f * uiScale : 0.0f);
    const float lockW = logi.route.locked ? (22.0f * uiScale) : 0.0f;
    const float etaW =
        cue.etaStr.empty()
            ? 0.0f
            : fSmall->CalcTextSizeA(microSz, 90.0f * uiScale, 0.0f, cue.etaStr.c_str()).x +
                  8.0f * uiScale;
    const float distTextW =
        cue.distStr.empty() ? 0.0f : MeasureOdometerTextWidth(fBold, szReg, cue.distStr.c_str());
    const float distW = cue.distStr.empty() ? 0.0f : (distTextW + etaW + 22.0f * uiScale);

    const float desiredW = padX * 2.0f + leftW + verbBoxW + 10.0f * uiScale + zoneW + spriteW +
                           cntW + distW + lockW + 16.0f * uiScale;
    const float targetW = std::clamp(desiredW, 270.0f * uiScale, maxPillW);
    if (!csState.pillWidthOla.initialized || csState.pillW <= 1.0f || dt <= 0.001f ||
        targetW > csState.pillWidthOla.Value() + 20.0f) {
        csState.pillWidthOla.Snap(targetW);
    } else {
        csState.pillWidthOla.SetTarget(targetW, 0.26f);
        csState.pillWidthOla.Advance(dt);
    }
    csState.pillW = csState.pillWidthOla.Value();
    const float pillW = csState.pillW;
    const ImVec2 pmin(cx - pillW * 0.5f, y);
    const ImVec2 pmax(cx + pillW * 0.5f, y + pillH);
    const float accentBoost = 0.88f + 0.12f * (csState.stopPulse / 0.65f);
    const ImU32 effAccent = ScaleAlpha(cue.accentCol, accentBoost);

    DrawChamferedPanel(
        dl, pmin, pmax,
        ChamferSpec{4.0f * uiScale, 14.0f * uiScale, 4.0f * uiScale, 14.0f * uiScale},
        PanelMaterial::Carbon, 1.0f, effAccent, true, blurTex, atlasTex, layout.DisplaySize(), true,
        true);

    const bool swapping = (csState.stopSwapSec < 0.30f && !csState.prevZoneStr.empty());
    if (swapping) {
        DrawShimmerSweep(dl, pmin, pmax, csState.stopSwapSec / 0.30f, effAccent, 0.22f);
    }

    float cursorX = pmin.x + padX;
    const float midY = pmin.y + pillH * 0.5f - (showMultiPips ? 1.0f : 0.0f);

    if (cue.isOffMap) {
        DrawIconPortal(dl, ImVec2(cursorX + 10.0f * uiScale, midY), 8.0f * uiScale, cue.accentCol,
                       theme, atlasTex);
        cursorX += 26.0f * uiScale;
    } else {
        const ImVec2 b0(cursorX, pmin.y + 6.0f * uiScale);
        const ImVec2 b1(cursorX + 26.0f * uiScale, pmax.y - 6.0f * uiScale);
        DrawSkewedRibbon(dl, b0, b1, 4.5f * uiScale, theme.ribbonArrowTop, theme.ribbonArrowBot,
                         ScaleAlpha(cue.accentCol, 0.48f), atlasTex,
                         ScaleAlpha(cue.accentCol, 0.15f));
        if (cue.activeStopKey != csState.arrowStopKey || dt <= 0.001f) {
            csState.smoothArrowRad = cue.fallbackAngle;
            csState.arrowStopKey = cue.activeStopKey;
        } else {
            const float aDiff = std::remainder(cue.fallbackAngle - csState.smoothArrowRad, kTwoPi);
            csState.smoothArrowRad =
                std::remainder(csState.smoothArrowRad + aDiff * ExpSmoothAlpha(dt, 14.0f), kTwoPi);
        }
        const float waitPulse =
            !gs.valid ? (0.48f + 0.52f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.8f))
                      : 1.0f;
        DrawBearingArrow(dl, ImVec2((b0.x + b1.x) * 0.5f, midY), 6.5f * uiScale,
                         csState.smoothArrowRad,
                         ScaleAlpha(cue.isArriving ? theme.emerald : cue.accentCol, waitPulse),
                         theme);
        cursorX = b1.x + 10.0f * uiScale;
    }

    // Right reserved space (Distance + ETA + Padlock)
    float rightX = pmax.x - padX;
    if (logi.route.locked) {
        rightX -= 17.0f * uiScale;
        DrawIconLock(dl, ImVec2(rightX + 7.5f * uiScale, midY), 7.2f * uiScale, theme.warn,
                     atlasTex);
        rightX -= 8.0f * uiScale;
    }
    if (!cue.etaStr.empty()) {
        const ImVec2 es = fSmall->CalcTextSizeA(microSz, 90.0f * uiScale, 0.0f, cue.etaStr.c_str());
        rightX -= es.x;
        dl->AddText(fBold, microSz, ImVec2(rightX, midY - es.y * 0.5f),
                    cue.isArriving ? theme.emerald : theme.textMuted, cue.etaStr.c_str());
        rightX -= 7.0f * uiScale;
    }
    if (!cue.distStr.empty()) {
        const ImVec2 ds = fBold->CalcTextSizeA(szReg, 100.0f * uiScale, 0.0f, cue.distStr.c_str());
        const float dw = std::max(ds.x, distTextW);
        rightX -= dw;
        DrawOdometerText(dl, fBold, szReg, ImVec2(rightX, midY - ds.y * 0.5f),
                         cue.isArriving ? theme.emerald : theme.textPrimary, cue.distStr.c_str(),
                         csState.distOdo, true);
        rightX -= 11.0f * uiScale;
        dl->AddLine(ImVec2(rightX, pmin.y + 8.0f * uiScale),
                    ImVec2(rightX, pmax.y - 8.0f * uiScale), theme.divider, 1.0f);
        rightX -= 10.0f * uiScale;
    }

    // Center verb ribbon + destination + cargo sprite + count
    const ImVec2 vs = fBold->CalcTextSizeA(microSz, 210.0f * uiScale, 0.0f, cue.verbStr.c_str());
    const ImVec2 v0(cursorX, midY - (microSz + 7.0f * uiScale) * 0.5f);
    const ImVec2 v1(cursorX + verbBoxW, midY + (microSz + 7.0f * uiScale) * 0.5f);
    DrawSkewedRibbon(dl, v0, v1, 4.5f * uiScale, ScaleAlpha(cue.accentCol, 0.28f),
                     ScaleAlpha(cue.accentCol, 0.16f), ScaleAlpha(cue.accentCol, 0.58f), atlasTex,
                     ScaleAlpha(cue.accentCol, 0.14f));
    dl->AddText(fBold, microSz, ImVec2(v0.x + (verbBoxW - vs.x) * 0.5f, midY - vs.y * 0.5f),
                cue.accentCol, cue.verbStr.c_str());
    cursorX = v1.x + 10.0f * uiScale;

    const float availCenter = std::max(30.0f * uiScale, rightX - cursorX - spriteW - cntW);
    const std::string fitZone = FitText(fBold, szReg, cue.zoneStr, availCenter);
    const ImVec2 fzs = fBold->CalcTextSizeA(szReg, 400.0f * uiScale, 0.0f, fitZone.c_str());
    if (swapping) {
        const float swapEase = hud_motion::EaseOutCubic(csState.stopSwapSec / 0.30f);
        const float travel = std::min(szReg * 0.85f, 18.0f * uiScale);
        const std::string fitPrev = FitText(fBold, szReg, csState.prevZoneStr, availCenter);
        const ImVec2 pzs = fBold->CalcTextSizeA(szReg, 400.0f * uiScale, 0.0f, fitPrev.c_str());
        dl->PushClipRect(ImVec2(cursorX - 2.0f, pmin.y + 4.0f),
                         ImVec2(cursorX + availCenter + 2.0f, pmax.y - 4.0f), true);
        DrawShadowText(dl, fBold, szReg, ImVec2(cursorX, midY - pzs.y * 0.5f - swapEase * travel),
                       ScaleAlpha(theme.textMuted, 1.0f - swapEase), fitPrev.c_str(), theme);
        DrawShadowText(dl, fBold, szReg,
                       ImVec2(cursorX, midY - fzs.y * 0.5f + (1.0f - swapEase) * travel),
                       ScaleAlpha(theme.textPrimary, swapEase), fitZone.c_str(), theme);
        dl->PopClipRect();
    } else {
        DrawShadowText(dl, fBold, szReg, ImVec2(cursorX, midY - fzs.y * 0.5f), theme.textPrimary,
                       fitZone.c_str(), theme);
    }
    cursorX += fzs.x + 10.0f * uiScale;

    if (cue.hasSprite && cursorX + 32.0f * uiScale <= rightX) {
        const float spW = 32.0f * uiScale;
        const float spH = 28.0f * uiScale;
        if (atlasTex) {
            DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                            ImVec2(cursorX - 4.0f, midY - spH * 0.65f),
                            ImVec2(cursorX + spW + 4.0f, midY + spH * 0.65f),
                            ScaleAlpha(cue.accentCol, 0.22f));
        }
        DrawCargoSprite(dl, cue.spriteKind, ImVec2(cursorX, midY - spH * 0.5f),
                        ImVec2(cursorX + spW, midY + spH * 0.5f), 1.0f, atlasTex);
        cursorX += spW + 6.0f * uiScale;
    }
    if (!cue.cargoCountStr.empty() && cursorX + 18.0f * uiScale <= rightX) {
        if (!cue.hasSprite) {
            dl->AddLine(ImVec2(cursorX - 2.0f * uiScale, midY - 6.0f * uiScale),
                        ImVec2(cursorX - 2.0f * uiScale, midY + 6.0f * uiScale),
                        ScaleAlpha(theme.borderStrong, 0.75f), 1.0f);
            cursorX += 8.0f * uiScale;
        }
        const std::string fitCnt = FitText(fBold, szSmall, cue.cargoCountStr, rightX - cursorX);
        const ImVec2 fcs = fBold->CalcTextSizeA(szSmall, 340.0f * uiScale, 0.0f, fitCnt.c_str());
        dl->AddText(fBold, szSmall, ImVec2(cursorX, midY - fcs.y * 0.5f), theme.textSecondary,
                    fitCnt.c_str());
    }

    if (showMultiPips) {
        const float pipPulse =
            1.0f + 0.14f * std::sin(static_cast<float>(ImGui::GetTime()) * 4.5f) +
            0.12f * (csState.stopPulse / 0.65f);
        DrawMultiStopPips(dl, ImVec2(pmax.x - 16.0f * uiScale, pmax.y - 3.6f),
                          static_cast<int>(logi.route.stops.size()), logi.route.activeStopIndex,
                          theme.emerald, cue.accentCol, pipPulse);
    }

    return pmax.y + 6.0f * uiScale;
}

float DrawCompassAlertStrips(ImDrawList* dl, float y, const GameState& gs, const SaveState& save,
                             const Config& cfg, const MapLogistics& logi, ImFont* fBold,
                             float microSz, ImTextureID blurTex, ImTextureID atlasTex,
                             const UiContext& ctx, const DroppedCargoAlert* droppedCargo,
                             const CoPilotAdvisoryBundle* advisories = nullptr) {
    const UiThemeColors& theme = ctx.theme;
    const UiLayoutMetrics& layout = ctx.layout;
    const float uiScale = layout.uiScale;
    const float cx = layout.safeCenterX;
    const bool metric = save.metricSystem;

    int drawnAlertCount = 0;
    constexpr int kMaxAlerts = 2;
    auto drawAlertPill = [&](const std::string& msg, ImU32 col, bool withArrow, float ang) {
        if (drawnAlertCount >= kMaxAlerts) return;
        ++drawnAlertCount;
        const float asz = microSz;
        const ImVec2 ts = fBold->CalcTextSizeA(asz, 460.0f * uiScale, 0.0f, msg.c_str());
        const float aw = ts.x + (withArrow ? 42.0f : 26.0f) * uiScale;
        const float ah = asz + 9.0f * uiScale;
        const ImVec2 amin(cx - aw * 0.5f, y);
        const ImVec2 amax(cx + aw * 0.5f, y + ah);
        DrawChamferedPanel(
            dl, amin, amax,
            ChamferSpec{3.0f * uiScale, 10.0f * uiScale, 3.0f * uiScale, 10.0f * uiScale},
            PanelMaterial::Carbon, 1.0f, col, true, blurTex, atlasTex, layout.DisplaySize(), false,
            true);
        float tx = amin.x + 14.0f * uiScale;
        if (withArrow) {
            DrawBearingArrow(dl, ImVec2(amin.x + 18.0f * uiScale, amin.y + ah * 0.5f),
                             5.4f * uiScale, ang, col, theme);
            tx += 17.0f * uiScale;
        }
        const ImU32 textCol = (col == theme.danger) ? theme.dangerTextBright : col;
        dl->AddText(fBold, asz, ImVec2(tx, amin.y + (ah - ts.y) * 0.5f), textCol, msg.c_str());
        y = amax.y + 4.0f * uiScale;
    };

    if (droppedCargo && droppedCargo->active && gs.valid) {
        const float dropAng =
            RelativeBearingRad(gs, cfg, droppedCargo->worldX - gs.position.x,
                               droppedCargo->worldZ - gs.position.z);
        std::string dmsg = "CARGO DROPPED · " + Shorten(droppedCargo->cargoName, 20);
        if (droppedCargo->lostCount > 1) {
            dmsg += " x" + std::to_string(droppedCargo->lostCount);
        }
        dmsg += " · " + FormatDistCompact(droppedCargo->distMeters, metric);
        drawAlertPill(dmsg, theme.danger, true, dropAng);
    }
    if (logi.route.isOffRoute && gs.valid) {
        const float backAng =
            RelativeBearingRad(gs, cfg, logi.route.backToRouteX - gs.position.x,
                               logi.route.backToRouteZ - gs.position.z);
        drawAlertPill(
            "OFF ROUTE · " + FormatDistCompact(logi.route.offRouteMeters, metric) + " back to road",
            theme.warn, true, backAng);
    }
    if (logi.tracked.lockedContractMismatch && !logi.tracked.lockedContractTitle.empty()) {
        drawAlertPill("LOCKED ON: " + Shorten(logi.tracked.lockedContractTitle, 26) +
                          " · Alt+L unlock",
                      theme.warn, false, 0.0f);
    }
    if (logi.route.lowFuelForRoute) {
        std::string fmsg = "LOW FUEL FOR ROUTE";
        if (logi.hasNearestFuel) {
            const std::string src =
                logi.nearestFuelLabel.empty() ? std::string("Fuel") : Shorten(logi.nearestFuelLabel, 18);
            fmsg += " · " + src + " " + FormatDistCompact(logi.nearestFuelDist, metric);
        }
        drawAlertPill(fmsg, theme.danger, logi.hasNearestFuel, logi.nearestFuelAngle);
    }
    const bool showAfterDrop =
        gs.valid && logi.afterDrop.valid && logi.afterDrop.dropDistMeters <= 95.0f &&
        !logi.afterDrop.summary.empty();
    if (showAfterDrop) {
        std::string adMsg = "AFTER DROP · " + logi.afterDrop.summary;
        if (logi.afterDrop.hasNextPos && logi.afterDrop.distFromDropMeters > 15.0f) {
            adMsg += " · " + FormatDistCompact(logi.afterDrop.distFromDropMeters, metric);
        }
        drawAlertPill(adMsg, logi.afterDrop.isNextStage ? theme.amber : theme.cyan,
                      logi.afterDrop.hasNextPos, logi.afterDrop.nextRelAngle);
    }
    if (logi.tracked.readyNow && !showAfterDrop) {
        const std::string dest =
            logi.tracked.readyZoneName.empty() ? logi.tracked.targetZoneName : logi.tracked.readyZoneName;
        std::string rmsg = "READY TO DELIVER";
        if (!dest.empty()) rmsg += " -> " + dest;
        drawAlertPill(rmsg, theme.emerald, false, 0.0f);
    }
    if (advisories) {
        if (advisories->recovery.active &&
            (advisories->recovery.need == RecoveryAdvice::NeedKind::Submerged ||
             advisories->recovery.need == RecoveryAdvice::NeedKind::Repair ||
             (!logi.route.lowFuelForRoute &&
              advisories->recovery.severity == RecoveryAdvice::Severity::Critical))) {
            std::string rmsg = advisories->recovery.reason;
            if (!advisories->recovery.targetName.empty()) {
                rmsg += " · " + Shorten(advisories->recovery.targetName, 18) + " " +
                        FormatDistCompact(advisories->recovery.roadDistMeters, metric);
            }
            const ImU32 rcol =
                advisories->recovery.severity == RecoveryAdvice::Severity::Critical ? theme.danger
                                                                                    : theme.warn;
            drawAlertPill(rmsg, rcol, !advisories->recovery.targetName.empty(),
                          advisories->recovery.relAngleRad);
        }
        if (advisories->bridgeFirst.active && !advisories->bridgeFirst.headline.empty()) {
            std::string bmsg = advisories->bridgeFirst.headline;
            if (advisories->bridgeFirst.questUnblocked && cfg.hotkeyBundleBridge > 0) {
                bmsg += " · " + FormatAltChordName(cfg.hotkeyBundleBridge);
            }
            const float bAng =
                gs.valid ? RelativeBearingRad(gs, cfg,
                                              advisories->bridgeFirst.blockerX - gs.position.x,
                                              advisories->bridgeFirst.blockerZ - gs.position.z)
                         : 0.0f;
            drawAlertPill(bmsg, theme.amber, gs.valid, bAng);
        }
        if (cfg.showRouteHazards && advisories->routeHazards.valid &&
            !advisories->routeHazards.hazards.empty() &&
            advisories->routeHazards.nearestHazardMeters >= 0.0f &&
            advisories->routeHazards.nearestHazardMeters <= 320.0f &&
            !advisories->routeHazards.prepTag.empty()) {
            std::string hmsg = advisories->routeHazards.prepTag;
            if (!advisories->routeHazards.adviceBadge.empty()) {
                hmsg += " · " + advisories->routeHazards.adviceBadge;
            }
            ImU32 hcol = theme.warn;
            switch (advisories->routeHazards.nearestKind) {
                case HazardKind::DeepWater: hcol = theme.danger; break;
                case HazardKind::SteepSlope: hcol = theme.amber; break;
                case HazardKind::HeavySnow: hcol = theme.cyan; break;
                case HazardKind::DeepMud: hcol = theme.warn; break;
            }
            drawAlertPill(hmsg, hcol, false, 0.0f);
        }
    }
    if (gs.valid) {
        const bool closeUpg = logi.hasNearbyUpgrade && logi.nearbyUpgradeDist <= 180.0f;
        const bool closeWp = logi.hasNearbyWatchpoint && logi.nearbyWatchpointDist <= 180.0f;
        if (closeUpg && (!closeWp || logi.nearbyUpgradeDist <= logi.nearbyWatchpointDist)) {
            drawAlertPill("UPGRADE NEARBY · " + FormatDistCompact(logi.nearbyUpgradeDist, metric),
                          theme.violet, true, logi.nearbyUpgradeAngle);
        } else if (closeWp) {
            drawAlertPill(
                "WATCHTOWER NEARBY · " + FormatDistCompact(logi.nearbyWatchpointDist, metric),
                theme.cyan, true, logi.nearbyWatchpointAngle);
        }
    }
    return y;
}

}  // namespace

float DrawHorizonCompassBar(ImDrawList* dl, const GameState& gs, const SaveState& save,
                            const Config& cfg, const LevelInfo* level, const MapLogistics& logi,
                            const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                            bool showStatus, bool showQuest, HudRuntimeState& state,
                            const UiContext& ctx, const DroppedCargoAlert* droppedCargo,
                            const RouteSurfaceProfile* activeSurfProf,
                            const CoPilotAdvisoryBundle* advisories) {
    if (!showStatus && !showQuest) return 0.0f;

    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const float uiScale = ctx.layout.uiScale;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szReg = ctx.layout.ScaleFont(fReg->FontSize > 0 ? fReg->FontSize : 22.0f);
    const float szSmall = ctx.layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);
    const float microSz = std::max(16.0f * uiScale, szSmall - 2.5f * uiScale);

    float y = std::max(28.0f * uiScale, cfg.topClearance * uiScale);

    if (gs.valid && (showStatus || showQuest)) {
        y = DrawCompassTape(dl, y, gs, cfg, level, logi, fBold, fSmall, szSmall, microSz, dt,
                            state.compass, ctx, droppedCargo);
    }

    if (showQuest) {
        const CoDriverCue cue =
            ResolveCoDriverCue(gs, save, level, logi, dt, state.compass, ctx.theme, activeSurfProf);
        y = DrawCoDriverPill(dl, y, gs, level, logi, cue, fBold, fSmall, szReg, szSmall, microSz,
                             dt, blurTex, atlasTex, state.compass, ctx);
        y = DrawCompassAlertStrips(dl, y, gs, save, cfg, logi, fBold, microSz, blurTex, atlasTex,
                                   ctx, droppedCargo, advisories);
    }

    return y;
}

}  // namespace ui_internal

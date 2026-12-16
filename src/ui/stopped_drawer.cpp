// SPDX-License-Identifier: MIT
// Top-left minimalist stopped dispatch sheet with modular section renderers.
#include "internal.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace ui_internal {

namespace {

using ui_art::ChamferSpec;
using ui_art::ClassifyCargoVisual;
using ui_art::DrawAtlasSprite;
using ui_art::DrawCargoSprite;
using ui_art::DrawChamferedPanel;
using ui_art::DrawIconTowTruck;
using ui_art::DrawIconWarehouse;
using ui_art::DrawSkewedRibbon;
using ui_art::DrawSlotDots;
using ui_art::HudSprite;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;

struct DrawerLayout {
    float x = 0.0f;
    float topY = 0.0f;
    float width = 382.0f;
    float maxY = 0.0f;
    float pad = 12.0f;
    float lx = 0.0f;
    float rx = 0.0f;
    float uiScale = 1.0f;
    float ease = 1.0f;
    float openTimeSec = 1.0f;
    float titleSz = 18.0f;
    float subSz = 16.5f;
    bool metric = true;

    float RowProg(size_t idx) const noexcept {
        if (openTimeSec <= 0.001f) return 1.0f;
        return hud_motion::StaggerProgress(openTimeSec, idx, 0.055f, 0.18f);
    }
};

void DrawDrawerDispatchSection(ImDrawList* dl, float& cy, const DrawerLayout& d,
                               const SaveState& save, const MapLogistics& logi, ImFont* fBold,
                               ImFont* fSmall, ImTextureID atlasTex, const UiThemeColors& theme) {
    const bool haveNearby = !logi.nearbyItems.empty();
    if (logi.quickWins.empty() && !haveNearby) return;

    const bool useQW = !logi.quickWins.empty();
    const bool haulingMode = (logi.route.routeMode == RouteMode::Hauling);
    const ImU32 hdrAccent = haulingMode ? theme.cyan : theme.amber;
    std::string hdrStr;
    if (logi.onboardHold) {
        hdrStr = haulingMode ? "BULK HAUL · DELIVER" : "ONBOARD DELIVERIES";
    } else if (haulingMode) {
        hdrStr = !logi.route.bulkHubName.empty()
                     ? ("BULK HAUL · " + logi.route.bulkHubName)
                     : "BULK HAULING";
    } else {
        hdrStr = useQW ? "EN-ROUTE DISPATCH" : "OPEN NEARBY";
    }

    DrawSkewedRibbon(dl, ImVec2(d.lx, cy + 3.0f * d.uiScale),
                     ImVec2(d.lx + 9.0f * d.uiScale, cy + d.subSz - 2.0f), 2.5f * d.uiScale,
                     ScaleAlpha(hdrAccent, d.ease),
                     ScaleAlpha(haulingMode ? theme.slateBlue : theme.ribbonGoldBot, d.ease), 0);
    const ImVec2 hks = fSmall->CalcTextSizeA(d.subSz, 100.0f * d.uiScale, 0.0f, "ALT+1-4");
    const float hdrMaxW = std::max(60.0f * d.uiScale, d.rx - hks.x - 28.0f * d.uiScale - d.lx);
    const std::string fitHdr = FitText(fBold, d.subSz, hdrStr, hdrMaxW);
    dl->AddText(fBold, d.subSz, ImVec2(d.lx + 14.0f * d.uiScale, cy),
                ScaleAlpha(hdrAccent, d.ease), fitHdr.c_str());
    const ImVec2 hsz = fBold->CalcTextSizeA(d.subSz, hdrMaxW, 0.0f, fitHdr.c_str());
    dl->AddText(fSmall, d.subSz,
                ImVec2(d.rx - hks.x - 10.0f * d.uiScale, cy + (hsz.y - hks.y) * 0.5f),
                ScaleAlpha(theme.textMuted, d.ease), "ALT+1-4");
    cy += d.subSz + 7.0f * d.uiScale;

    if (save.cargoTelemetryRead && !save.cargoTelemetryValid && useQW &&
        cy + d.subSz + 6.0f * d.uiScale < d.maxY - 28.0f * d.uiScale) {
        dl->AddText(fSmall, d.subSz, ImVec2(d.lx, cy), ScaleAlpha(theme.warn, d.ease),
                    "Cargo telemetry N/A · F6 probe");
        cy += d.subSz + 5.0f * d.uiScale;
    }

    // Explicit WHY banner whenever the active stop is a Gateway or tracked quest is off-map
    {
        const RouteStop* activeStop =
            (logi.route.active && logi.route.activeStopIndex >= 0 &&
             logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size()))
                ? &logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)]
                : nullptr;
        std::string whyLine;
        ImU32 whyCol = theme.warn;
        if (activeStop && activeStop->isGateway) {
            const bool hasCargo = !activeStop->items.empty() && !activeStop->items[0].cargoId.empty();
            whyCol = hasCargo ? theme.slateBlue : theme.warn;
            whyLine = !activeStop->reason.empty()
                          ? ("GATEWAY · " + activeStop->reason)
                          : ("GATEWAY -> " + activeStop->zoneName);
        } else if (logi.tracked.hasTracked && !logi.tracked.onCurrentMap &&
                   !logi.tracked.mapName.empty()) {
            whyCol = theme.amber;
            whyLine = "Off-map tracked: " + logi.tracked.title + " (" + logi.tracked.mapName + ")";
        }
        const float whySz = std::max(13.5f * d.uiScale, d.subSz - 1.5f * d.uiScale);
        if (!whyLine.empty() && cy + whySz + 10.0f * d.uiScale < d.maxY - 40.0f * d.uiScale) {
            const ImVec2 b0(d.lx, cy);
            const ImVec2 b1(d.rx, cy + whySz + 6.0f * d.uiScale);
            dl->AddRectFilled(b0, b1, ScaleAlpha(whyCol, 0.14f * d.ease), 2.5f);
            dl->AddRectFilled(b0, ImVec2(b0.x + 3.0f * d.uiScale, b1.y),
                              ScaleAlpha(whyCol, 0.85f * d.ease), 1.0f);
            dl->AddText(fSmall, whySz, ImVec2(b0.x + 7.0f * d.uiScale, cy + 3.0f * d.uiScale),
                        ScaleAlpha(whyCol, 0.96f * d.ease),
                        FitText(fSmall, whySz, whyLine, (b1.x - b0.x) - 10.0f * d.uiScale).c_str());
            cy = b1.y + 5.0f * d.uiScale;
        }
    }

    // Compact "Why this load?" 1-2 line receipt when in Bulk Hauling mode
    if (haulingMode && !logi.onboardHold && logi.loadPlan.valid && !logi.loadPlan.items.empty()) {
        const float recSz = std::max(13.5f * d.uiScale, d.subSz - 1.5f * d.uiScale);
        const size_t maxRec = std::min<size_t>(logi.loadPlan.items.size(), 2);
        for (size_t ri = 0; ri < maxRec; ++ri) {
            if (cy + recSz + 4.0f * d.uiScale > d.maxY - 56.0f * d.uiScale) break;
            const LoadPlanItem& li = logi.loadPlan.items[ri];
            std::string line = li.cargoName + " x" + std::to_string(li.take);
            if (!li.allocations.empty()) {
                line += " -> ";
                const size_t maxAl = std::min<size_t>(li.allocations.size(), 2);
                for (size_t ai = 0; ai < maxAl; ++ai) {
                    if (ai > 0) line += " · ";
                    line += li.allocations[ai].dropoffZoneName + " x" +
                            std::to_string(li.allocations[ai].count);
                }
                if (li.allocations.size() > maxAl) {
                    line += " +" + std::to_string(li.allocations.size() - maxAl);
                }
            }
            dl->AddText(fSmall, recSz, ImVec2(d.lx + 2.0f * d.uiScale, cy),
                        ScaleAlpha(li.forLater ? theme.amber : theme.cyan, 0.92f * d.ease),
                        FitText(fSmall, recSz, line, d.rx - d.lx - 4.0f * d.uiScale).c_str());
            cy += recSz + 3.0f * d.uiScale;
        }
        cy += 2.0f * d.uiScale;
    }

    if (useQW) {
        const size_t n = std::min<size_t>(logi.quickWins.size(), 4);
        for (size_t i = 0; i < n; ++i) {
            const float rowH = d.titleSz + d.subSz + 13.0f * d.uiScale;
            if (cy + rowH > d.maxY - 32.0f * d.uiScale) break;
            const float rProg = d.RowProg(i);
            const float rA = d.ease * rProg;
            const float rowOffX = -(1.0f - rProg) * 8.0f * d.uiScale;
            const TripSuggestion& qw = logi.quickWins[i];
            const ImU32 bcol =
                ScaleAlpha(qw.selected ? theme.emerald : TripBadgeColor(qw.badge, theme), rA);

            DrawHairline(dl, d.lx, d.rx, cy, theme, rA);
            if (qw.selected || i == 0) {
                const ImU32 glowCol = qw.selected ? bcol : ScaleAlpha(bcol, 0.45f);
                if (atlasTex) {
                    DrawAtlasSprite(dl, atlasTex, HudSprite::LeftAccentGlow,
                                    ImVec2(d.x + 1.0f, cy + 1.0f),
                                    ImVec2(d.x + d.width * 0.65f, cy + rowH),
                                    ScaleAlpha(glowCol, (qw.selected ? 0.34f : 0.20f) * rA));
                } else {
                    dl->AddRectFilled(ImVec2(d.x + 1.0f, cy + 1.0f),
                                      ImVec2(d.x + d.width - 1.0f, cy + rowH),
                                      ScaleAlpha(glowCol, 0.10f * rA));
                }
                dl->AddRectFilled(ImVec2(d.x + 1.0f, cy + 2.0f),
                                  ImVec2(d.x + 4.0f, cy + rowH - 2.0f), glowCol, 0.5f);
            }

            const float inY = cy + 5.0f * d.uiScale;
            char kbuf[8];
            std::snprintf(kbuf, sizeof(kbuf), "%d", qw.rank);
            const ImVec2 rb0(d.lx + 2.0f + rowOffX, inY + 1.0f);
            const ImVec2 rb1(d.lx + 19.0f * d.uiScale + rowOffX, inY + d.titleSz);
            DrawSkewedRibbon(
                dl, rb0, rb1, 2.5f * d.uiScale,
                qw.selected ? ScaleAlpha(bcol, 0.32f * rA) : ScaleAlpha(theme.ribbonRankTop, rA),
                qw.selected ? ScaleAlpha(bcol, 0.18f * rA) : ScaleAlpha(theme.ribbonRankBot, rA),
                qw.selected ? ScaleAlpha(bcol, 0.68f * rA) : ScaleAlpha(theme.border, rA));
            const ImVec2 kts = fBold->CalcTextSizeA(d.subSz, 24.0f * d.uiScale, 0.0f, kbuf);
            dl->AddText(fBold, d.subSz,
                        ImVec2((rb0.x + rb1.x - kts.x) * 0.5f, (rb0.y + rb1.y - kts.y) * 0.5f),
                        qw.selected ? bcol : ScaleAlpha(theme.textSecondary, rA), kbuf);

            float tx = rb1.x + 8.0f * d.uiScale;
            const float titleMidY = inY + d.titleSz * 0.5f;
            if (qw.isVehicleRecovery) {
                DrawIconTowTruck(dl, ImVec2(tx + 10.0f * d.uiScale, titleMidY + 1.0f),
                                 9.0f * d.uiScale, bcol, atlasTex);
                tx += 26.0f * d.uiScale;
            } else if (qw.hasPickup && !qw.cargoId.empty()) {
                DrawCargoSprite(dl, ClassifyCargoVisual(qw.cargoId, qw.cargoName),
                                ImVec2(tx, inY - 2.0f),
                                ImVec2(tx + 28.0f * d.uiScale, inY + d.titleSz + 4.0f * d.uiScale),
                                rA, atlasTex);
                tx += 32.0f * d.uiScale;
            }

            const float dispM = qw.totalTripMeters > 0.0f ? qw.totalTripMeters : qw.dropoffDist;
            const std::string dstr = FormatDistCompact(dispM, d.metric);
            const ImVec2 ds = fBold->CalcTextSizeA(d.subSz, 80.0f * d.uiScale, 0.0f, dstr.c_str());
            dl->AddText(fBold, d.subSz, ImVec2(d.rx - ds.x, titleMidY - ds.y * 0.5f),
                        ScaleAlpha(theme.textSecondary, rA), dstr.c_str());

            dl->AddText(fBold, d.titleSz, ImVec2(tx, inY), ScaleAlpha(theme.textPrimary, rA),
                        FitText(fBold, d.titleSz, qw.questTitle,
                                std::max(24.0f * d.uiScale, d.rx - 8.0f * d.uiScale - ds.x - tx))
                            .c_str());

            std::string sub;
            if (qw.isVehicleRecovery) {
                if (!qw.pickupZoneName.empty() && !qw.dropoffZoneName.empty()) {
                    sub = qw.pickupZoneName + " -> " + qw.dropoffZoneName;
                } else if (!qw.actionHint.empty()) {
                    sub = qw.actionHint;
                } else {
                    sub = "Recover vehicle";
                }
            } else if (qw.isOnboardTopUp && !qw.actionHint.empty()) {
                sub = qw.actionHint;
            } else if (qw.hasPickup) {
                const std::string cName = qw.cargoName.empty() ? qw.actionHint : qw.cargoName;
                sub = cName;
                if (!qw.pickupZoneName.empty() &&
                    ui_art::LowerAscii(qw.pickupZoneName) != ui_art::LowerAscii(cName)) {
                    sub += " @ " + qw.pickupZoneName;
                }
                if (!qw.dropoffZoneName.empty()) {
                    sub += " -> " + qw.dropoffZoneName;
                }
            } else {
                sub = !qw.actionHint.empty() ? qw.actionHint : qw.dropoffZoneName;
            }

            const float subY = inY + d.titleSz + 3.0f * d.uiScale;
            const int visSlots = qw.hasLogs ? 0 : std::max(0, qw.slots);
            const float dotW =
                (visSlots > 0)
                    ? (DrawSlotDots(dl,
                                    ImVec2(d.rx - visSlots * 8.0f * d.uiScale,
                                           subY + 4.5f * d.uiScale),
                                    visSlots, ScaleAlpha(theme.textMuted, rA)) +
                       6.0f * d.uiScale)
                    : 0.0f;
            const float subX = rb1.x + 8.0f * d.uiScale;
            dl->AddText(fSmall, d.subSz, ImVec2(subX, subY),
                        ScaleAlpha(theme.textSecondary, 0.94f * rA),
                        FitText(fSmall, d.subSz, sub,
                                std::max(24.0f * d.uiScale, d.rx - dotW - subX))
                            .c_str());

            cy += rowH;
        }
    } else {
        const size_t n = std::min<size_t>(logi.nearbyItems.size(), 3);
        for (size_t i = 0; i < n; ++i) {
            const float rowH = d.titleSz + d.subSz + 10.0f * d.uiScale;
            if (cy + rowH > d.maxY - 32.0f * d.uiScale) break;
            const float rProg = d.RowProg(i);
            const float rA = d.ease * rProg;
            const float rowOffX = -(1.0f - rProg) * 8.0f * d.uiScale;
            const OpenPin& p = logi.nearbyItems[i];
            const ImU32 bcol = ScaleAlpha(
                p.sharesTrackedCargo ? theme.emerald : (p.onRoute ? theme.cyan : theme.textSecondary),
                rA);
            DrawHairline(dl, d.lx, d.rx, cy, theme, rA);
            dl->AddRectFilled(ImVec2(d.x + 1.0f, cy + 4.0f), ImVec2(d.x + 3.0f, cy + rowH - 4.0f),
                              bcol, 0.5f);

            const std::string dstr = FormatDistCompact(p.dist, d.metric);
            const ImVec2 ds = fBold->CalcTextSizeA(d.subSz, 80.0f * d.uiScale, 0.0f, dstr.c_str());
            dl->AddText(fBold, d.subSz, ImVec2(d.rx - ds.x, cy + 5.0f * d.uiScale),
                        ScaleAlpha(theme.textSecondary, rA), dstr.c_str());
            const float nx = d.lx + 4.0f * d.uiScale + rowOffX;
            dl->AddText(fBold, d.titleSz, ImVec2(nx, cy + 4.0f * d.uiScale),
                        ScaleAlpha(theme.textPrimary, rA),
                        FitText(fBold, d.titleSz, p.questTitle,
                                std::max(24.0f * d.uiScale, d.rx - 6.0f * d.uiScale - ds.x - nx))
                            .c_str());
            const std::string sub =
                p.cargos.empty() ? p.nonCargoSummary
                                 : (p.cargos[0].cargoName + " x" +
                                    std::to_string(p.cargos[0].remaining));
            dl->AddText(fSmall, d.subSz, ImVec2(nx, cy + 5.0f * d.uiScale + d.titleSz),
                        ScaleAlpha(theme.textMuted, rA),
                        FitText(fSmall, d.subSz, sub,
                                std::max(24.0f * d.uiScale, d.rx - nx - 6.0f * d.uiScale))
                            .c_str());
            cy += rowH;
        }
    }
    cy += 4.0f * d.uiScale;
}

void DrawDrawerQueuedStopsSection(ImDrawList* dl, float& cy, const DrawerLayout& d,
                                  const MapLogistics& logi, ImFont* fBold, ImFont* fSmall,
                                  HudRuntimeState& state, const UiThemeColors& theme) {
    const bool haveStops = logi.route.active && logi.route.stops.size() > 1;
    if (!haveStops || logi.route.activeStopIndex < 0 ||
        cy + d.subSz * 2.0f + 18.0f * d.uiScale >= d.maxY - 30.0f * d.uiScale) {
        return;
    }

    DrawHairline(dl, d.lx, d.rx, cy, theme, d.ease);
    cy += 6.0f * d.uiScale;
    std::string hdr = "NEXT STOPS";
    if (logi.route.hasBundled && logi.route.savedMeters >= 50.0f) {
        hdr += " · SAVED " + FormatDistCompact(logi.route.savedMeters, d.metric);
    }
    dl->AddText(fBold, d.subSz, ImVec2(d.lx, cy), ScaleAlpha(theme.emerald, d.ease), hdr.c_str());
    cy += d.subSz + 4.0f * d.uiScale;

    auto& pendingIdx = state.scratch.pendingStopIdx;
    pendingIdx.clear();
    for (size_t i = static_cast<size_t>(logi.route.activeStopIndex + 1);
         i < logi.route.stops.size(); ++i) {
        if (!logi.route.stops[i].completed) pendingIdx.push_back(i);
    }

    int shown = 0;
    const float spineX = d.lx + 7.0f * d.uiScale;
    const float firstNodeY = cy + d.subSz * 0.5f;
    float lastNodeY = firstNodeY;
    for (size_t i = 0; i < pendingIdx.size() && shown < 3;) {
        if (cy + d.subSz + 6.0f * d.uiScale > d.maxY - 30.0f * d.uiScale) break;
        const RouteStop& st = logi.route.stops[pendingIdx[i]];
        size_t j = i + 1;
        while (j < pendingIdx.size() && logi.route.stops[pendingIdx[j]].kind == st.kind &&
               logi.route.stops[pendingIdx[j]].zoneName == st.zoneName) {
            ++j;
        }
        const size_t groupCount = j - i;
        const ImU32 sc = ScaleAlpha(StopKindColor(st, theme), d.ease);
        const std::string dstr = FormatDistCompact(st.distFromPlayer, d.metric);
        const ImVec2 ds = fBold->CalcTextSizeA(d.subSz, 70.0f * d.uiScale, 0.0f, dstr.c_str());
        dl->AddText(fBold, d.subSz, ImVec2(d.rx - ds.x, cy), ScaleAlpha(theme.textMuted, d.ease),
                    dstr.c_str());

        const float ny = cy + d.subSz * 0.5f;
        if (shown > 0) {
            dl->AddLine(ImVec2(spineX, lastNodeY + 4.0f), ImVec2(spineX, ny - 4.0f),
                        ScaleAlpha(theme.borderStrong, 0.7f * d.ease), 1.3f);
        }
        dl->AddCircleFilled(ImVec2(spineX, ny), 3.6f * d.uiScale, sc, 10);
        lastNodeY = ny;

        std::string numTxt =
            (groupCount > 1) ? (std::to_string(st.stepNumber) + "-" +
                                std::to_string(logi.route.stops[pendingIdx[j - 1]].stepNumber))
                             : std::to_string(st.stepNumber);
        dl->AddText(fBold, d.subSz, ImVec2(d.lx + 15.0f * d.uiScale, cy), sc, numTxt.c_str());
        const float numW = fBold->CalcTextSizeA(d.subSz, 50.0f * d.uiScale, 0.0f, numTxt.c_str()).x;
        std::string line = st.isGateway
                               ? (std::string("GATEWAY  ") + st.zoneName +
                                  (!st.reason.empty() ? (" · " + st.reason) : std::string{}))
                               : (std::string(StopKindVerb(st)) + "  " + st.zoneName);
        if (groupCount > 1) line += " (" + std::to_string(groupCount) + "x)";
        const float lineX = d.lx + 15.0f * d.uiScale + numW + 8.0f * d.uiScale;
        dl->AddText(fSmall, d.subSz, ImVec2(lineX, cy), ScaleAlpha(theme.textSecondary, d.ease),
                    FitText(fSmall, d.subSz, line, d.rx - ds.x - lineX - 8.0f * d.uiScale).c_str());
        cy += d.subSz + 4.0f * d.uiScale;
        ++shown;
        i = j;
    }
    if (shown >= 2 && lastNodeY > firstNodeY + 6.0f) {
        const float pulseFrac = std::fmod(static_cast<float>(ImGui::GetTime()) * 0.65f, 1.0f);
        const float py = firstNodeY + (lastNodeY - firstNodeY) * pulseFrac;
        dl->AddCircleFilled(ImVec2(spineX, py), 5.2f * d.uiScale,
                            ScaleAlpha(theme.emerald, 0.24f * d.ease), 10);
        dl->AddCircleFilled(ImVec2(spineX, py), 2.6f * d.uiScale,
                            ScaleAlpha(theme.emerald, 0.88f * d.ease), 10);
    }
}

void DrawDrawerProximitySection(ImDrawList* dl, float& cy, const DrawerLayout& d,
                                const MapLogistics& logi, ImFont* fBold, ImFont* fSmall,
                                ImTextureID atlasTex, const UiThemeColors& theme) {
    if (logi.warehouseAlert.active &&
        cy + d.subSz * 2.2f + 16.0f * d.uiScale < d.maxY - 30.0f * d.uiScale) {
        DrawHairline(dl, d.lx, d.rx, cy, theme, d.ease);
        cy += 6.0f * d.uiScale;
        const WarehouseAlert& wa = logi.warehouseAlert;
        DrawIconWarehouse(dl, ImVec2(d.lx + 9.5f * d.uiScale, cy + d.subSz * 0.75f),
                          8.2f * d.uiScale, ScaleAlpha(theme.emerald, d.ease), atlasTex);
        const std::string whHdr = wa.zoneName + " (" + FormatDistCompact(wa.dist, d.metric) + ")";
        dl->AddText(fBold, d.subSz, ImVec2(d.lx + 24.0f * d.uiScale, cy),
                    ScaleAlpha(theme.emerald, d.ease),
                    FitText(fBold, d.subSz, whHdr, d.rx - (d.lx + 24.0f * d.uiScale)).c_str());
        cy += d.subSz + 3.0f * d.uiScale;
        std::string stocks;
        for (size_t i = 0; i < wa.suppliedCargoNames.size(); ++i) {
            if (i > 0) stocks += ", ";
            stocks += wa.suppliedCargoNames[i];
        }
        dl->AddText(fSmall, d.subSz, ImVec2(d.lx + 24.0f * d.uiScale, cy),
                    ScaleAlpha(theme.textSecondary, d.ease),
                    FitText(fSmall, d.subSz, stocks, d.rx - (d.lx + 24.0f * d.uiScale)).c_str());
        cy += d.subSz + 5.0f * d.uiScale;
    } else if (logi.gatewayAlert.active &&
               cy + d.subSz * 2.2f + 16.0f * d.uiScale < d.maxY - 30.0f * d.uiScale) {
        DrawHairline(dl, d.lx, d.rx, cy, theme, d.ease);
        cy += 6.0f * d.uiScale;
        const GatewayAlert& ga = logi.gatewayAlert;
        DrawIconPortal(dl, ImVec2(d.lx + 9.5f * d.uiScale, cy + d.subSz * 0.75f), 8.2f * d.uiScale,
                       ScaleAlpha(theme.slateBlue, d.ease), theme, atlasTex);
        const std::string gwHdr =
            "Gateway -> " + ga.destMapName + " (" + FormatDistCompact(ga.dist, d.metric) + ")";
        dl->AddText(fBold, d.subSz, ImVec2(d.lx + 24.0f * d.uiScale, cy),
                    ScaleAlpha(theme.slateBlue, d.ease),
                    FitText(fBold, d.subSz, gwHdr, d.rx - (d.lx + 24.0f * d.uiScale)).c_str());
        cy += d.subSz + 3.0f * d.uiScale;
        std::string needs;
        for (size_t i = 0; i < ga.needs.size() && i < 2; ++i) {
            if (i > 0) needs += " · ";
            needs += ga.needs[i].cargoName + " x" + std::to_string(ga.needs[i].totalNeeded);
            if (!ga.needs[i].viaDeeperMapName.empty()) {
                needs += " (for " + ga.needs[i].viaDeeperMapName + ")";
            } else {
                needs += ga.needs[i].availableHere ? " (here)" : " (other)";
            }
        }
        dl->AddText(fSmall, d.subSz, ImVec2(d.lx + 24.0f * d.uiScale, cy),
                    ScaleAlpha(theme.textSecondary, d.ease),
                    FitText(fSmall, d.subSz, needs, d.rx - (d.lx + 24.0f * d.uiScale)).c_str());
        cy += d.subSz + 5.0f * d.uiScale;
    }
}

void DrawDrawerKeycapFooter(ImDrawList* dl, float& cy, const DrawerLayout& d, const Config& cfg,
                            const MapLogistics& logi, const RoutePlannerState* planner,
                            ImFont* fBold, ImFont* fSmall, const UiThemeColors& theme) {
    DrawHairline(dl, d.lx, d.rx, cy + 2.0f * d.uiScale, theme, d.ease);
    cy += 8.0f * d.uiScale;
    const bool autoOn = (planner != nullptr && planner->autoBundle);
    const bool lockOn = (planner != nullptr && planner->locked) || logi.route.locked;
    const bool overOn = (planner != nullptr && planner->allowOverpack);
    const bool haulOn =
        (planner != nullptr ? planner->routeMode : logi.route.routeMode) == RouteMode::Hauling;
    const std::string modeCap = "ALT+" + FormatVirtualKeyName(cfg.hotkeyCycleRouteMode);
    const std::string boardCap = FormatVirtualKeyName(cfg.hotkeyToggleBoard);
    struct KeyHint {
        const char* cap;
        const char* act;
        ImU32 activeCol;
    };
    const KeyHint kHints[5] = {
        {modeCap.c_str(), haulOn ? "Haul" : "Mode", haulOn ? theme.cyan : 0},
        {"ALT+A", "Auto", autoOn ? theme.emerald : 0},
        {"ALT+L", "Lock", lockOn ? theme.amber : 0},
        {"ALT+O", "Over", overOn ? theme.warn : 0},
        {boardCap.c_str(), "Board", 0},
    };
    float kx = d.lx;
    const float keySz = std::max(12.5f * d.uiScale, d.subSz - 3.0f * d.uiScale);
    const float capH = keySz + 5.0f * d.uiScale;
    const float footMidY = cy + capH * 0.5f;
    for (int hi = 0; hi < 5; ++hi) {
        const KeyHint& kh = kHints[hi];
        const ImU32 keyCol =
            kh.activeCol ? ScaleAlpha(kh.activeCol, d.ease) : ScaleAlpha(theme.textPrimary, d.ease);
        const ImU32 actCol =
            kh.activeCol ? ScaleAlpha(kh.activeCol, d.ease) : ScaleAlpha(theme.textMuted, d.ease);
        const ImVec2 kSz = fBold->CalcTextSizeA(keySz, 80.0f * d.uiScale, 0.0f, kh.cap);
        const ImVec2 aSz = fSmall->CalcTextSizeA(keySz, 80.0f * d.uiScale, 0.0f, kh.act);
        const float capW = kSz.x + 5.0f * d.uiScale;
        if (kx + capW + aSz.x + 2.0f * d.uiScale > d.rx + 2.0f) break;
        const ImVec2 c0(kx, cy);
        const ImVec2 c1(kx + capW, cy + capH);
        dl->AddRectFilled(c0, c1,
                          kh.activeCol ? ScaleAlpha(kh.activeCol, 0.18f * d.ease)
                                       : ScaleAlpha(theme.bgKeycap, d.ease),
                          2.0f);
        dl->AddRect(c0, c1,
                    kh.activeCol ? ScaleAlpha(kh.activeCol, 0.68f * d.ease)
                                 : ScaleAlpha(theme.border, d.ease),
                    2.0f, 0, 1.0f);
        dl->AddText(fBold, keySz, ImVec2(c0.x + 2.5f * d.uiScale, footMidY - kSz.y * 0.5f), keyCol,
                    kh.cap);
        kx += capW + 2.5f * d.uiScale;
        dl->AddText(fSmall, keySz, ImVec2(kx, footMidY - aSz.y * 0.5f), actCol, kh.act);
        kx += aSz.x + 4.5f * d.uiScale;
    }
    cy += capH + d.pad;
}

}  // namespace

void DrawStoppedDrawer(ImDrawList* dl, float anim, float openTimeSec, const SaveState& save,
                       const Config& cfg, const MapLogistics& logi, const UiFonts& fonts,
                       ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                       HudRuntimeState& state, const UiContext& ctx,
                       const RoutePlannerState* planner) {
    if (anim <= 0.02f) return;
    const bool haveWh = logi.warehouseAlert.active;
    const bool haveGw = logi.gatewayAlert.active;
    const bool haveNearby = !logi.nearbyItems.empty();
    const bool haveStops = logi.route.active && logi.route.stops.size() > 1;
    const bool haveOffMapTracked = logi.tracked.hasTracked && !logi.tracked.onCurrentMap;
    if (!haveWh && !haveGw && !haveNearby && logi.quickWins.empty() && !haveStops &&
        !logi.hasNearbyUpgrade && !haveOffMapTracked) {
        return;
    }

    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float uiScale = layout.uiScale;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szSmall = layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);

    const float inv = 1.0f - std::clamp(anim, 0.0f, 1.0f);
    const float ease = 1.0f - inv * inv * inv;

    const bool minimapOnLeft = mapRect.drawn && (cfg.minimapCorner == 1 || cfg.minimapCorner == 3);
    const float baseX = layout.safeX0 + 18.0f * uiScale;
    const float baseTopY = (minimapOnLeft && cfg.minimapCorner == 1)
                               ? (mapRect.y1 + 12.0f * uiScale)
                               : std::max(28.0f * uiScale, cfg.topClearance * uiScale);

    DrawerLayout d;
    d.uiScale = uiScale;
    d.ease = ease;
    d.openTimeSec = openTimeSec;
    d.metric = save.metricSystem;
    d.titleSz = std::max(17.5f * uiScale, szSmall - 1.0f * uiScale);
    d.subSz = std::max(15.5f * uiScale, szSmall - 2.5f * uiScale);
    d.x = baseX - (1.0f - ease) * 10.0f * uiScale;
    d.topY = baseTopY - (1.0f - ease) * 12.0f * uiScale;
    d.width = std::min(382.0f * uiScale, layout.safeW * 0.36f);
    d.maxY = layout.displayH - 246.0f * uiScale;
    if (minimapOnLeft && cfg.minimapCorner == 3) {
        d.maxY = std::min(d.maxY, mapRect.y0 - 12.0f * uiScale);
    }
    if (d.maxY - d.topY < 140.0f * uiScale) return;

    d.pad = 12.0f * uiScale;
    d.lx = d.x + d.pad;
    d.rx = d.x + d.width - d.pad;

    ImDrawListSplitter splitter;
    splitter.Split(dl, 2);
    splitter.SetCurrentChannel(dl, 1);

    float cy = d.topY + d.pad + 2.0f * uiScale;
    DrawDrawerDispatchSection(dl, cy, d, save, logi, fBold, fSmall, atlasTex, theme);
    DrawDrawerQueuedStopsSection(dl, cy, d, logi, fBold, fSmall, state, theme);
    DrawDrawerProximitySection(dl, cy, d, logi, fBold, fSmall, atlasTex, theme);
    DrawDrawerKeycapFooter(dl, cy, d, cfg, logi, planner, fBold, fSmall, theme);

    splitter.SetCurrentChannel(dl, 0);
    const ImU32 drawerAccent =
        (logi.route.routeMode == RouteMode::Hauling) ? theme.cyan : theme.amber;
    DrawChamferedPanel(
        dl, ImVec2(d.x, d.topY), ImVec2(d.x + d.width, cy),
        ChamferSpec{4.0f * uiScale, 16.0f * uiScale, 4.0f * uiScale, 16.0f * uiScale},
        PanelMaterial::Topo, ease, drawerAccent, false, blurTex, atlasTex, layout.DisplaySize(),
        true, false);
    if (atlasTex) {
        DrawAtlasSprite(dl, atlasTex, HudSprite::TopoHeaderAccent,
                        ImVec2(d.x + d.width - 190.0f * uiScale, d.topY + 2.0f),
                        ImVec2(d.x + d.width - 14.0f * uiScale, d.topY + 42.0f * uiScale),
                        ScaleAlpha(theme.topoHeaderTint, ease));
    }
    dl->AddLine(ImVec2(d.x + 4.0f * uiScale, d.topY + 1.5f),
                ImVec2(d.x + d.width - 16.0f * uiScale, d.topY + 1.5f),
                ScaleAlpha(drawerAccent, 0.88f * ease), 2.2f);
    splitter.Merge(dl);
}

}  // namespace ui_internal

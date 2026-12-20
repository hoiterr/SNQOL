// SPDX-License-Identifier: MIT
// Visual F12 Dispatch Board: Cargo Grid, Mission Progression, World Fleet, and Legend & Keys tabs.
#include "internal.h"
#include "../board_nav.h"
#include "../copilot_advisors.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace ui_internal {

namespace {

using ui_art::ChamferSpec;
using ui_art::ClassifyCargoVisual;
using ui_art::DrawAtlasSprite;
using ui_art::DrawCargoSprite;
using ui_art::DrawChamferedPanel;
using ui_art::DrawSkewedRibbon;
using ui_art::DrawSlotDots;
using ui_art::HudSprite;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;

struct BoardMetrics {
    ImVec2 pmin{};
    ImVec2 pmax{};
    float bw = 1120.0f;
    float bh = 620.0f;
    float pad = 18.0f;
    float bodyTopY = 0.0f;
    float bodyMaxY = 0.0f;
    float bodyH = 120.0f;
    float uiScale = 1.0f;
    float dt = 0.0f;
    float openEase = 1.0f;
    float tabElapsed = 1.0f;
    ImFont* fReg = nullptr;
    ImFont* fBold = nullptr;
    ImFont* fSmall = nullptr;
    float szReg = 22.0f;
    float szBold = 26.0f;
    float szSmall = 19.0f;
    float bsz = 16.0f;
    bool metric = true;
};

struct BoardPageResult {
    int totalPages = 1;
    int curPage = 0;
};

ImU32 LifecycleColor(MissionLifecycle lc, const UiThemeColors& theme) noexcept {
    switch (lc) {
        case MissionLifecycle::Tracked: return theme.amber;
        case MissionLifecycle::PickedUp: return theme.emerald;
        case MissionLifecycle::ContractReady: return theme.cyan;
        case MissionLifecycle::AvailableAtGiver: return theme.slateBlue;
        case MissionLifecycle::Locked: return theme.warn;
        case MissionLifecycle::Completed: return theme.textMuted;
    }
    return theme.textMuted;
}

int LifecycleSectionId(MissionLifecycle lc) noexcept {
    switch (lc) {
        case MissionLifecycle::Tracked:
        case MissionLifecycle::PickedUp: return 0;
        case MissionLifecycle::ContractReady: return 1;
        case MissionLifecycle::AvailableAtGiver: return 2;
        case MissionLifecycle::Locked: return 3;
        case MissionLifecycle::Completed: return 4;
    }
    return 5;
}

const char* LifecycleSectionTitle(MissionLifecycle lc) noexcept {
    switch (lc) {
        case MissionLifecycle::Tracked:
        case MissionLifecycle::PickedUp: return "IN PROGRESS - PICKED UP";
        case MissionLifecycle::ContractReady: return "READY NOW - START FROM MAP MENU";
        case MissionLifecycle::AvailableAtGiver: return "AVAILABLE - DRIVE TO TASK GIVER";
        case MissionLifecycle::Locked: return "YET TO UNLOCK - PREREQUISITES MISSING";
        case MissionLifecycle::Completed: return "COMPLETED";
    }
    return "OPEN";
}

ImU32 StatusBadgeColor(QuestStatus st, bool sharesCargo, bool onRoute,
                       const UiThemeColors& theme) noexcept {
    if (st == QuestStatus::Tracked) return theme.amber;
    if (sharesCargo) return theme.emerald;
    if (onRoute) return theme.cyan;
    if (st == QuestStatus::Active) return theme.amber;
    if (st == QuestStatus::Contract) return theme.slateBlue;
    return theme.textMuted;
}

ImU32 InfraColor(const std::string& infra, const UiThemeColors& theme) noexcept {
    if (infra == "BRIDGE" || infra == "ROADBLOCK") return theme.warn;
    if (infra.rfind("UNLOCKS", 0) == 0) return theme.violet;
    return theme.textSecondary;
}

const char* VehicleKindBadge(const WorldVehicleEntry& v) noexcept {
    if (IsWaterTankVehicle(v)) return "WATER TANKER";
    if (v.kind == "fuel_trailer") return "FUEL TRAILER";
    if (v.kind == "service_trailer") return "SERVICE TRAILER";
    if (v.kind == "truck") return "WORLD TRUCK";
    if (v.kind == "trailer") return "TRAILER";
    return "VEHICLE";
}

ImU32 VehicleKindColor(const WorldVehicleEntry& v, const UiThemeColors& theme) noexcept {
    if (IsWaterTankVehicle(v)) return theme.cyan;
    if (v.kind == "fuel_trailer") return theme.fuelYellow;
    if (v.kind == "service_trailer") return theme.emerald;
    if (v.kind == "truck") return theme.cyan;
    return theme.textSecondary;
}

bool IsQuestPinnedInPlanner(const RoutePlannerState* planner, const std::string& questId) {
    if (!planner || questId.empty()) return false;
    const std::string prefix = questId + "\n";
    for (const std::string& k : planner->selectedKeys) {
        if (k.rfind(prefix, 0) == 0) return true;
    }
    return false;
}

bool IsQuestActiveInRoute(const MapLogistics& logi, const std::string& questId) {
    if (questId.empty() || !logi.route.active) return false;
    for (const RouteStop& st : logi.route.stops) {
        for (const RouteStopItem& it : st.items) {
            if (!it.isTracked && it.questId == questId) return true;
        }
    }
    return false;
}

void DrawMissionColumn(ImDrawList* dl, const std::vector<const MissionBoardEntry*>& items,
                       size_t begin, size_t end, float x0, float x1, float yTop, float yMax,
                       const SaveState& save, const BoardMetrics& bm, const UiThemeColors& theme,
                       int focusedIdx, const RoutePlannerState* planner, const MapLogistics& logi) {
    const float s = bm.uiScale;
    float ry = yTop;
    bool haveSection = false;
    int section = -1;
    for (size_t i = begin; i < end; ++i) {
        const MissionBoardEntry& e = *items[i];
        const int sec = LifecycleSectionId(e.lifecycle);
        if (!haveSection || sec != section) {
            if (ry + bm.szSmall + 12.0f * s > yMax) break;
            section = sec;
            haveSection = true;
            ry += 4.0f * s;
            dl->AddText(bm.fSmall, bm.szSmall, ImVec2(x0, ry), LifecycleColor(e.lifecycle, theme),
                        LifecycleSectionTitle(e.lifecycle));
            ry += bm.szSmall + 4.0f * s;
        }
        const float estRowH = bm.szReg + bm.szSmall + 14.0f * s;
        if (ry + estRowH > yMax) break;

        const bool focused = (static_cast<int>(i) == focusedIdx);
        const bool selectable = (e.lifecycle != MissionLifecycle::Locked &&
                                 e.lifecycle != MissionLifecycle::Completed);
        const bool pinned = IsQuestPinnedInPlanner(planner, e.questId) ||
                            IsQuestActiveInRoute(logi, e.questId);
        const ImU32 lc = pinned ? theme.emerald : LifecycleColor(e.lifecycle, theme);

        if (focused) {
            dl->AddRectFilled(ImVec2(x0 - 6.0f * s, ry - 2.0f * s),
                              ImVec2(x1 + 4.0f * s, ry + estRowH - 5.0f * s),
                              ScaleAlpha(pinned ? theme.emerald : theme.amber, 0.16f), 3.0f);
            dl->AddRectFilled(ImVec2(x0 - 6.0f * s, ry - 1.0f * s),
                              ImVec2(x0 - 3.0f * s, ry + estRowH - 6.0f * s),
                              pinned ? theme.emerald : theme.amber, 1.0f);
        }

        float tx = x0;
        if (selectable) {
            const char* chk = (e.lifecycle == MissionLifecycle::Tracked)
                                  ? "[T]"
                                  : (pinned ? "[x]" : "[ ]");
            const ImU32 chkCol = (e.lifecycle == MissionLifecycle::Tracked)
                                     ? theme.amber
                                     : (pinned ? theme.emerald : theme.textMuted);
            const ImVec2 cSz = bm.fBold->CalcTextSizeA(bm.bsz, 48.0f * s, 0.0f, chk);
            dl->AddText(bm.fBold, bm.bsz, ImVec2(tx, ry + (bm.szReg - bm.bsz) * 0.5f), chkCol, chk);
            tx += cSz.x + 6.0f * s;
        } else {
            dl->AddCircleFilled(ImVec2(tx + 4.0f * s, ry + bm.szReg * 0.5f), 3.5f * s, lc, 10);
            tx += 14.0f * s;
        }
        float rowTopH = bm.szReg;
        if (!e.infraTag.empty()) {
            const ImU32 ic = InfraColor(e.infraTag, theme);
            const ImVec2 is = DrawBadge(dl, bm.fSmall, bm.bsz, ImVec2(tx, ry + 1.0f * s),
                                        e.infraTag.c_str(), theme.bgPill, ic, ScaleAlpha(ic, 0.45f));
            tx += is.x + 6.0f * s;
            rowTopH = std::max(rowTopH, is.y + 3.0f * s);
        }

        std::string rightTxt;
        if (e.nearestDistMeters < 1e29f) rightTxt = FormatDist(e.nearestDistMeters, save.metricSystem);
        if (e.rewardMoney > 0) {
            if (!rightTxt.empty()) rightTxt += "  ";
            rightTxt += "$" + std::to_string(e.rewardMoney);
        }
        float rightW = 0.0f;
        if (!rightTxt.empty()) {
            const ImVec2 rs =
                bm.fSmall->CalcTextSizeA(bm.szSmall, 200.0f * s, 0.0f, rightTxt.c_str());
            rightW = rs.x + 8.0f * s;
            dl->AddText(bm.fSmall, bm.szSmall,
                        ImVec2(x1 - rs.x, ry + (bm.szReg - bm.szSmall) * 0.5f), theme.textSecondary,
                        rightTxt.c_str());
        }
        dl->AddText(focused ? bm.fBold : bm.fReg, bm.szReg, ImVec2(tx, ry),
                    pinned ? theme.emerald : theme.textPrimary,
                    FitText(focused ? bm.fBold : bm.fReg, bm.szReg, e.title, x1 - rightW - tx).c_str());
        ry += rowTopH + 4.0f * s;

        std::string detail;
        ImU32 dcol = theme.textMuted;
        if (e.lifecycle == MissionLifecycle::Locked) {
            detail = "Needs: ";
            const size_t shown = std::min<size_t>(e.missingBlockers.size(), 2);
            for (size_t k = 0; k < shown; ++k) {
                if (k > 0) detail += ", ";
                detail += e.missingBlockers[k].title;
                if (!e.missingBlockers[k].mapName.empty()) {
                    detail += " [" + e.missingBlockers[k].mapName + "]";
                }
            }
            if (e.missingBlockers.size() > shown) {
                detail += " +" + std::to_string(e.missingBlockers.size() - shown) + " more";
            }
            dcol = theme.warn;
        } else {
            if (e.unitsRequired > 0) {
                detail = "Delivered " + std::to_string(e.unitsDelivered) + "/" +
                         std::to_string(e.unitsRequired);
                if (e.totalRemainingSlots > 0) {
                    detail += " · " + std::to_string(e.totalRemainingSlots) + "s left";
                } else if (e.hasLogs) {
                    detail += " · logs";
                }
            } else if (!e.progressSummary.empty()) {
                detail = e.progressSummary;
            }
            if (e.transitiveUnlocksQuests > 0) {
                if (!detail.empty()) detail += "  ->  ";
                detail += "UNLOCKS " + std::to_string(e.transitiveUnlocksQuests) + " JOBS";
                dcol = theme.violet;
            } else if (!e.unlockedFacilityLabels.empty()) {
                if (!detail.empty()) detail += "  ->  ";
                detail += "OPENS " + e.unlockedFacilityLabels.front();
                dcol = theme.violet;
            }
        }
        if (!detail.empty()) {
            dl->AddText(bm.fSmall, bm.szSmall, ImVec2(x0 + 14.0f * s, ry), dcol,
                        FitText(bm.fSmall, bm.szSmall, detail, x1 - (x0 + 14.0f * s)).c_str());
            ry += bm.szSmall + 3.0f * s;
        }
        DrawHairline(dl, x0, x1, ry, theme);
        ry += 5.0f * s;
    }
}

void DrawVehicleColumn(ImDrawList* dl, const std::vector<WorldVehicleEntry>& vehicles, size_t begin,
                       size_t end, float x0, float x1, float yTop, float yMax,
                       const SaveState& save, const StringTable& strings, const BoardMetrics& bm,
                       const UiThemeColors& theme) {
    const float s = bm.uiScale;
    float ry = yTop;
    for (size_t i = begin; i < end; ++i) {
        const WorldVehicleEntry& v = vehicles[i];
        const bool hasTask = !v.task.empty();
        const bool hasCargo = !v.cargo.empty();
        const float needH = bm.szReg + (hasTask ? (bm.szSmall + 3.0f * s) : 0.0f) +
                            (hasCargo ? (bm.szSmall + 3.0f * s) : 0.0f) + 12.0f * s;
        if (ry + needH > yMax) break;
        const ImU32 vc = VehicleKindColor(v, theme);
        const ImVec2 bs = DrawBadge(dl, bm.fSmall, bm.bsz, ImVec2(x0, ry + 1.0f * s),
                                    VehicleKindBadge(v), theme.bgPill, vc, ScaleAlpha(vc, 0.5f));
        float rightW = 0.0f;
        std::string rightTxt;
        if (v.distMeters < 1e29f) rightTxt = FormatDist(v.distMeters, save.metricSystem);
        if (HasFuelTankDisplay(v)) {
            if (!rightTxt.empty()) rightTxt += "  ";
            const int pct = std::clamp(static_cast<int>(std::lround(v.fuelLitres)), 1, 100);
            rightTxt += std::to_string(pct) + "% fuel";
        }
        if (!rightTxt.empty()) {
            const ImVec2 rs =
                bm.fSmall->CalcTextSizeA(bm.szSmall, 200.0f * s, 0.0f, rightTxt.c_str());
            rightW = rs.x + 8.0f * s;
            dl->AddText(bm.fSmall, bm.szSmall,
                        ImVec2(x1 - rs.x, ry + (bm.szReg - bm.szSmall) * 0.5f), theme.textSecondary,
                        rightTxt.c_str());
        }
        dl->AddText(bm.fReg, bm.szReg, ImVec2(x0 + bs.x + 8.0f * s, ry), theme.textPrimary,
                    FitText(bm.fReg, bm.szReg, v.displayName, x1 - rightW - (x0 + bs.x + 8.0f * s))
                        .c_str());
        ry += std::max(bm.szReg + 2.0f * s, 1.0f * s + bs.y + 3.0f * s);
        if (hasCargo) {
            const std::string cargoDetail = "Cargo: " + FormatTrailerCargoSummary(v, strings);
            const ImU32 cargoCol =
                IsFreePreloadedTrailer(v) ? theme.emerald : theme.textSecondary;
            dl->AddText(bm.fSmall, bm.szSmall, ImVec2(x0 + bs.x + 8.0f * s, ry), cargoCol,
                        FitText(bm.fSmall, bm.szSmall, cargoDetail, x1 - (x0 + bs.x + 8.0f * s))
                            .c_str());
            ry += bm.szSmall + 3.0f * s;
        }
        if (hasTask) {
            const std::string detail = "Task: " + strings.QuestName(v.task, PrettifyName(v.task));
            dl->AddText(bm.fSmall, bm.szSmall, ImVec2(x0 + bs.x + 8.0f * s, ry), theme.textMuted,
                        FitText(bm.fSmall, bm.szSmall, detail, x1 - (x0 + bs.x + 8.0f * s)).c_str());
            ry += bm.szSmall + 3.0f * s;
        }
        DrawHairline(dl, x0, x1, ry, theme);
        ry += 5.0f * s;
    }
}

float DrawBoardHeader(ImDrawList* dl, const BoardMetrics& bm, const LevelInfo& level,
                      const StringTable& strings, const MapLogistics& logi, int tab,
                      bool wasOpenPrev, ImTextureID atlasTex,
                      HudRuntimeState::BoardState* boardState, const UiThemeColors& theme) {
    const float s = bm.uiScale;
    float y = bm.pmin.y + 14.0f * s;

    char statsBuf[96];
    std::snprintf(statsBuf, sizeof(statsBuf), "WT %d/%d · UPG %d/%d · TASKS %d/%d",
                  logi.watchpointsDone, logi.watchpointsTotal, logi.upgradesDone,
                  logi.upgradesTotal, logi.tasksDone, logi.tasksTotal);
    const ImVec2 chs = bm.fSmall->CalcTextSizeA(bm.bsz, 380.0f * s, 0.0f, statsBuf);
    dl->AddText(bm.fSmall, bm.bsz,
                ImVec2(bm.pmax.x - bm.pad - chs.x, y + (bm.szBold - bm.bsz) * 0.5f),
                theme.textSecondary, statsBuf);

    const std::string mapTitle = FitText(bm.fBold, bm.szBold, strings.LevelName(level.id), 230.0f * s);
    dl->AddText(bm.fBold, bm.szBold, ImVec2(bm.pmin.x + bm.pad, y), theme.textPrimary,
                mapTitle.c_str());
    const float titleW = bm.fBold->CalcTextSizeA(bm.szBold, 235.0f * s, 0.0f, mapTitle.c_str()).x;

    char tabLabels[5][40];
    std::snprintf(tabLabels[0], sizeof(tabLabels[0]), "ROUTE & CARGO");
    std::snprintf(tabLabels[1], sizeof(tabLabels[1]), "MISSIONS %zu",
                  logi.progression.missions.size());
    std::snprintf(tabLabels[2], sizeof(tabLabels[2]), "FLEET %zu",
                  logi.progression.vehicles.size());
    std::snprintf(tabLabels[3], sizeof(tabLabels[3]), "LEGEND & KEYS");
    std::snprintf(tabLabels[4], sizeof(tabLabels[4]), "SETTINGS");

    const float tabSz = std::max(15.0f * s, bm.szSmall - 2.0f * s);
    const float maxTabRight = bm.pmax.x - bm.pad - chs.x - 10.0f * s;
    float tabX[5]{};
    float tabW[5]{};
    bool tabVis[5]{};
    float tx = bm.pmin.x + bm.pad + titleW + 14.0f * s;
    for (int i = 0; i < 5; ++i) {
        const ImVec2 ts = bm.fBold->CalcTextSizeA(tabSz, 180.0f * s, 0.0f, tabLabels[i]);
        const float cellW = ts.x + 12.0f * s;
        if (tx + cellW < maxTabRight) {
            tabX[i] = tx;
            tabW[i] = cellW;
            tabVis[i] = true;
            tx += cellW + 6.0f * s;
        }
    }
    if (tab >= 0 && tab < 5 && tabVis[tab]) {
        float pillX = tabX[tab];
        float pillW = tabW[tab];
        if (boardState) {
            if (!boardState->tabPillInit || !wasOpenPrev || bm.dt <= 0.001f) {
                boardState->tabPillX.Snap(pillX);
                boardState->tabPillW.Snap(pillW);
                boardState->tabPillInit = true;
            } else {
                boardState->tabPillX.Step(pillX, bm.dt, 780.0f, 55.85f);
                boardState->tabPillW.Step(pillW, bm.dt, 780.0f, 55.85f);
            }
            pillX = std::max(bm.pmin.x + bm.pad, boardState->tabPillX.value);
            pillW = std::max(24.0f * s, std::min(boardState->tabPillW.value, maxTabRight - pillX));
        }
        const ImVec2 tb0(tabX[tab], y + (bm.szBold - tabSz) * 0.5f - 3.0f * s);
        const ImVec2 tb1(tabX[tab] + tabW[tab], y + (bm.szBold + tabSz) * 0.5f + 3.0f * s);
        DrawSkewedRibbon(dl, tb0, tb1, 5.0f * s, ScaleAlpha(theme.amber, 0.24f),
                         ScaleAlpha(theme.amber, 0.14f), ScaleAlpha(theme.amber, 0.65f), atlasTex,
                         ScaleAlpha(theme.amber, 0.14f));
        dl->AddRectFilled(ImVec2(pillX + 1.0f * s, y + bm.szBold + 0.5f * s),
                          ImVec2(pillX + pillW - 1.0f * s, y + bm.szBold + 4.5f * s),
                          ScaleAlpha(theme.amber, 0.25f), 1.5f);
        dl->AddRectFilled(ImVec2(pillX + 2.0f * s, y + bm.szBold + 1.5f * s),
                          ImVec2(pillX + pillW - 2.0f * s, y + bm.szBold + 4.0f * s), theme.amber,
                          1.0f);
    }
    for (int i = 0; i < 5; ++i) {
        if (!tabVis[i]) continue;
        const bool sel = (i == tab);
        dl->AddText(bm.fBold, tabSz,
                    ImVec2(tabX[i] + 6.0f * s, y + (bm.szBold - tabSz) * 0.5f),
                    sel ? theme.amber : theme.textMuted, tabLabels[i]);
    }
    y += bm.szBold + 6.0f * s;
    DrawHairline(dl, bm.pmin.x + bm.pad, bm.pmax.x - bm.pad, y, theme);
    return y + 10.0f * s;
}

BoardPageResult DrawCargoGridTab(ImDrawList* dl, const BoardMetrics& bm, const MapLogistics& logi,
                                 const Config& cfg, int boardPage, ImTextureID atlasTex,
                                 const HudRuntimeState::BoardState* boardState,
                                 const RoutePlannerState* planner, const BoardNavState* boardNav,
                                 const UiContext& ctx) {
    const UiThemeColors& theme = ctx.theme;
    const float s = bm.uiScale;
    const float y = bm.bodyTopY;

    const bool haulActive =
        (planner ? planner->routeMode : logi.route.routeMode) == RouteMode::Hauling;
    const int haulScope =
        std::clamp(planner ? planner->haulScope : cfg.haulScope, 0, 2);
    const bool showHubStrip = (logi.bulkHubOptions.size() > 1);
    const bool bannerHasSub =
        logi.loadPlan.overCapacity || logi.loadPlan.needsLogTrailer ||
        (haulActive && logi.onboardHold);
    const float ctrlStripH = 26.0f * s;
    const float hubStripH = showHubStrip ? (24.0f * s) : 0.0f;
    const float bannerH =
        logi.loadPlan.valid ? ((bannerHasSub ? 54.0f : 38.0f) * s) : 0.0f;
    const float topBlockH = ctrlStripH + 6.0f * s +
                            (showHubStrip ? (hubStripH + 6.0f * s) : 0.0f) +
                            (bannerH > 0.0f ? (bannerH + 8.0f * s) : 0.0f);
    const float gridH = std::max(80.0f * s, bm.bodyH - topBlockH);
    const float tileH = 74.0f * s;
    const size_t tileRows = std::max<size_t>(2, static_cast<size_t>(gridH / (tileH + 8.0f * s)));
    const size_t leftPerPage = tileRows * 2;
    const float rightRowH = bm.szReg + bm.szSmall + 14.0f * s;
    const size_t rightPerPage =
        std::max<size_t>(3, static_cast<size_t>((bm.bodyH - bm.szSmall - 10.0f * s) / rightRowH));

    const int leftPages = static_cast<int>(
        std::max<size_t>(1, (logi.cargoDemand.size() + leftPerPage - 1) / leftPerPage));
    const int rightPages = static_cast<int>(
        std::max<size_t>(1, (logi.allOpenQuests.size() + rightPerPage - 1) / rightPerPage));
    BoardPageResult res;
    res.totalPages = std::max(leftPages, rightPages);
    res.curPage = ClampBoardPage(boardPage, res.totalPages);

    const float splitX = bm.pmin.x + bm.bw * 0.56f;
    dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bm.bodyMaxY), theme.divider, 1.0f);

    // Left: Route Builder Controls + Top-3 Bulk Hub Selector + Load Banner + Cargo Tile Grid
    float ly = y;
    const float lx = bm.pmin.x + bm.pad;
    const float lrx = splitX - 14.0f * s;
    if (res.curPage == 0) {
        // 1. Compact Route Builder Control Strip (Mode, Scope, Slot Budget, Lock)
        const float chipSz = std::max(12.5f * s, bm.bsz - 1.5f * s);
        float cx = lx;
        auto drawCtrlChip = [&](const std::string& label, ImU32 accent, bool active) {
            const ImVec2 ts = bm.fBold->CalcTextSizeA(chipSz, 240.0f * s, 0.0f, label.c_str());
            const float cw = ts.x + 12.0f * s;
            if (cx + cw > lrx + 2.0f) return;
            DrawBadge(dl, bm.fBold, chipSz, ImVec2(cx, ly + 2.0f * s), label.c_str(),
                      active ? ScaleAlpha(accent, 0.20f) : theme.bgPill,
                      active ? accent : theme.textSecondary,
                      active ? ScaleAlpha(accent, 0.72f) : theme.border);
            cx += cw + 6.0f * s;
        };
        const std::string modeKey = FormatAltChordName(cfg.hotkeyCycleRouteMode);
        drawCtrlChip(std::string(haulActive ? "BULK HAUL" : "MISSION FOCUS") + " [" + modeKey + "]",
                     haulActive ? theme.cyan : theme.amber, true);
        static constexpr const char* kScopeLabels[3] = {"Open+Future", "Open Only", "Incl. Locked"};
        drawCtrlChip(std::string("SCOPE: ") + kScopeLabels[haulScope] + " [S]",
                     haulScope == 2 ? theme.warn : (haulScope == 1 ? theme.emerald : theme.cyan),
                     haulActive || haulScope != 0);
        const int budget = planner ? planner->slotBudget : cfg.routeSlotBudget;
        const std::string budStr = (planner && !planner->slotBudgetManual)
                                       ? ("Auto " +
                                          (logi.tracked.capacityKnown
                                               ? (std::to_string(logi.tracked.capacitySlots) + "s")
                                               : std::string("rig")))
                                       : (budget > 0 ? (std::to_string(budget) + "s") : "Unlim");
        drawCtrlChip("SLOTS: " + budStr, theme.slateBlue, false);
        const bool locked = (planner && planner->locked) || logi.route.locked;
        if (locked) drawCtrlChip("LOCKED", theme.warn, true);
        ly += ctrlStripH + 6.0f * s;

        // 2. Top-3 Bulk Hub Selector Strip (when multiple candidate hubs exist)
        if (showHubStrip) {
            float hx = lx;
            const std::string hHint = "[H] HUB";
            const ImVec2 hHintSz =
                bm.fBold->CalcTextSizeA(chipSz, 90.0f * s, 0.0f, hHint.c_str());
            dl->AddText(bm.fBold, chipSz, ImVec2(hx, ly + 3.0f * s), theme.textMuted,
                        hHint.c_str());
            hx += hHintSz.x + 8.0f * s;
            for (size_t hi = 0; hi < logi.bulkHubOptions.size() && hi < 3; ++hi) {
                const BulkHubOption& hub = logi.bulkHubOptions[hi];
                std::string lbl = std::to_string(hi + 1) + ". " +
                                  Shorten(hub.zoneName, 18) + " " +
                                  FormatDistCompact(hub.roadMeters, bm.metric) + " · " +
                                  std::to_string(hub.fillableSlots) + "s";
                const ImVec2 ts =
                    bm.fBold->CalcTextSizeA(chipSz, 220.0f * s, 0.0f, lbl.c_str());
                const float cw = ts.x + 11.0f * s;
                if (hx + cw > lrx + 2.0f) break;
                const ImU32 hCol = hub.isActive ? (hub.isOverride ? theme.amber : theme.cyan)
                                                : theme.textMuted;
                DrawBadge(dl, bm.fBold, chipSz, ImVec2(hx, ly + 1.0f * s), lbl.c_str(),
                          hub.isActive ? ScaleAlpha(hCol, 0.18f) : theme.bgRecessed, hCol,
                          hub.isActive ? ScaleAlpha(hCol, 0.72f) : theme.border);
                hx += cw + 5.0f * s;
            }
            ly += hubStripH + 6.0f * s;
        }

        // 3. Active Hub Load Plan Banner
        if (logi.loadPlan.valid) {
            const ImVec2 bmin(lx, ly);
            const ImVec2 bmax(lrx, ly + bannerH);
            const ImU32 bCol = logi.loadPlan.overCapacity
                                   ? theme.warn
                                   : (haulActive ? theme.cyan : theme.emerald);
            DrawChamferedPanel(dl, bmin, bmax, ChamferSpec{3.0f * s, 10.0f * s, 3.0f * s, 6.0f * s},
                               PanelMaterial::Carbon, 1.0f, bCol, true, 0, atlasTex,
                               ctx.layout.DisplaySize(), false, true);

            std::string bulkTitle = (haulActive ? "BULK HUB @ " : "SUGGESTED LOAD @ ") +
                                    logi.loadPlan.zoneName + " (" +
                                    FormatDist(logi.loadPlan.dist, bm.metric) + ")";
            if (logi.loadPlan.slots > 0 || logi.loadPlan.requiredSlots > 0) {
                const int shown =
                    logi.loadPlan.overCapacity ? logi.loadPlan.requiredSlots : logi.loadPlan.slots;
                bulkTitle += " · " + std::to_string(shown);
                if (logi.loadPlan.slotBudget > 0) {
                    bulkTitle += "/" + std::to_string(logi.loadPlan.slotBudget);
                }
                bulkTitle += "s";
            }
            dl->AddText(bm.fBold, bm.szSmall, ImVec2(lx + 12.0f * s, ly + 8.0f * s), bCol,
                        FitText(bm.fBold, bm.szSmall, bulkTitle, (lrx - lx) * 0.54f).c_str());

            float ix = lx + (lrx - lx) * 0.56f;
            for (size_t i = 0; i < logi.loadPlan.items.size() && ix + 56.0f * s < lrx; ++i) {
                const LoadPlanItem& it = logi.loadPlan.items[i];
                DrawCargoSprite(dl, ClassifyCargoVisual(it.cargoId, it.cargoName),
                                ImVec2(ix, ly + 4.0f * s), ImVec2(ix + 28.0f * s, ly + 30.0f * s),
                                1.0f, atlasTex);
                const std::string tag = "x" + std::to_string(it.take);
                dl->AddText(bm.fBold, bm.szSmall, ImVec2(ix + 30.0f * s, ly + 8.0f * s),
                            theme.textPrimary, tag.c_str());
                ix += 56.0f * s;
            }
            if (haulActive && logi.onboardHold) {
                dl->AddText(
                    bm.fSmall, bm.bsz, ImVec2(lx + 12.0f * s, ly + 31.0f * s), theme.amber,
                    FitText(bm.fSmall, bm.bsz,
                            "Onboard cargo loaded · deliver current load first -> then load here",
                            lrx - lx - 22.0f * s)
                        .c_str());
            } else if (logi.loadPlan.overCapacity || logi.loadPlan.needsLogTrailer) {
                std::string warn =
                    logi.loadPlan.overCapacity ? "NEEDS TRAILER" : "NEEDS LOG TRAILER";
                if (!logi.loadPlan.trailerName.empty()) {
                    warn += " · " + logi.loadPlan.trailerName;
                    if (logi.loadPlan.trailerDist > 0.0f && logi.loadPlan.trailerDist < 1e29f) {
                        warn += " (" + FormatDist(logi.loadPlan.trailerDist, bm.metric) + ")";
                    }
                }
                dl->AddText(bm.fSmall, bm.bsz, ImVec2(lx + 12.0f * s, ly + 31.0f * s), theme.warn,
                            FitText(bm.fSmall, bm.bsz, warn, lrx - lx - 22.0f * s).c_str());
            }
            ly += bannerH + 8.0f * s;
        }
    }

    if (logi.cargoDemand.empty()) {
        dl->AddText(bm.fReg, bm.szReg, ImVec2(lx, ly), theme.textMuted,
                    "No cargo deliveries in this region.");
    } else {
        const float tileGap = 8.0f * s;
        const float tileW = (lrx - lx - tileGap) * 0.5f;
        const size_t lStart = static_cast<size_t>(res.curPage) * leftPerPage;
        const size_t lEnd = std::min(logi.cargoDemand.size(), lStart + leftPerPage);
        for (size_t idx = lStart; idx < lEnd; ++idx) {
            const size_t local = idx - lStart;
            const int col = static_cast<int>(local % 2);
            const int row = static_cast<int>(local / 2);
            const float tx0 = lx + static_cast<float>(col) * (tileW + tileGap);
            const float baseTy0 = ly + static_cast<float>(row) * (tileH + tileGap);
            if (baseTy0 + tileH > bm.bodyMaxY) break;

            const float tileProg =
                (!boardState || bm.dt <= 0.001f)
                    ? 1.0f
                    : hud_motion::StaggerProgress(bm.tabElapsed, local, 0.014f, 0.11f);
            const float tyLift = (1.0f - tileProg) * 4.0f * s;
            const float tAlpha = std::clamp(0.82f + 0.18f * tileProg * bm.openEase, 0.82f, 1.0f);
            const float ty0 = baseTy0 + tyLift;

            const CargoDemandRow& cr = logi.cargoDemand[idx];
            const bool hasTracked = cr.trackedNeeded > 0;
            const int here = cr.totalNeeded + cr.futureStageNeeded;
            const int other = cr.regionFutureNeeded;
            const int tot = here + other;
            const bool otherOnly = (here == 0 && other > 0);

            const ImVec2 tmin(tx0, ty0), tmax(tx0 + tileW, ty0 + tileH);
            DrawChamferedPanel(dl, tmin, tmax, ChamferSpec{3.0f * s, 10.0f * s, 3.0f * s, 6.0f * s},
                               PanelMaterial::Carbon, tAlpha, hasTracked ? theme.amber : 0,
                               hasTracked, 0, atlasTex, ctx.layout.DisplaySize(), false, true);

            const ImVec2 smin(tx0 + 8.0f * s, ty0 + 7.0f * s);
            const ImVec2 smax(tx0 + 54.0f * s, ty0 + 47.0f * s);
            dl->AddRectFilled(smin, smax, ScaleAlpha(theme.bgRecessed, tAlpha), 3.0f);
            dl->AddRect(smin, smax, ScaleAlpha(theme.border, tAlpha), 3.0f, 0, 1.0f);
            if (atlasTex) {
                DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft, smin, smax,
                                ScaleAlpha(hasTracked ? theme.amber : theme.slateBlue,
                                           0.22f * tAlpha));
            }
            DrawCargoSprite(dl, ClassifyCargoVisual(cr.cargoId, cr.cargoName),
                            ImVec2(smin.x + 3.0f * s, smin.y + 3.0f * s),
                            ImVec2(smax.x - 3.0f * s, smax.y - 3.0f * s), tAlpha, atlasTex);

            char totBuf[16];
            std::snprintf(totBuf, sizeof(totBuf), "%d", tot);
            const ImVec2 totSz = bm.fBold->CalcTextSizeA(bm.szReg, 60.0f * s, 0.0f, totBuf);
            dl->AddText(bm.fBold, bm.szReg, ImVec2(tmax.x - 10.0f * s - totSz.x, ty0 + 6.0f * s),
                        ScaleAlpha(cr.covered && !otherOnly ? theme.emerald : theme.textPrimary,
                                   tAlpha),
                        totBuf);

            const float nameX = smax.x + 8.0f * s;
            const float nameW = tmax.x - 16.0f * s - totSz.x - nameX;
            dl->AddText(bm.fBold, bm.szSmall, ImVec2(nameX, ty0 + 6.0f * s),
                        ScaleAlpha(theme.textPrimary, tAlpha),
                        FitText(bm.fBold, bm.szSmall, cr.cargoName, nameW).c_str());

            char breakdown[48];
            std::snprintf(breakdown, sizeof(breakdown), "H:%d%s  O:%d", cr.totalNeeded,
                          cr.futureStageNeeded > 0
                              ? ("+" + std::to_string(cr.futureStageNeeded)).c_str()
                              : "",
                          other);
            const float dotW = DrawSlotDots(dl, ImVec2(nameX, ty0 + 29.0f * s),
                                            cr.slots > 0 ? cr.slots : 0,
                                            ScaleAlpha(theme.textMuted, tAlpha));
            dl->AddText(bm.fSmall, bm.bsz,
                        ImVec2(nameX + dotW + (dotW > 0 ? 4.0f * s : 0.0f), ty0 + 26.0f * s),
                        ScaleAlpha(theme.textMuted, tAlpha),
                        FitText(bm.fSmall, bm.bsz, breakdown, tmax.x - 10.0f * s - (nameX + dotW))
                            .c_str());

            std::string srcStr;
            ImU32 srcCol = theme.textSecondary;
            if (cr.hasLocalSource) {
                srcStr = (cr.sourceIsCraft ? "Craft: " : "Bulk: ") + cr.sourceZoneName + " (" +
                         FormatDistCompact(cr.sourceDist, bm.metric) + ")";
                srcCol = theme.emerald;
            } else if (cr.localSpawnUnits > 0) {
                const bool isMapTrailer =
                    cr.localSpawnSummary.find("Semi") != std::string::npos ||
                    cr.localSpawnSummary.find("Trailer") != std::string::npos ||
                    cr.localSpawnSummary.find("Flatbed") != std::string::npos ||
                    cr.localSpawnSummary.find("Carrier") != std::string::npos;
                srcStr = std::string(isMapTrailer ? "Trailer: " : "Map: ") +
                         cr.localSpawnSummary + " (" + std::to_string(cr.localSpawnUnits) + ")";
                srcCol = theme.emerald;
            } else if (!cr.unlockQuestTitle.empty()) {
                srcStr = "Unlock via " + cr.unlockQuestTitle;
                srcCol = theme.cyan;
            } else if (!cr.remoteMapName.empty()) {
                srcStr = cr.remoteMapName + " (" + cr.remoteZoneName + ")";
                srcCol = theme.warn;
            } else {
                srcStr = "Off-map via gateway";
                srcCol = theme.warn;
            }
            dl->AddText(bm.fSmall, bm.bsz, ImVec2(tx0 + 8.0f * s, ty0 + 51.0f * s),
                        ScaleAlpha(srcCol, tAlpha),
                        FitText(bm.fSmall, bm.bsz, srcStr, tileW - 18.0f * s).c_str());
        }
    }

    // Right: "WHY THIS LOAD?" Allocation Receipt (Page 0) + Open Jobs on Map
    float ry = y;
    const float rx0 = splitX + 14.0f * s;
    const float rx1 = bm.pmax.x - bm.pad;

    if (res.curPage == 0 && logi.loadPlan.valid && !logi.loadPlan.items.empty()) {
        int totalAllocs = 0;
        for (const LoadPlanItem& li : logi.loadPlan.items) {
            totalAllocs += static_cast<int>(li.allocations.size());
        }
        if (totalAllocs > 0) {
            const float receiptMaxY =
                logi.allOpenQuests.empty() ? bm.bodyMaxY : (y + bm.bodyH * 0.56f);
            const ImU32 recCol = haulActive ? theme.cyan : theme.emerald;
            dl->AddText(bm.fBold, bm.szSmall, ImVec2(rx0, ry), recCol, "WHY THIS LOAD?");
            const char* subHint = "Up/Dn · Enter toggle leg";
            const ImVec2 shSz =
                bm.fSmall->CalcTextSizeA(bm.bsz, 220.0f * s, 0.0f, subHint);
            dl->AddText(bm.fSmall, bm.bsz,
                        ImVec2(rx1 - shSz.x, ry + (bm.szSmall - bm.bsz) * 0.5f), theme.textMuted,
                        subHint);
            ry += bm.szSmall + 6.0f * s;

            const int cursor =
                boardNav ? std::clamp(boardNav->routeAllocCursor, 0, totalAllocs - 1) : -1;
            int flatIdx = 0;
            const float allocRowH = bm.bsz + 7.0f * s;
            const float itemHdrH = bm.szSmall + 4.0f * s;
            for (const LoadPlanItem& li : logi.loadPlan.items) {
                if (li.allocations.empty()) continue;
                if (ry + itemHdrH + allocRowH > receiptMaxY) break;

                DrawCargoSprite(dl, ClassifyCargoVisual(li.cargoId, li.cargoName),
                                ImVec2(rx0, ry - 1.0f * s),
                                ImVec2(rx0 + 22.0f * s, ry + bm.szSmall + 2.0f * s), 1.0f,
                                atlasTex);
                std::string iHdr = li.cargoName + "  x" + std::to_string(li.take);
                if (li.slotsPerUnit > 0) {
                    iHdr += "  [" + std::to_string(li.take * li.slotsPerUnit) + "s]";
                } else if (li.slotsPerUnit < 0) {
                    iHdr += "  [LOG]";
                }
                dl->AddText(bm.fBold, bm.szSmall, ImVec2(rx0 + 26.0f * s, ry),
                            li.forLater ? theme.amber : theme.textPrimary,
                            FitText(bm.fBold, bm.szSmall, iHdr, rx1 - rx0 - 28.0f * s).c_str());
                ry += itemHdrH;

                for (const LoadPlanAllocation& alloc : li.allocations) {
                    const bool focused = (flatIdx == cursor);
                    ++flatIdx;
                    if (ry + allocRowH > receiptMaxY) break;
                    if (focused) {
                        dl->AddRectFilled(ImVec2(rx0 - 4.0f * s, ry - 1.0f * s),
                                          ImVec2(rx1 + 2.0f * s, ry + allocRowH - 2.0f * s),
                                          ScaleAlpha(recCol, 0.16f), 2.5f);
                        dl->AddRectFilled(ImVec2(rx0 - 4.0f * s, ry),
                                          ImVec2(rx0 - 1.0f * s, ry + allocRowH - 3.0f * s),
                                          recCol, 1.0f);
                    }
                    const char* chk = alloc.selected ? "[x]" : "[ ]";
                    const ImU32 chkCol = alloc.selected ? theme.emerald : theme.textMuted;
                    const ImVec2 chkSz =
                        bm.fBold->CalcTextSizeA(bm.bsz, 48.0f * s, 0.0f, chk);
                    dl->AddText(bm.fBold, bm.bsz, ImVec2(rx0 + 6.0f * s, ry + 1.0f * s), chkCol,
                                chk);

                    std::string rightMeta = "x" + std::to_string(alloc.count) + " · " +
                                            alloc.stageLabel;
                    if (alloc.roadMeters > 1.0f) {
                        rightMeta += " · " + FormatDistCompact(alloc.roadMeters, bm.metric);
                    }
                    const ImVec2 rmSz =
                        bm.fSmall->CalcTextSizeA(bm.bsz, 200.0f * s, 0.0f, rightMeta.c_str());
                    const ImU32 stageCol = alloc.isLocked
                                               ? theme.warn
                                               : (alloc.isPreStage ? theme.cyan : theme.textSecondary);
                    dl->AddText(bm.fSmall, bm.bsz, ImVec2(rx1 - rmSz.x, ry + 1.0f * s), stageCol,
                                rightMeta.c_str());

                    const float lblX = rx0 + 6.0f * s + chkSz.x + 6.0f * s;
                    const float lblW = std::max(40.0f * s, rx1 - rmSz.x - lblX - 8.0f * s);
                    std::string destLbl = alloc.questTitle;
                    if (!alloc.dropoffZoneName.empty() &&
                        alloc.dropoffZoneName != alloc.questTitle) {
                        destLbl += " -> " + alloc.dropoffZoneName;
                    }
                    dl->AddText(bm.fSmall, bm.bsz, ImVec2(lblX, ry + 1.0f * s),
                                focused ? theme.textPrimary
                                        : (alloc.selected ? theme.textPrimary : theme.textMuted),
                                FitText(bm.fSmall, bm.bsz, destLbl, lblW).c_str());
                    ry += allocRowH;
                }
                ry += 3.0f * s;
            }
            DrawHairline(dl, rx0, rx1, ry, theme);
            ry += 7.0f * s;
        }
    }

    char hdr[48];
    std::snprintf(hdr, sizeof(hdr), "OPEN JOBS ON MAP (%zu)", logi.allOpenQuests.size());
    dl->AddText(bm.fSmall, bm.szSmall, ImVec2(rx0, ry), theme.cyan, hdr);
    ry += bm.szSmall + 8.0f * s;

    const size_t rStart = static_cast<size_t>(res.curPage) * rightPerPage;
    const size_t rEnd = std::min(logi.allOpenQuests.size(), rStart + rightPerPage);
    for (size_t qi = rStart; qi < rEnd; ++qi) {
        const OpenQuestSummary& oq = logi.allOpenQuests[qi];
        if (ry + rightRowH > bm.bodyMaxY) break;
        const ImU32 bcol = StatusBadgeColor(oq.status, oq.sharesTrackedCargo, oq.onRoute, theme);
        dl->AddCircleFilled(ImVec2(rx0 + 4.0f * s, ry + bm.szReg * 0.5f), 3.5f * s, bcol, 10);
        float tx0 = rx0 + 13.0f * s;
        float rowTopH = bm.szReg;
        if (!oq.infraTag.empty()) {
            const ImU32 icol = InfraColor(oq.infraTag, theme);
            const ImVec2 iSz = DrawBadge(dl, bm.fSmall, bm.bsz, ImVec2(tx0, ry + 1.0f * s),
                                         oq.infraTag.c_str(), theme.bgPill, icol,
                                         ScaleAlpha(icol, 0.45f));
            tx0 += iSz.x + 6.0f * s;
            rowTopH = std::max(rowTopH, iSz.y + 3.0f * s);
        }
        const std::string dstr = FormatDist(oq.minDist, bm.metric);
        const ImVec2 ds = bm.fSmall->CalcTextSizeA(bm.szSmall, 100.0f * s, 0.0f, dstr.c_str());
        dl->AddText(bm.fSmall, bm.szSmall,
                    ImVec2(rx1 - ds.x, ry + (bm.szReg - bm.szSmall) * 0.5f), theme.textSecondary,
                    dstr.c_str());
        dl->AddText(bm.fReg, bm.szReg, ImVec2(tx0, ry), theme.textPrimary,
                    FitText(bm.fReg, bm.szReg, oq.title, rx1 - ds.x - tx0 - 8.0f * s).c_str());
        ry += rowTopH + 3.0f * s;

        char rew[32]{};
        float rewW = 0.0f;
        if (oq.rewardMoney > 0) std::snprintf(rew, sizeof(rew), "$%d", oq.rewardMoney);
        if (rew[0]) {
            const ImVec2 rws = bm.fSmall->CalcTextSizeA(bm.szSmall, 100.0f * s, 0.0f, rew);
            rewW = rws.x + 8.0f * s;
            dl->AddText(bm.fSmall, bm.szSmall, ImVec2(rx1 - rws.x, ry), theme.amber, rew);
        }
        std::string nsum = oq.needsSummary;
        const std::string sTag = FormatSlotsTag(oq.totalSlots, oq.hasLogs);
        if (!sTag.empty()) nsum += " · " + sTag;
        dl->AddText(bm.fSmall, bm.szSmall, ImVec2(rx0 + 13.0f * s, ry), theme.textMuted,
                    FitText(bm.fSmall, bm.szSmall, nsum, rx1 - rewW - (rx0 + 13.0f * s)).c_str());
        ry += bm.szSmall + 4.0f * s;
        DrawHairline(dl, rx0, rx1, ry, theme);
        ry += 5.0f * s;
    }

    return res;
}

BoardPageResult DrawMissionProgressionTab(ImDrawList* dl, const BoardMetrics& bm,
                                          const SaveState& save, const MapLogistics& logi,
                                          int boardPage, const UiThemeColors& theme,
                                          const BoardNavState* boardNav = nullptr,
                                          const RoutePlannerState* planner = nullptr,
                                          OverlayFeedback* feedback = nullptr) {
    const float s = bm.uiScale;
    const float lx = bm.pmin.x + bm.pad;
    const float splitX = bm.pmin.x + bm.bw * 0.5f;
    const float lrx = splitX - 14.0f * s;
    const float rx0 = splitX + 14.0f * s;
    const float rx1 = bm.pmax.x - bm.pad;

    const MissionFilter filter = boardNav ? boardNav->missionFilter : MissionFilter::All;
    float contentTopY = bm.bodyTopY;
    {
        char fbuf[112];
        if (boardNav && filter != MissionFilter::All) {
            std::snprintf(fbuf, sizeof(fbuf),
                          "FILTER: %s  (F cycle · Backspace reset)  ·  Enter pin/unpin to route",
                          MissionFilterLabel(filter));
        } else {
            std::snprintf(fbuf, sizeof(fbuf),
                          "MISSION PICKER  ·  Up/Dn Select · Enter Pin to Route · F Filter");
        }
        DrawBadge(dl, bm.fSmall, bm.bsz, ImVec2(lx, contentTopY), fbuf, theme.bgPill,
                  (filter != MissionFilter::All) ? theme.amber : theme.cyan,
                  ScaleAlpha((filter != MissionFilter::All) ? theme.amber : theme.cyan, 0.55f));
        contentTopY += bm.bsz + 10.0f * s;
    }

    dl->AddLine(ImVec2(splitX, contentTopY), ImVec2(splitX, bm.bodyMaxY), theme.divider, 1.0f);

    BoardPageResult res;
    std::vector<const MissionBoardEntry*> filtered;
    filtered.reserve(logi.progression.missions.size());
    for (const MissionBoardEntry& m : logi.progression.missions) {
        if (filter == MissionFilter::PickedUp &&
            m.lifecycle != MissionLifecycle::Tracked && m.lifecycle != MissionLifecycle::PickedUp) {
            continue;
        }
        if (filter == MissionFilter::Ready &&
            m.lifecycle != MissionLifecycle::ContractReady &&
            m.lifecycle != MissionLifecycle::AvailableAtGiver) {
            continue;
        }
        if (filter == MissionFilter::Locked && m.lifecycle != MissionLifecycle::Locked) {
            continue;
        }
        filtered.push_back(&m);
    }

    if (filtered.empty()) {
        dl->AddText(bm.fReg, bm.szReg, ImVec2(lx, contentTopY + 4.0f * s), theme.textMuted,
                    filter == MissionFilter::All ? "No open missions on this map."
                                                 : "No missions match this filter (press F).");
        return res;
    }

    const float availH = std::max(80.0f * s, bm.bodyMaxY - contentTopY);
    const size_t perCol =
        std::max<size_t>(3, static_cast<size_t>(availH / (bm.szReg + bm.szSmall + 22.0f * s)));
    const size_t perPage = perCol * 2;
    res.totalPages =
        static_cast<int>(std::max<size_t>(1, (filtered.size() + perPage - 1) / perPage));
    res.curPage = ClampBoardPage(boardPage, res.totalPages);
    const size_t mStart = std::min(filtered.size(), static_cast<size_t>(res.curPage) * perPage);
    const size_t mEnd = std::min(filtered.size(), mStart + perPage);
    std::vector<const MissionBoardEntry*> items(filtered.begin() + static_cast<ptrdiff_t>(mStart),
                                                filtered.begin() + static_cast<ptrdiff_t>(mEnd));
    if (feedback) {
        feedback->missionRowQuestIds.clear();
        feedback->missionRowTitles.clear();
        feedback->missionRowPinned.clear();
        feedback->missionRowSelectable.clear();
        for (const MissionBoardEntry* m : items) {
            feedback->missionRowQuestIds.push_back(m->questId);
            feedback->missionRowTitles.push_back(m->title);
            feedback->missionRowPinned.push_back(IsQuestPinnedInPlanner(planner, m->questId) ||
                                                 IsQuestActiveInRoute(logi, m->questId));
            feedback->missionRowSelectable.push_back(m->lifecycle != MissionLifecycle::Locked &&
                                                     m->lifecycle != MissionLifecycle::Completed);
        }
    }
    const int focusedIdx =
        (boardNav && !items.empty())
            ? std::clamp(boardNav->selectedRow, 0, static_cast<int>(items.size()) - 1)
            : -1;
    const size_t mid = (items.size() + 1) / 2;
    DrawMissionColumn(dl, items, 0, mid, lx, lrx, contentTopY + 2.0f * s, bm.bodyMaxY, save, bm,
                      theme, focusedIdx, planner, logi);
    DrawMissionColumn(dl, items, mid, items.size(), rx0, rx1, contentTopY + 2.0f * s, bm.bodyMaxY,
                      save, bm, theme, focusedIdx, planner, logi);
    return res;
}

BoardPageResult DrawWorldFleetTab(ImDrawList* dl, const BoardMetrics& bm, const SaveState& save,
                                  const StringTable& strings, const MapLogistics& logi,
                                  int boardPage, const UiThemeColors& theme) {
    const float s = bm.uiScale;
    const float lx = bm.pmin.x + bm.pad;
    const float splitX = bm.pmin.x + bm.bw * 0.5f;
    const float lrx = splitX - 14.0f * s;
    const float rx0 = splitX + 14.0f * s;
    const float rx1 = bm.pmax.x - bm.pad;
    dl->AddLine(ImVec2(splitX, bm.bodyTopY), ImVec2(splitX, bm.bodyMaxY), theme.divider, 1.0f);

    BoardPageResult res;
    const auto& vehicles = logi.progression.vehicles;
    if (vehicles.empty()) {
        dl->AddText(bm.fReg, bm.szReg, ImVec2(lx, bm.bodyTopY + 4.0f * s), theme.textMuted,
                    "No world vehicles indexed for this map.");
        return res;
    }

    const size_t perCol =
        std::max<size_t>(4, static_cast<size_t>(bm.bodyH / (bm.szReg + bm.szSmall + 18.0f * s)));
    const size_t perPage = perCol * 2;
    res.totalPages =
        static_cast<int>(std::max<size_t>(1, (vehicles.size() + perPage - 1) / perPage));
    res.curPage = ClampBoardPage(boardPage, res.totalPages);
    const size_t vStart = std::min(vehicles.size(), static_cast<size_t>(res.curPage) * perPage);
    const size_t vEnd = std::min(vehicles.size(), vStart + perPage);
    const size_t mid = vStart + (vEnd - vStart + 1) / 2;
    DrawVehicleColumn(dl, vehicles, vStart, mid, lx, lrx, bm.bodyTopY + 2.0f * s, bm.bodyMaxY, save,
                      strings, bm, theme);
    DrawVehicleColumn(dl, vehicles, mid, vEnd, rx0, rx1, bm.bodyTopY + 2.0f * s, bm.bodyMaxY, save,
                      strings, bm, theme);
    return res;
}

BoardPageResult DrawLegendKeysTab(ImDrawList* dl, const BoardMetrics& bm, const MapLogistics& logi,
                                  const Config& cfg, ImTextureID atlasTex,
                                  const RoutePlannerState* planner, const UiContext& ctx) {
    const UiThemeColors& theme = ctx.theme;
    const float s = bm.uiScale;
    const float y = bm.bodyTopY;

    const float lx = bm.pmin.x + bm.pad;
    const float splitX = bm.pmin.x + bm.bw * 0.48f;
    const float lrx = splitX - 16.0f * s;
    const float rx0 = splitX + 16.0f * s;
    const float rx1 = bm.pmax.x - bm.pad;
    dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bm.bodyMaxY), theme.divider, 1.0f);

    // Left Half: Live Minimap Icon Taxonomy
    float ly = y;
    dl->AddText(bm.fBold, bm.szSmall, ImVec2(lx, ly), theme.cyan,
                "MINIMAP ICON LEGEND (ZOOM-STABLE)");
    ly += bm.szSmall + 8.0f * s;

    auto drawSectionHdr = [&](const char* title, ImU32 col) {
        DrawSkewedRibbon(dl, ImVec2(lx, ly + 2.0f * s), ImVec2(lx + 7.0f * s, ly + bm.bsz),
                         2.0f * s, col, ScaleAlpha(col, 0.65f), 0);
        dl->AddText(bm.fBold, bm.bsz, ImVec2(lx + 12.0f * s, ly), col, title);
        ly += bm.bsz + 7.0f * s;
    };

    struct LegendGlyphRow {
        MinimapZoneGlyph glyph;
        const char* name;
        const char* desc;
    };
    const float colHalfW = (lrx - lx - 10.0f * s) * 0.5f;
    const float rowH = 38.0f * s;
    const float nameSz = std::max(10.0f, bm.szSmall - 1.5f * s);
    const float descSz = std::max(9.5f, bm.bsz - 1.0f * s);

    auto drawGlyphGrid = [&](const LegendGlyphRow* rows, size_t count) {
        for (size_t i = 0; i < count; ++i) {
            const int col = static_cast<int>(i % 2);
            const int row = static_cast<int>(i / 2);
            const float cx0 = lx + static_cast<float>(col) * (colHalfW + 10.0f * s);
            const float ry0 = ly + static_cast<float>(row) * rowH;
            if (ry0 + rowH > bm.bodyMaxY) break;
            const ImVec2 iconC(cx0 + 13.0f * s, ry0 + 16.0f * s);
            DrawMinimapZoneIcon(dl, iconC, 9.2f * s, rows[i].glyph, 1.0f, theme);
            const float textX = cx0 + 29.0f * s;
            const float textW = colHalfW - 31.0f * s;
            dl->AddText(bm.fBold, nameSz, ImVec2(textX, ry0 + 2.0f * s), theme.textPrimary,
                        FitText(bm.fBold, nameSz, rows[i].name, textW).c_str());
            dl->AddText(bm.fSmall, descSz, ImVec2(textX, ry0 + 19.0f * s), theme.textMuted,
                        FitText(bm.fSmall, descSz, rows[i].desc, textW).c_str());
        }
        ly += static_cast<float>((count + 1) / 2) * rowH + 6.0f * s;
    };

    drawSectionHdr("TIER 2B · ESSENTIAL RIG SERVICES", theme.amber);
    static constexpr LegendGlyphRow kServiceRows[4] = {
        {MinimapZoneGlyph::Fuel, "Fuel Station", "Refuel stop & fuel trailers"},
        {MinimapZoneGlyph::Garage, "Garage", "Repair, tune & recover rig"},
        {MinimapZoneGlyph::TrailerStore, "Trailer Store", "Buy, hitch & sell trailers"},
        {MinimapZoneGlyph::Gateway, "Map Gateway", "Tunnel to linked region map"},
    };
    drawGlyphGrid(kServiceRows, 4);

    DrawHairline(dl, lx, lrx, ly - 2.0f * s, theme);
    ly += 6.0f * s;
    drawSectionHdr("TIER 2A · CARGO & EXPLORATION", theme.emerald);
    static constexpr LegendGlyphRow kLogisticsRows[4] = {
        {MinimapZoneGlyph::Warehouse, "Warehouse", "Bulk cargo loading bay"},
        {MinimapZoneGlyph::CraftYard, "Craft Yard", "Convert materials to cargo"},
        {MinimapZoneGlyph::Watchtower, "Watchtower", "Unexplored map tower"},
        {MinimapZoneGlyph::Upgrade, "Upgrade", "Uncollected vehicle part"},
    };
    drawGlyphGrid(kLogisticsRows, 4);

    DrawHairline(dl, lx, lrx, ly - 2.0f * s, theme);
    ly += 6.0f * s;
    drawSectionHdr("TIER 4 · ACTIVE NAVIGATION & ALERTS", theme.cyan);
    if (ly + 42.0f * s <= bm.bodyMaxY) {
        const ImVec2 s1(lx + 13.0f * s, ly + 16.0f * s);
        dl->AddCircleFilled(s1, 10.0f * s, theme.bgBadgeDark, 20);
        dl->AddCircle(s1, 10.0f * s, theme.amber, 20, 2.1f);
        const ImVec2 oneSz = bm.fBold->CalcTextSizeA(bm.bsz, 20.0f * s, 0.0f, "1");
        dl->AddText(bm.fBold, bm.bsz, ImVec2(s1.x - oneSz.x * 0.5f, s1.y - oneSz.y * 0.5f),
                    theme.amber, "1");
        dl->AddText(bm.fBold, nameSz, ImVec2(lx + 29.0f * s, ly + 2.0f * s), theme.textPrimary,
                    "Active Route Stop");
        dl->AddText(bm.fSmall, descSz, ImVec2(lx + 29.0f * s, ly + 19.0f * s), theme.textMuted,
                    "Numbered next pickup/drop");

        const float x2 = lx + colHalfW + 10.0f * s;
        const ImVec2 s2(x2 + 13.0f * s, ly + 16.0f * s);
        dl->AddCircleFilled(s2, 10.0f * s, ScaleAlpha(theme.danger, 0.25f), 16);
        DrawShape(dl, s2, 6.2f * s, theme.danger, MarkerShape::Diamond, theme);
        dl->AddText(bm.fBold, nameSz, ImVec2(x2 + 29.0f * s, ly + 2.0f * s), theme.textPrimary,
                    "Spilled Cargo / Blocker");
        dl->AddText(bm.fSmall, descSz, ImVec2(x2 + 29.0f * s, ly + 19.0f * s), theme.textMuted,
                    "Lost crate or roadblock");
        ly += 42.0f * s;
    }
    if (ly + 108.0f * s <= bm.bodyMaxY) {
        DrawHairline(dl, lx, lrx, ly - 2.0f * s, theme);
        ly += 6.0f * s;
        drawSectionHdr("ROUTE SURFACE & BREADCRUMB LINES", theme.textSecondary);
        const ImVec2 swMin(lx, ly);
        const ImVec2 swMax(lrx, std::min(bm.bodyMaxY - 2.0f * s, ly + 86.0f * s));
        DrawChamferedPanel(dl, swMin, swMax, ChamferSpec{3.0f * s, 10.0f * s, 3.0f * s, 6.0f * s},
                           PanelMaterial::Carbon, 1.0f, theme.borderStrong, false, 0, atlasTex,
                           ctx.layout.DisplaySize(), false, true);
        struct LineSwatch {
            ImU32 col;
            bool dashed;
            const char* title;
            const char* sub;
        };
        const LineSwatch kSwatches[4] = {
            {theme.surfaceTarmacLegend, false, "Tarmac / Paved", "Fastest road surface"},
            {theme.surfaceDirtLegend, false, "Dirt / Gravel", "Standard off-road pace"},
            {theme.surfaceMudLegend, false, "Mud / Deep Bog", "Slow terrain · 2.8x ETA"},
            {theme.breadcrumbLegend, true, "Heat Breadcrumbs", "Past mud & >=15° tilt"},
        };
        const float swHalfW = (swMax.x - swMin.x - 24.0f * s) * 0.5f;
        const float swSubSz = std::max(9.0f, bm.bsz - 1.5f * s);
        for (int si = 0; si < 4; ++si) {
            const int sc = si % 2;
            const int sr = si / 2;
            const float sx0 = swMin.x + 12.0f * s + static_cast<float>(sc) * (swHalfW + 10.0f * s);
            const float sy0 = swMin.y + 8.0f * s + static_cast<float>(sr) * 37.0f * s;
            const float lineY = sy0 + 14.0f * s;
            if (kSwatches[si].dashed) {
                for (int di = 0; di < 3; ++di) {
                    const float dx0 = sx0 + static_cast<float>(di) * 8.5f * s;
                    dl->AddLine(ImVec2(dx0, lineY), ImVec2(dx0 + 5.0f * s, lineY),
                                kSwatches[si].col, 2.8f);
                }
            } else {
                dl->AddLine(ImVec2(sx0, lineY), ImVec2(sx0 + 23.0f * s, lineY), theme.bgCrateBorder,
                            5.2f);
                dl->AddLine(ImVec2(sx0, lineY), ImVec2(sx0 + 23.0f * s, lineY), kSwatches[si].col,
                            2.8f);
            }
            const float tx0 = sx0 + 30.0f * s;
            const float tw = swHalfW - 32.0f * s;
            dl->AddText(bm.fBold, bm.bsz, ImVec2(tx0, sy0 + 1.0f * s), theme.textPrimary,
                        FitText(bm.fBold, bm.bsz, kSwatches[si].title, tw).c_str());
            dl->AddText(bm.fSmall, swSubSz, ImVec2(tx0, sy0 + 16.0f * s), theme.textMuted,
                        FitText(bm.fSmall, swSubSz, kSwatches[si].sub, tw).c_str());
        }
        ly = swMax.y + 8.0f * s;
    }
    if (ly + 76.0f * s <= bm.bodyMaxY) {
        DrawHairline(dl, lx, lrx, ly - 2.0f * s, theme);
        ly += 6.0f * s;
        drawSectionHdr("REAL TERRAIN HAZARD MARKERS", theme.warn);
        struct HazardLegendRow {
            HazardKind kind;
            const char* name;
            const char* desc;
        };
        const HazardLegendRow kHazardRows[4] = {
            {HazardKind::DeepMud, "Deep Mud", "MUD / WINCH"},
            {HazardKind::DeepWater, "Deep Water", "WATER / SNORKEL"},
            {HazardKind::HeavySnow, "Heavy Snow", "SNOW / CHAINS"},
            {HazardKind::SteepSlope, "Steep Slope", "STEEP GRADE"},
        };
        for (int hi = 0; hi < 4; ++hi) {
            const int hc = hi % 2;
            const int hr = hi / 2;
            const float cx0 = lx + static_cast<float>(hc) * (colHalfW + 10.0f * s);
            const float ry0 = ly + static_cast<float>(hr) * 34.0f * s;
            RouteHazardPoint hp;
            hp.kind = kHazardRows[hi].kind;
            hp.severity = 0.85f;
            DrawMinimapHazardMarker(dl, s * 1.15f, ImVec2(cx0 + 13.0f * s, ry0 + 15.0f * s), hp,
                                    theme, 1.0f);
            const float textX = cx0 + 29.0f * s;
            const float textW = colHalfW - 31.0f * s;
            dl->AddText(bm.fBold, nameSz, ImVec2(textX, ry0 + 2.0f * s), theme.textPrimary,
                        FitText(bm.fBold, nameSz, kHazardRows[hi].name, textW).c_str());
            dl->AddText(bm.fSmall, descSz, ImVec2(textX, ry0 + 19.0f * s), theme.textMuted,
                        FitText(bm.fSmall, descSz, kHazardRows[hi].desc, textW).c_str());
        }
        ly += 2.0f * 34.0f * s + 6.0f * s;
    }

    // Right Half: Live Bound Hotkeys + Active Config Status
    float ry = y;
    dl->AddText(bm.fBold, bm.szSmall, ImVec2(rx0, ry), theme.amber, "CONTROLS & LIVE CONFIGURATION");
    ry += bm.szSmall + 8.0f * s;

    struct BoundKeyRow {
        std::string key;
        const char* label;
        ImU32 accent;
    };
    const std::string zoomInK = FormatVirtualKeyName(cfg.hotkeyZoomIn);
    const std::string zoomOutK = FormatVirtualKeyName(cfg.hotkeyZoomOut);
    const std::string prevTabK = FormatVirtualKeyName(cfg.hotkeyBoardPrevTab);
    const std::string nextTabK = FormatVirtualKeyName(cfg.hotkeyBoardNextTab);

    const BoundKeyRow kHudKeys[] = {
        {FormatVirtualKeyName(cfg.hotkeyCyclePreset),
         "Cycle HUD Preset (Full / Focused / Min / Hide)", theme.amber},
        {FormatVirtualKeyName(cfg.hotkeyCycleZoom),
         "Cycle Zoom (Cruising Auto / 520m / Full Map)", theme.cyan},
        {zoomInK + " / " + zoomOutK, "Manual Minimap Zoom In / Out", theme.cyan},
        {FormatVirtualKeyName(cfg.hotkeyToggleRotate), "Toggle Heading-Up / North-Up",
         theme.textPrimary},
        {FormatVirtualKeyName(cfg.hotkeyCycleCorner), "Move Minimap Corner", theme.textPrimary},
        {FormatVirtualKeyName(cfg.hotkeyToggleMinimap) + " / " +
             FormatVirtualKeyName(cfg.hotkeyToggleQuest),
         "Toggle Minimap / Co-Driver & Cargo HUD", theme.textPrimary},
        {FormatVirtualKeyName(cfg.hotkeyToggleBoard) + " · " + prevTabK + "/" + nextTabK,
         "Dispatch Board · Switch Tabs (Esc closes)", theme.amber},
        {FormatVirtualKeyName(cfg.hotkeyReload), "Reload VXNQRQoL.ini Live", theme.emerald},
    };
    const BoundKeyRow kRouteKeys[] = {
        {FormatAltChordName(cfg.hotkeyCycleRouteMode),
         "Toggle Mission Focus / Bulk Hauling Mode", theme.cyan},
        {"ALT+1..4", "Toggle Quick-Win Job into Multi-Stop Route", theme.emerald},
        {"ALT+A", "Auto-Bundle Nearby Compatible Jobs", theme.emerald},
        {"ALT+L", "Lock / Unlock Current Route Plan", theme.amber},
        {"ALT+S", "Cycle Cargo Slot Budget (Auto / 2..8 / Unlim)", theme.cyan},
        {"ALT+O", "Allow Loose Overpack Beyond Bed Slots", theme.warn},
        {"ALT+N / R", "Mark Pickup Loaded / Reset Loaded Flags", theme.textPrimary},
        {"ALT+C", "Clear All Bundled Route Stops", theme.warn},
    };

    auto drawKeyList = [&](const char* heading, ImU32 headCol, const BoundKeyRow* list,
                           size_t count) {
        dl->AddText(bm.fBold, bm.bsz, ImVec2(rx0, ry), headCol, heading);
        ry += bm.bsz + 5.0f * s;
        const float capFont = std::max(13.0f * s, bm.bsz - 1.5f * s);
        const float rowStep = capFont + 9.0f * s;
        const float keyColW = 94.0f * s;
        for (size_t i = 0; i < count; ++i) {
            if (ry + rowStep > bm.bodyMaxY - 62.0f * s) break;
            const BoundKeyRow& kr = list[i];
            const ImVec2 ks = bm.fBold->CalcTextSizeA(capFont, keyColW + 12.0f * s, 0.0f, kr.key.c_str());
            const float capW = std::min(keyColW, std::max(64.0f * s, ks.x + 12.0f * s));
            const float capH = capFont + 4.5f * s;
            const ImVec2 c0(rx0, ry);
            const ImVec2 c1(rx0 + capW, ry + capH);
            dl->AddRectFilled(c0, c1, theme.bgKeycapBoard, 2.5f);
            dl->AddRect(c0, c1, ScaleAlpha(kr.accent, 0.58f), 2.5f, 0, 1.0f);
            dl->AddText(bm.fBold, capFont,
                        ImVec2(c0.x + (capW - ks.x) * 0.5f, c0.y + (capH - ks.y) * 0.5f), kr.accent,
                        kr.key.c_str());
            const float descX = rx0 + keyColW + 12.0f * s;
            dl->AddText(bm.fSmall, capFont + 0.5f * s, ImVec2(descX, c0.y + 1.5f * s),
                        theme.textSecondary,
                        FitText(bm.fSmall, capFont + 0.5f * s, kr.label, rx1 - descX).c_str());
            ry += rowStep;
        }
        ry += 5.0f * s;
    };

    drawKeyList("HUD & MINIMAP", theme.cyan, kHudKeys, std::size(kHudKeys));
    DrawHairline(dl, rx0, rx1, ry - 2.0f * s, theme);
    ry += 4.0f * s;
    drawKeyList("ROUTE DISPATCH (WHILE DRIVING OR STOPPED)", theme.emerald, kRouteKeys,
                std::size(kRouteKeys));

    if (ry + 52.0f * s <= bm.bodyMaxY) {
        const ImVec2 smin(rx0, bm.bodyMaxY - 52.0f * s);
        const ImVec2 smax(rx1, bm.bodyMaxY - 2.0f * s);
        DrawChamferedPanel(dl, smin, smax, ChamferSpec{3.0f * s, 10.0f * s, 3.0f * s, 6.0f * s},
                           PanelMaterial::Carbon, 1.0f, theme.cyan, true, 0, atlasTex,
                           ctx.layout.DisplaySize(), false, true);
        static constexpr const char* kPresets[4] = {"Full", "Focused", "Minimal", "Hidden"};
        static constexpr const char* kZooms[3] = {"Cruising", "Regional 520m", "Full Map"};
        static constexpr const char* kCorners[4] = {"Top-R", "Top-L", "Bot-R", "Bot-L"};
        const int pIdx = std::clamp(cfg.hudPreset, 0, 3);
        const int zIdx = std::clamp(cfg.minimapZoomStep, 0, 2);
        const int cIdx = std::clamp(cfg.minimapCorner, 0, 3);
        char st1[128];
        std::snprintf(st1, sizeof(st1), "HUD: %s  ·  Zoom: %s (%dm)  ·  %s  ·  %s", kPresets[pIdx],
                      kZooms[zIdx], static_cast<int>(std::lround(cfg.zoomMeters)),
                      cfg.rotateWithPlayer ? "Heading-Up" : "North-Up", kCorners[cIdx]);
        const bool autoOn = planner && planner->autoBundle;
        const bool lockOn = (planner && planner->locked) || logi.route.locked;
        const bool overOn = planner && planner->allowOverpack;
        const int budget = planner ? planner->slotBudget : cfg.routeSlotBudget;
        const std::string budStr =
            (planner && !planner->slotBudgetManual)
                ? "Auto"
                : (budget > 0 ? (std::to_string(budget) + "s") : "Unlim");
        const float stSz = std::max(10.0f, bm.bsz - 0.5f * s);
        dl->AddText(bm.fBold, stSz, ImVec2(smin.x + 12.0f * s, smin.y + 6.0f * s), theme.textPrimary,
                    FitText(bm.fBold, stSz, st1, smax.x - smin.x - 24.0f * s).c_str());
        const float chipSz = std::max(12.0f * s, bm.bsz - 2.0f * s);
        float cx = smin.x + 12.0f * s;
        const float cy = smin.y + 26.0f * s;
        const auto drawStatusChip = [&](const std::string& label, ImU32 bg, ImU32 fg, ImU32 border) {
            if (cx >= smax.x - 36.0f * s) return;
            const ImVec2 ts = bm.fBold->CalcTextSizeA(chipSz, 200.0f * s, 0.0f, label.c_str());
            if (cx + ts.x + 11.0f * s > smax.x - 8.0f * s) return;
            const ImVec2 chip =
                DrawBadge(dl, bm.fBold, chipSz, ImVec2(cx, cy), label.c_str(), bg, fg, border);
            cx += chip.x + 6.0f * s;
        };
        const bool haulMode =
            (planner ? planner->routeMode : logi.route.routeMode) == RouteMode::Hauling;
        drawStatusChip(haulMode ? "BULK HAUL" : "MISSION",
                       haulMode ? ScaleAlpha(theme.cyan, 0.18f) : ScaleAlpha(theme.amber, 0.14f),
                       haulMode ? theme.cyan : theme.amber,
                       haulMode ? theme.cyan : theme.amber);
        drawStatusChip("BUDGET " + budStr, ScaleAlpha(theme.cyan, 0.14f), theme.cyan, theme.cyan);
        drawStatusChip(autoOn ? "AUTO ON" : "AUTO OFF",
                       autoOn ? ScaleAlpha(theme.emerald, 0.15f) : theme.bgPill,
                       autoOn ? theme.emerald : theme.textMuted,
                       autoOn ? theme.emerald : theme.border);
        drawStatusChip(lockOn ? "PLAN LOCKED" : "LOCK OFF",
                       lockOn ? ScaleAlpha(theme.warn, 0.18f) : theme.bgPill,
                       lockOn ? theme.warn : theme.textMuted, lockOn ? theme.warn : theme.border);
        drawStatusChip(overOn ? "OVERPACK ON" : "OVERPACK OFF",
                       overOn ? ScaleAlpha(theme.amber, 0.16f) : theme.bgPill,
                       overOn ? theme.amber : theme.textMuted,
                       overOn ? theme.amber : theme.border);
    }

    return BoardPageResult{1, 0};
}

void DrawBoardFooter(ImDrawList* dl, const BoardMetrics& bm, const Config& cfg, int tab,
                     const BoardPageResult& pg, const SessionHaulStats* session,
                     const UiThemeColors& theme) {
    const float s = bm.uiScale;
    char hintBuf[144];
    if (tab == kBoardTabSettings) {
        std::snprintf(hintBuf, sizeof(hintBuf),
                      "Up/Dn Select · Lt/Rt Adjust · Enter Toggle/Rebind · Bksp Reset · Tab Cat · [ ] Tab · Esc Close");
    } else if (tab == kBoardTabLegend) {
        std::snprintf(hintBuf, sizeof(hintBuf), "[ ] or / Switch Tab  ·  %s Settings  ·  %s / Esc Close",
                      FormatVirtualKeyName(cfg.hotkeyToggleSettings).c_str(),
                      FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    } else if (tab == kBoardTabMissions) {
        std::snprintf(hintBuf, sizeof(hintBuf),
                      "Page %d/%d  ·  Up/Dn · Enter Pin to Route  ·  F Filter  ·  [ ] Tab  ·  %s Close",
                      pg.curPage + 1, pg.totalPages,
                      FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    } else if (tab == kBoardTabCargoGrid) {
        const std::string modeCap = FormatAltChordName(cfg.hotkeyCycleRouteMode);
        std::snprintf(hintBuf, sizeof(hintBuf),
                      "Up/Dn Leg · Enter Toggle · H Hub · S Scope · %s Mode · [ ] Tab · %s Close",
                      modeCap.c_str(), FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    } else {
        std::snprintf(hintBuf, sizeof(hintBuf),
                      "Page %d/%d  ·  [ ] or / Tab  ·  PgUp/PgDn  ·  %s / Esc Close",
                      pg.curPage + 1, pg.totalPages,
                      FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    }
    const ImVec2 hPos(bm.pmin.x + bm.pad, bm.pmax.y - bm.bsz - 10.0f * s);
    dl->AddText(bm.fSmall, bm.bsz, hPos, theme.textMuted, hintBuf);
    if (tab != kBoardTabLegend && tab != kBoardTabSettings && pg.totalPages > 1) {
        const ImVec2 hs = bm.fSmall->CalcTextSizeA(bm.bsz, 480.0f * s, 0.0f, hintBuf);
        float pipX = hPos.x + hs.x + 14.0f * s;
        const float pipY = hPos.y + bm.bsz * 0.52f;
        const int maxPips = std::min(pg.totalPages, 12);
        for (int pi = 0; pi < maxPips; ++pi) {
            const bool cur = (pi == pg.curPage);
            const float pw = (cur ? 14.0f : 6.0f) * s;
            if (pipX + pw > bm.pmax.x - bm.pad - 220.0f * s) break;
            dl->AddRectFilled(ImVec2(pipX, pipY - 2.5f * s), ImVec2(pipX + pw, pipY + 2.5f * s),
                              cur ? theme.amber : IM_COL32(148, 163, 184, 96), 2.5f * s);
            pipX += pw + 4.0f * s;
        }
    }

    if (tab != kBoardTabSettings && session &&
        (session->missionsCompleted > 0 || session->cargoUnitsDelivered > 0 ||
         session->watchpointsFound > 0 || session->upgradesFound > 0 ||
         session->distanceDrivenMeters >= 50.0f)) {
        std::string sess = "SESSION: ";
        bool needSep = false;
        auto addPart = [&](const std::string& part) {
            if (needSep) sess += " · ";
            sess += part;
            needSep = true;
        };
        if (session->missionsCompleted > 0) {
            addPart(std::to_string(session->missionsCompleted) +
                    (session->missionsCompleted == 1 ? " JOB" : " JOBS"));
        }
        if (session->cargoUnitsDelivered > 0) {
            addPart(std::to_string(session->cargoUnitsDelivered) + " CARGO");
        }
        if (session->watchpointsFound > 0) {
            addPart(std::to_string(session->watchpointsFound) + " WT");
        }
        if (session->upgradesFound > 0) {
            addPart(std::to_string(session->upgradesFound) + " UPG");
        }
        if (session->distanceDrivenMeters >= 50.0f) {
            addPart(FormatDist(session->distanceDrivenMeters, bm.metric));
        }
        const ImVec2 ss = bm.fSmall->CalcTextSizeA(bm.bsz, 460.0f * s, 0.0f, sess.c_str());
        dl->AddText(bm.fBold, bm.bsz,
                    ImVec2(bm.pmax.x - bm.pad - ss.x, bm.pmax.y - bm.bsz - 10.0f * s),
                    theme.emerald, sess.c_str());
    }
}

}  // namespace

int DrawLogisticsBoard(ImDrawList* dl, const LevelInfo& level, const SaveState& save,
                       const StringTable& strings, const MapLogistics& logi, const Config& cfg,
                       const UiFonts& fonts, int boardPage, ImTextureID blurTex,
                       ImTextureID atlasTex, const UiContext& ctx,
                       const SessionHaulStats* session, const RoutePlannerState* planner,
                       HudRuntimeState::BoardState* boardState, const BoardNavState* boardNav,
                       Config* mutableCfg, OverlayFeedback* feedback) {
    const ImGuiIO& io = ImGui::GetIO();
    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float s = layout.uiScale;

    BoardMetrics bm;
    bm.uiScale = s;
    bm.dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    bm.metric = save.metricSystem;
    bm.fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    bm.fBold = fonts.bold ? fonts.bold : bm.fReg;
    bm.fSmall = fonts.small ? fonts.small : bm.fReg;
    bm.szReg = layout.ScaleFont(bm.fReg->FontSize > 0 ? bm.fReg->FontSize : 22.0f);
    bm.szBold = layout.ScaleFont(bm.fBold->FontSize > 0 ? bm.fBold->FontSize : 26.0f);
    bm.szSmall = layout.ScaleFont(bm.fSmall->FontSize > 0 ? bm.fSmall->FontSize : 19.0f);
    bm.bsz = std::max(13.5f * s, bm.szSmall - 3.0f * s);

    const int tab = std::clamp(cfg.boardTab, 0, kBoardTabCount - 1);
    const bool wasOpenPrev = boardState ? boardState->wasOpen : true;
    if (boardState) {
        if (!wasOpenPrev) {
            if (!boardState->openSpring.initialized || bm.dt <= 0.001f) {
                boardState->openSpring.Snap(1.0f);
                boardState->tabElapsedSec = 1.0f;
            } else {
                if (boardState->openSpring.value < 0.55f) {
                    boardState->openSpring.Snap(0.55f);
                }
                boardState->openSpring.Step(1.0f, bm.dt, 625.0f, 50.0f, 0.005f, 0.02f);
                boardState->tabElapsedSec = bm.dt;
            }
            boardState->lastTab = tab;
            boardState->wasOpen = true;
        } else {
            boardState->openSpring.Step(1.0f, bm.dt, 625.0f, 50.0f, 0.005f, 0.02f);
            if (tab != boardState->lastTab) {
                boardState->lastTab = tab;
                boardState->tabElapsedSec = (bm.dt <= 0.001f) ? 1.0f : bm.dt;
            } else if (boardState->tabElapsedSec < 1.0f) {
                boardState->tabElapsedSec =
                    (bm.dt <= 0.001f) ? 1.0f : std::min(1.0f, boardState->tabElapsedSec + bm.dt);
            }
        }
        bm.openEase = std::clamp(boardState->openSpring.value, 0.55f, 1.0f);
        bm.tabElapsed = boardState->tabElapsedSec;
    }

    // Scale board proportionally with uiScale across 720p / 1080p / 1440p / 4K inside safe-zone
    const float marginX = 80.0f * std::min(1.0f, s);
    const float marginY = 96.0f * std::min(1.0f, s);
    bm.bw = std::min(1120.0f * s, std::max(320.0f, layout.safeW - marginX));
    bm.bh = std::min(620.0f * s, std::max(240.0f, layout.displayH - marginY));
    const float ySlide = (1.0f - bm.openEase) * 8.0f * s;
    bm.pmin = ImVec2(layout.safeCenterX - bm.bw * 0.5f, (layout.displayH - bm.bh) * 0.5f + ySlide);
    bm.pmax = ImVec2(bm.pmin.x + bm.bw, bm.pmin.y + bm.bh);
    bm.pad = 18.0f * s;

    dl->AddRectFilled(ImVec2(0, 0), layout.DisplaySize(), theme.modalBackdrop);
    DrawChamferedPanel(dl, bm.pmin, bm.pmax,
                       ChamferSpec{6.0f * s, 20.0f * s, 6.0f * s, 20.0f * s}, PanelMaterial::Topo,
                       1.0f, theme.amber, true, blurTex, atlasTex, layout.DisplaySize(), true,
                       true);

    bm.bodyTopY = DrawBoardHeader(dl, bm, level, strings, logi, tab, wasOpenPrev, atlasTex,
                                  boardState, theme);
    bm.bodyMaxY = bm.pmax.y - 30.0f * s;
    bm.bodyH = std::max(100.0f * s, bm.bodyMaxY - bm.bodyTopY);

    BoardPageResult pg;
    if (tab == kBoardTabCargoGrid) {
        pg = DrawCargoGridTab(dl, bm, logi, cfg, boardPage, atlasTex, boardState, planner,
                              boardNav, ctx);
    } else if (tab == kBoardTabMissions) {
        pg = DrawMissionProgressionTab(dl, bm, save, logi, boardPage, theme, boardNav, planner,
                                       feedback);
    } else if (tab == kBoardTabFleet) {
        pg = DrawWorldFleetTab(dl, bm, save, strings, logi, boardPage, theme);
    } else if (tab == kBoardTabSettings) {
        static const BoardNavState kDefaultNav{};
        Config cfgCopy = cfg;
        Config& targetCfg = mutableCfg ? *mutableCfg : cfgCopy;
        DrawSettingsBoardTab(dl, ImVec2(bm.pmin.x + bm.pad, bm.bodyTopY),
                             ImVec2(bm.pmax.x - bm.pad, bm.bodyMaxY), targetCfg,
                             boardNav ? *boardNav : kDefaultNav, fonts, s, atlasTex);
        pg = BoardPageResult{1, 0};
    } else {
        pg = DrawLegendKeysTab(dl, bm, logi, cfg, atlasTex, planner, ctx);
    }

    DrawBoardFooter(dl, bm, cfg, tab, pg, session, theme);
    return pg.totalPages;
}

}  // namespace ui_internal

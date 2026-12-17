// SPDX-License-Identifier: MIT
// Top-level SnowRunner HUD orchestrator & ImGui theme entrypoint.
// Cohesive panel renderers live under src/ui/{primitives,minimap,compass_bar,cargo_bay,
// stopped_drawer,dispatch_board,toasts}.cpp.
#include "ui.h"
#include "copilot_advisors.h"
#include "game/ssl_schema.h"
#include "ui/internal.h"

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

namespace {

using ui_art::DrawDirectionalTipHalo;
using ui_art::kTwoPi;
using namespace ui_internal;

void SyncPlannerLevelAndCompletion(RoutePlannerState* planner, const LevelInfo* level,
                                   const SaveState& save) {
    if (!planner || !level || !level->loaded) return;
    if (planner->levelId != level->id) {
        planner->levelId = level->id;
        planner->selectedKeys.clear();
        planner->excludedKeys.clear();
        planner->bulkHubOverrideZoneId.clear();
        planner->visitedPickupKeys.clear();
        planner->dwellKey.clear();
        planner->dwellSeconds = 0.0f;
        ++planner->revision;
    }
    for (auto it = planner->selectedKeys.begin(); it != planner->selectedKeys.end();) {
        const size_t nl = it->find('\n');
        const std::string qid = (nl == std::string::npos) ? *it : it->substr(0, nl);
        if (!qid.empty() && save.HasFinishedQuest(qid)) {
            it = planner->selectedKeys.erase(it);
            ++planner->revision;
        } else {
            ++it;
        }
    }
    for (auto it = planner->excludedKeys.begin(); it != planner->excludedKeys.end();) {
        const size_t nl = it->find('\n');
        const std::string qid = (nl == std::string::npos) ? *it : it->substr(0, nl);
        if (!qid.empty() && save.HasFinishedQuest(qid)) {
            it = planner->excludedKeys.erase(it);
            ++planner->revision;
        } else {
            ++it;
        }
    }
}

void PopulateOverlayFeedback(OverlayFeedback* feedback, const MapLogistics& logi,
                             const CoPilotAdvisoryBundle* advisories) {
    if (!feedback) return;
    feedback->quickWinKeys.clear();
    feedback->quickWinTitles.clear();
    feedback->quickWinSelected.clear();
    feedback->routeAllocKeys.clear();
    feedback->routeAllocTitles.clear();
    feedback->routeAllocSelected.clear();
    feedback->missionRowQuestIds.clear();
    feedback->missionRowTitles.clear();
    feedback->missionRowPinned.clear();
    feedback->missionRowSelectable.clear();
    feedback->bulkHubIds.clear();
    feedback->bulkHubNames.clear();
    feedback->activePickupKey.clear();
    feedback->activePickupZone.clear();
    feedback->bridgeFirstKey.clear();
    feedback->bridgeFirstTitle.clear();
    feedback->maxBoardPage = 0;
    for (const TripSuggestion& qw : logi.quickWins) {
        feedback->quickWinKeys.push_back(qw.key);
        feedback->quickWinTitles.push_back(qw.questTitle);
        feedback->quickWinSelected.push_back(qw.selected);
    }
    for (const BulkHubOption& hub : logi.bulkHubOptions) {
        feedback->bulkHubIds.push_back(hub.zoneId);
        feedback->bulkHubNames.push_back(hub.zoneName);
    }
    if (logi.loadPlan.valid) {
        for (const LoadPlanItem& li : logi.loadPlan.items) {
            for (const LoadPlanAllocation& alloc : li.allocations) {
                feedback->routeAllocKeys.push_back(alloc.tripKey);
                feedback->routeAllocTitles.push_back(alloc.questTitle + " (" + li.cargoName + ")");
                feedback->routeAllocSelected.push_back(alloc.selected);
            }
        }
    }
    if (logi.route.active && logi.route.activeStopIndex >= 0 &&
        logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size())) {
        const RouteStop& activeStop =
            logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        if (activeStop.kind == RouteStopKind::Pickup && !activeStop.visitKey.empty()) {
            feedback->activePickupKey = activeStop.visitKey;
            feedback->activePickupZone = activeStop.zoneName;
        }
    }
    if (advisories && advisories->bridgeFirst.active && !advisories->bridgeFirst.bundleKey.empty()) {
        feedback->bridgeFirstKey = advisories->bridgeFirst.bundleKey;
        feedback->bridgeFirstTitle = advisories->bridgeFirst.blockerTitle;
    }
}

bool IsNearAnyDropoff(const GameState& gs, const LevelInfo* level, const MapLogistics& logi) {
    if (!gs.valid || !level || !level->loaded) return false;
    for (const RouteStop& st : logi.route.stops) {
        if (st.kind == RouteStopKind::Dropoff &&
            std::hypot(st.x - gs.position.x, st.z - gs.position.z) <= 68.0f) {
            return true;
        }
    }
    for (const Zone& z : level->zones) {
        if ((HasType(z, "dropoff") || HasType(z, "objective_cargo") || HasType(z, "objective")) &&
            std::hypot(z.x - gs.position.x, z.z - gs.position.z) <= 68.0f) {
            return true;
        }
    }
    return false;
}

const RouteSurfaceProfile* ResolveActiveSurfaceProfile(const GameState& gs, const LevelInfo* level,
                                                       const MapLogistics& logi,
                                                       HudRuntimeState& state) {
    if (!level || !level->loaded || !gs.valid || !level->roadGrid || !level->roadGrid->loaded()) {
        return nullptr;
    }
    if (!logi.route.active || logi.route.activeStopIndex < 0 ||
        logi.route.activeStopIndex >= static_cast<int>(logi.route.stops.size())) {
        return nullptr;
    }
    const RouteStop& activeSt = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
    if (activeSt.legPoints.size() < 2) return nullptr;

    const std::string skey = std::to_string(activeSt.stepNumber) + ":" + activeSt.zoneId;
    const RouteSurfaceProfile& prof = state.surfCache.GetOrCompute(
        level->id, skey, activeSt.legPoints.size(), logi.activeBlockerMask, logi.builtBlockerMask,
        gs.position.x, gs.position.z, [&]() {
            return ComputeRouteSurfaceProfile(activeSt.legPoints, gs.position.x, gs.position.z,
                                              true, *level->roadGrid, logi.activeBlockerMask,
                                              logi.builtBlockerMask);
        });
    return (prof.totalMeters >= 15.0f) ? &prof : nullptr;
}

void UpdateStoppedDrawerState(HudRuntimeState::DrawerState& dw, const GameState& gs,
                              const Config& cfg, const LevelInfo* level, const MapLogistics& logi,
                              bool showNearby, float dt) {
    const bool haveLevel = level && level->loaded;
    if (!haveLevel || level->id != dw.tier2Level) {
        dw.tier2Level = haveLevel ? level->id : std::string{};
        dw.stoppedOpen = false;
        dw.manualPeek = false;
        dw.belowThreshSec = 0.0f;
        dw.drawerAnim = 0.0f;
        dw.drawerOpenSec = 0.0f;
        dw.drawerSpring.Reset();
    }

    const int mode = std::clamp(cfg.drawerTriggerMode, 0, 2);
    if (dw.manualPeek) {
        // Explicit Home/gamepad peek stays open at any speed until closed or invalidated.
        dw.belowThreshSec = 0.0f;
        if (!gs.valid || logi.route.locked) {
            dw.stoppedOpen = false;
            dw.manualPeek = false;
        }
    } else if (mode == 2) {
        // Manual Peek only: never auto-open; preserve hotkey-toggled stoppedOpen while valid.
        dw.belowThreshSec = 0.0f;
        if (!gs.valid || logi.route.locked) {
            dw.stoppedOpen = false;
        }
    } else if (!gs.valid || logi.route.locked || gs.speedKmh > 5.0f) {
        dw.stoppedOpen = false;
        dw.belowThreshSec = 0.0f;
    } else if (mode == 0 && gs.truckStateKnown) {
        // Smart Handbrake/Dwell mode: suppress in crane mode, quick-open on handbrake, calm dwell on full stop.
        if (gs.isCraneMode) {
            dw.stoppedOpen = false;
            dw.belowThreshSec = 0.0f;
        } else if (gs.handbrakeEngaged && gs.speedKmh < 1.5f) {
            dw.belowThreshSec += dt;
            if (dw.belowThreshSec >= 0.4f) dw.stoppedOpen = true;
        } else if (gs.speedKmh < 1.0f) {
            dw.belowThreshSec += dt;
            if (dw.belowThreshSec >= 3.0f) dw.stoppedOpen = true;
        } else {
            dw.belowThreshSec = 0.0f;
        }
    } else {
        // Legacy Speed < 3 km/h (also fallback when TruckInputState is null while parked).
        // Open quickly (0.65s) at full stop (< 1.5 km/h) so handbrake stops feel instant.
        if (gs.speedKmh < 1.5f) {
            dw.belowThreshSec += dt;
            if (dw.belowThreshSec >= 0.65f) dw.stoppedOpen = true;
        } else if (gs.speedKmh < 3.0f) {
            dw.belowThreshSec += dt;
            if (dw.belowThreshSec >= 1.5f) dw.stoppedOpen = true;
        }
    }

    const bool craneSuppressed =
        (mode == 0 && !dw.manualPeek && gs.truckStateKnown && gs.isCraneMode);
    const bool tier2Open = showNearby && haveLevel && gs.valid && !logi.route.locked &&
                           dw.stoppedOpen && !cfg.showLogisticsBoard && !craneSuppressed;
    const float targetAnim = tier2Open ? 1.0f : 0.0f;
    if (dt <= 0.001f) {
        dw.drawerSpring.Snap(targetAnim);
        dw.drawerAnim = targetAnim;
        dw.drawerOpenSec = tier2Open ? 1.0f : 0.0f;
    } else {
        dw.drawerAnim = std::clamp(
            dw.drawerSpring.Step(targetAnim, dt, 240.0f, 31.0f, 0.005f, 0.02f), 0.0f, 1.0f);
        if (tier2Open) dw.drawerOpenSec += dt;
        else dw.drawerOpenSec = 0.0f;
    }
}

void UpdateOrDrawToastOnly(ImDrawList* dl, const UiToast* toast, const Config& cfg,
                           const UiFonts& fonts, ImTextureID blurTex, ImTextureID hudAtlasTex,
                           const UiContext& ctx, HudRuntimeState& state, float dt,
                           bool allowDraw) {
    if (allowDraw && toast && toast->remainingSec > 0.0f) {
        DrawToastPill(dl, *toast, cfg, fonts, blurTex, hudAtlasTex, ctx, 0.0f, &state.toastStack);
    } else {
        state.toastStack.lastRemaining = 0.0f;
        state.toastStack.ghostFadeSec = std::max(0.0f, state.toastStack.ghostFadeSec - dt);
    }
}

}  // namespace

void ApplyUiTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 8.0f;
    style.FrameRounding = 6.0f;
    style.WindowBorderSize = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;
}

void DrawOverlay(const OverlayFrame& frame) {
    if (!frame.gs || !frame.save || !frame.cfg || !frame.strings || !frame.fonts) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    thread_local HudRuntimeState s_defaultHudState;
    HudRuntimeState& state = frame.state ? *frame.state : s_defaultHudState;

    const GameState& gs = *frame.gs;
    const SaveState& save = *frame.save;
    const Config& cfg = *frame.cfg;
    const LevelInfo* level = frame.level;
    const ImTextureID mapTex = frame.mapTex;
    const StringTable& strings = *frame.strings;
    const UiFonts& fonts = *frame.fonts;
    static const std::vector<LevelInfo> kEmptySiblings;
    const std::vector<LevelInfo>& siblings = frame.siblings ? *frame.siblings : kEmptySiblings;
    RoutePlannerState* planner = frame.planner;
    OverlayFeedback* feedback = frame.feedback;
    const UiToast* toast = frame.toast;
    const std::vector<WorldVehicleEntry>* worldVehicles = frame.worldVehicles;
    const MapLogistics* precomputedLogi = frame.precomputedLogi;
    const int boardPage = frame.boardPage;
    const ImTextureID blurTex = frame.blurTex;
    const ImTextureID hudAtlasTex = frame.hudAtlasTex;

    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    UiContext ctx{BuildThemeColors(cfg.colorTheme), ComputeLayoutMetrics(io.DisplaySize, cfg)};
    ctx.layout.fontBakedScale = std::max(0.5f, fonts.bakedScale);
    const ImTextureID effBlur = cfg.frostedGlass ? blurTex : static_cast<ImTextureID>(0);

    const bool haveLevel = level && level->loaded;
    const bool presetHidden = (cfg.hudPreset == 3);
    const bool showMinimap = !presetHidden && cfg.minimapEnabled;
    const bool showStatus = !presetHidden && cfg.hudPreset == 0 && cfg.showStatus;
    const bool showQuest = !presetHidden && cfg.hudPreset <= 1 && cfg.showQuestPanel;
    const bool showNearby = !presetHidden && cfg.hudPreset == 0 && cfg.showNearbyNeeds;

    // Context-aware auto-hide in SnowRunner Map / Pause / Garage / Loading / Photo Mode / HUD-off screens.
    const bool autoHiddenByGameUi = ShouldAutoHideHud(cfg, gs);
    if (autoHiddenByGameUi && !cfg.showLogisticsBoard) {
        if (feedback) *feedback = OverlayFeedback{};
        state.cargoLoss.Reset();
        state.board.wasOpen = false;
        state.board.openSpring.Snap(0.0f);
        const bool allowFeedbackUi = !gs.inPhotoMode && !gs.inLoadingScreen && gs.hudVisibleInGame;
        UpdateOrDrawToastOnly(dl, toast, cfg, fonts, effBlur, hudAtlasTex, ctx, state, dt,
                              allowFeedbackUi);
        if (allowFeedbackUi) {
            DrawMenuHiddenNotice(dl, gs, cfg, fonts, ctx);
        }
        return;
    }

    if (!showMinimap && !showStatus && !showQuest && !showNearby && !cfg.showLogisticsBoard) {
        if (feedback) *feedback = OverlayFeedback{};
        state.cargoLoss.Reset();
        state.board.wasOpen = false;
        state.board.openSpring.Snap(0.0f);
        UpdateOrDrawToastOnly(dl, toast, cfg, fonts, effBlur, hudAtlasTex, ctx, state, dt, true);
        return;
    }

    SyncPlannerLevelAndCompletion(planner, level, save);

    MapLogistics syncLogi;
    if (!precomputedLogi) {
        syncLogi = haveLevel
                       ? BuildMapLogistics(*level, gs, save, cfg, strings, siblings, planner,
                                           worldVehicles)
                       : BuildMinimalLogistics(level, save, strings);
    }
    const MapLogistics& logi = precomputedLogi ? *precomputedLogi : syncLogi;

    PopulateOverlayFeedback(feedback, logi, frame.advisories);

    state.milestones.Update(save, level, gs, strings, dt, logi.watchpointsDone,
                            logi.watchpointsTotal, logi.upgradesDone, logi.upgradesTotal);

    const bool boardOpen = cfg.showLogisticsBoard && haveLevel && gs.valid;

    // 0. Directional Peripheral Tip-Over Edge Halo
    if (!presetHidden && !boardOpen && gs.valid && cfg.showInstruments) {
        const TipEdgeHalo rawHalo =
            ComputeTipEdgeHalo(gs.rollDeg, gs.rollRateDegPerSec, gs.pitchDeg);
        const TipEdgeHalo halo =
            state.haloSmoother.Update(haveLevel ? level->id : std::string{}, rawHalo, dt);
        if (halo.leftAlpha > 0.01f || halo.rightAlpha > 0.01f || halo.pitchAlpha > 0.01f) {
            const float pulse =
                0.72f + 0.28f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 2.8));
            DrawDirectionalTipHalo(dl, ctx.layout.DisplaySize(), halo, pulse, ctx.theme.amber,
                                   ctx.theme.danger);
        }
    }

    // Spilled/dropped cargo detector + cached active-leg surface profile
    state.cargoLoss.Update(haveLevel ? level->id : std::string{}, gs, save, strings,
                           IsNearAnyDropoff(gs, level, logi), dt);
    const DroppedCargoAlert* droppedCargoPtr =
        state.cargoLoss.alert.active ? &state.cargoLoss.alert : nullptr;
    const RouteSurfaceProfile* activeSurfProfPtr =
        ResolveActiveSurfaceProfile(gs, level, logi, state);

    // 1. Minimap + Curved Bezel Gauges
    MinimapRect mapRect{};
    if (!boardOpen && showMinimap && gs.valid && haveLevel && mapTex) {
        mapRect = DrawMinimap(dl, gs, save, cfg, *level, mapTex, strings, logi, fonts, effBlur,
                              hudAtlasTex, state, ctx, droppedCargoPtr, activeSurfProfPtr,
                              frame.advisories);
    }

    // 2. Top-Center Horizon Compass + Co-Driver Cue
    float topStackBottomY = 0.0f;
    if (!boardOpen && (showStatus || showQuest)) {
        topStackBottomY = DrawHorizonCompassBar(dl, gs, save, cfg, level, logi, fonts, effBlur,
                                                hudAtlasTex, showStatus, showQuest, state, ctx,
                                                droppedCargoPtr, activeSurfProfPtr,
                                                frame.advisories);
    }

    // 3. Bottom-Center Visual Rig & Cargo Bay
    if (!boardOpen && showQuest) {
        DrawRigCargoBay(dl, save, cfg, strings, logi, fonts, effBlur, hudAtlasTex, mapRect, state,
                        ctx);
    }

    // 4. Tier 2 Stopped Dispatch Drawer (handbrake / smart dwell / legacy / manual peek)
    UpdateStoppedDrawerState(state.drawer, gs, cfg, level, logi, showNearby, dt);
    if (state.drawer.drawerAnim > 0.02f) {
        DrawStoppedDrawer(dl, state.drawer.drawerAnim, state.drawer.drawerOpenSec, save, cfg, logi,
                          fonts, effBlur, hudAtlasTex, mapRect, state, ctx, planner);
    }

    // 5. Visual F12 Dispatch Board (including keyboard-only Tab 5 Settings)
    if (boardOpen) {
        const int totalPages = DrawLogisticsBoard(dl, *level, save, strings, logi, cfg, fonts,
                                                  boardPage, effBlur, hudAtlasTex, ctx,
                                                  &state.milestones.session, planner, &state.board,
                                                  frame.boardNav, frame.mutableCfg, feedback);
        if (feedback) {
            feedback->maxBoardPage = std::max(0, totalPages - 1);
        }
    } else {
        state.board.wasOpen = false;
        state.board.openSpring.Snap(0.0f);
    }

    // 6. Action Toast + Milestone Celebration Ribbon + Subtle Parked First-Run Hint
    float floatingTopY = topStackBottomY;
    const bool hasToast = (toast && toast->remainingSec > 0.0f);
    if (hasToast) {
        floatingTopY = DrawToastPill(dl, *toast, cfg, fonts, effBlur, hudAtlasTex, ctx,
                                     floatingTopY, &state.toastStack);
    } else {
        state.toastStack.lastRemaining = 0.0f;
        state.toastStack.ghostFadeSec = std::max(0.0f, state.toastStack.ghostFadeSec - dt);
    }
    const MilestoneBanner* activeBanner =
        (!presetHidden && !boardOpen) ? state.milestones.ActiveBanner() : nullptr;
    if (activeBanner) {
        DrawMilestoneRibbon(dl, *activeBanner, cfg, fonts, effBlur, hudAtlasTex, ctx, floatingTopY);
    } else if (gs.uiStateKnown && gs.valid && !gs.inPhotoMode && gs.hudVisibleInGame &&
               !presetHidden && !boardOpen && !hasToast && gs.speedKmh < 2.0f &&
               state.milestones.session.distanceDrivenMeters < 15.0f &&
               state.drawer.drawerAnim <= 0.02f) {
        DrawFirstRunShortcutHint(dl, cfg, fonts, ctx, floatingTopY);
    }
}

void DrawOverlay(const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo* level, ImTextureID mapTex, const StringTable& strings,
                 const UiFonts& fonts, const std::vector<LevelInfo>& siblings,
                 RoutePlannerState* planner, OverlayFeedback* feedback, const UiToast* toast,
                 const std::vector<WorldVehicleEntry>* worldVehicles,
                 const MapLogistics* precomputedLogi, int boardPage, ImTextureID blurTex,
                 ImTextureID hudAtlasTex, HudRuntimeState* state) {
    OverlayFrame frame;
    frame.gs = &gs;
    frame.save = &save;
    frame.cfg = &cfg;
    frame.level = level;
    frame.mapTex = mapTex;
    frame.strings = &strings;
    frame.fonts = &fonts;
    frame.siblings = &siblings;
    frame.planner = planner;
    frame.feedback = feedback;
    frame.toast = toast;
    frame.worldVehicles = worldVehicles;
    frame.precomputedLogi = precomputedLogi;
    frame.boardPage = boardPage;
    frame.blurTex = blurTex;
    frame.hudAtlasTex = hudAtlasTex;
    frame.state = state;
    DrawOverlay(frame);
}

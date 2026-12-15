// SPDX-License-Identifier: MIT
// Dynamic-width bottom-center visual rig & cargo bay schematic (zero per-frame vector allocs).
#include "internal.h"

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
using ui_art::DrawIconTowTruck;
using ui_art::DrawMiniTruckCab;
using ui_art::DrawSegmentedProgressBar;
using ui_art::DrawShimmerSweep;
using ui_art::DrawSkewedRibbon;
using ui_art::HudSprite;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;
using ui_art::kPi;

constexpr size_t kMaxCargoSpans = 24;
constexpr size_t kMaxMissionChips = 3;

struct CarriedSpan {
    CargoVisualKind sprite = CargoVisualKind::Generic;
    int slots = 1;
    bool loose = false;
};

struct StackRackAssignment {
    size_t bedIndices[kMaxCargoSpans]{};
    size_t bedCount = 0;
    size_t trailerIndices[kMaxCargoSpans]{};
    size_t trailerCount = 0;
};

struct ChipSpec {
    const TrackedCargoRow* row = nullptr;
    char cnt[32]{};
    std::string sub;
    float width = 0.0f;
};

size_t CollectCarriedSpans(const SaveState& save, const StringTable& strings,
                           CarriedSpan (&out)[kMaxCargoSpans]) {
    size_t count = 0;
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.packedCount <= 0) continue;
        const int perUnit = std::max(1, strings.CargoSlots(cid));
        const CargoVisualKind sp = ClassifyCargoVisual(cid, strings.CargoName(cid));
        for (int u = 0; u < cc.packedCount && count < kMaxCargoSpans; ++u) {
            out[count++] = CarriedSpan{sp, perUnit, false};
        }
    }
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.looseCount <= 0) continue;
        const int perUnit = std::max(1, strings.CargoSlots(cid));
        const CargoVisualKind sp = ClassifyCargoVisual(cid, strings.CargoName(cid));
        for (int u = 0; u < cc.looseCount && count < kMaxCargoSpans; ++u) {
            out[count++] = CarriedSpan{sp, perUnit, true};
        }
    }
    return count;
}

StackRackAssignment AssignSpansToRacksStack(const CarriedSpan* spans, size_t spanCount,
                                            int bedSlots, int trailerSlots) {
    StackRackAssignment out;
    size_t order[kMaxCargoSpans]{};
    for (size_t i = 0; i < spanCount; ++i) order[i] = i;
    std::stable_sort(order, order + spanCount, [&](size_t a, size_t b) {
        return spans[a].slots > spans[b].slots;
    });

    int bedRem = std::max(0, bedSlots);
    int trlRem = std::max(0, trailerSlots);
    for (size_t oi = 0; oi < spanCount; ++oi) {
        const size_t idx = order[oi];
        const int sz = std::max(1, spans[idx].slots);
        const bool fitsBed = (sz <= bedRem);
        const bool fitsTrl = (sz <= trlRem);
        if (fitsBed && fitsTrl) {
            if (bedRem <= trlRem) {
                out.bedIndices[out.bedCount++] = idx;
                bedRem -= sz;
            } else {
                out.trailerIndices[out.trailerCount++] = idx;
                trlRem -= sz;
            }
        } else if (fitsBed) {
            out.bedIndices[out.bedCount++] = idx;
            bedRem -= sz;
        } else if (fitsTrl) {
            out.trailerIndices[out.trailerCount++] = idx;
            trlRem -= sz;
        }
    }
    return out;
}

size_t BuildMissionChips(const TrackedJobSummary& tj, const std::vector<size_t>& activeRowIdx,
                         bool metric, float uiScale, float iconBoxW, float maxChipW, float rigW,
                         float availW, ImFont* fBold, ImFont* fSmall, float cntSz, float subSz,
                         ChipSpec (&chips)[kMaxMissionChips], float& outChipsTotalW) {
    outChipsTotalW = 0.0f;
    size_t chipCount = 0;

    auto buildSub = [&](const TrackedCargoRow& row) -> std::string {
        if (row.kind != TrackedRowKind::Cargo) return row.cargoName;
        if (row.hasLocalSource) {
            const std::string withDist =
                row.sourceZoneName + " · " + FormatDistCompact(row.sourceDist, metric);
            const float availTxt = maxChipW - iconBoxW - 18.0f * uiScale;
            if (fSmall->CalcTextSizeA(subSz, 300.0f * uiScale, 0.0f, withDist.c_str()).x <=
                availTxt) {
                return withDist;
            }
            return row.sourceZoneName;
        }
        if (!row.remoteMapName.empty()) return "-> " + row.remoteMapName;
        if (!row.unlockQuestTitle.empty()) return "Unlock: " + row.unlockQuestTitle;
        return row.cargoName;
    };

    for (size_t i = 0; i < activeRowIdx.size() && chipCount < kMaxMissionChips; ++i) {
        const TrackedCargoRow& row = tj.cargoRows[activeRowIdx[i]];
        ChipSpec cs;
        cs.row = &row;
        if (row.kind == TrackedRowKind::Cargo) {
            const int onT = row.onTruckPacked + row.onTruckLoose;
            if (onT > 0) std::snprintf(cs.cnt, sizeof(cs.cnt), "%d/%d +%d", row.cur, row.aim, onT);
            else std::snprintf(cs.cnt, sizeof(cs.cnt), "%d/%d", row.cur, row.aim);
            cs.sub = buildSub(row);
        } else {
            const bool hitched = (row.kind == TrackedRowKind::Trailer && row.onTruckPacked > 0);
            std::snprintf(cs.cnt, sizeof(cs.cnt), "%s",
                          hitched ? "HITCHED"
                                  : (row.kind == TrackedRowKind::Trailer ? "TOW" : "REPAIR"));
            cs.sub = row.cargoName;
        }
        const float wCnt = fBold->CalcTextSizeA(cntSz, 140.0f * uiScale, 0.0f, cs.cnt).x;
        const float wSub = fSmall->CalcTextSizeA(subSz, 240.0f * uiScale, 0.0f, cs.sub.c_str()).x;
        cs.width = std::min(maxChipW, iconBoxW + 8.0f * uiScale + std::max(wCnt, wSub) +
                                          16.0f * uiScale);
        if (chipCount >= 2 && rigW + outChipsTotalW + cs.width + 48.0f * uiScale > availW) break;
        outChipsTotalW += cs.width;
        chips[chipCount++] = std::move(cs);
    }
    return chipCount;
}

void DrawBayEyebrows(ImDrawList* dl, float bayX, float bayY, float bayW, float bayAlpha,
                     const SaveState& save, const MapLogistics& logi, ImFont* fBold, ImFont* fSmall,
                     float subSz, ImTextureID blurTex, ImTextureID atlasTex, const UiContext& ctx) {
    const TrackedJobSummary& tj = logi.tracked;
    const UiThemeColors& theme = ctx.theme;
    const float uiScale = ctx.layout.uiScale;

    const bool isTrueOverload = tj.overpackSlots > 0;
    const int looseUnits = isTrueOverload ? tj.overpackSlots : save.totalLooseUnits;
    float rightTabW = 0.0f;
    if (looseUnits > 0) {
        char obuf[32];
        if (isTrueOverload) std::snprintf(obuf, sizeof(obuf), "+%d OVERLOAD", looseUnits);
        else std::snprintf(obuf, sizeof(obuf), "+%d UNPACKED", looseUnits);
        const ImVec2 ots = fBold->CalcTextSizeA(subSz, 150.0f * uiScale, 0.0f, obuf);
        const float ow = ots.x + 16.0f * uiScale;
        const float oh = subSz + 6.0f * uiScale;
        rightTabW = ow + 10.0f * uiScale;
        const ImVec2 omin(bayX + bayW - ow - 4.0f * uiScale, bayY - oh - 2.0f);
        const ImVec2 omax(bayX + bayW - 4.0f * uiScale, bayY - 2.0f);
        const ImU32 tagTop = isTrueOverload ? ScaleAlpha(theme.warn, 0.96f * bayAlpha)
                                            : ScaleAlpha(theme.amber, 0.94f * bayAlpha);
        const ImU32 tagBot = isTrueOverload ? ScaleAlpha(theme.tagOverloadBot, bayAlpha)
                                            : ScaleAlpha(theme.tagUnpackedBot, bayAlpha);
        DrawSkewedRibbon(dl, omin, omax, 4.0f * uiScale, tagTop, tagBot,
                         ScaleAlpha(theme.tagBorderLight, bayAlpha), atlasTex,
                         ScaleAlpha(theme.tagStripeDark, bayAlpha));
        dl->AddText(fBold, subSz, ImVec2(omin.x + 8.0f * uiScale, omin.y + (oh - ots.y) * 0.5f),
                    ScaleAlpha(theme.bgRecessed, bayAlpha), obuf);
    }

    const bool showAutoEye = !tj.hasTracked && logi.route.active && logi.route.autoSuggested &&
                             !logi.route.autoSuggestedTitle.empty();
    if (tj.hasTracked || showAutoEye) {
        std::string eye;
        ImU32 eyeAccent = theme.amber;
        if (tj.hasTracked) {
            eye = tj.title;
            if (tj.stageCount > 0) {
                eye += " · STG " + std::to_string(tj.stageIndex + 1) + "/" +
                       std::to_string(tj.stageCount);
            }
            if (logi.otherReadyJobs > 0) {
                eye += " · " + std::to_string(logi.otherReadyJobs) + " ready";
            }
        } else {
            eye = "NEXT · " + logi.route.autoSuggestedTitle;
            eyeAccent = theme.cyan;
        }
        const float maxEyeW = std::max(60.0f * uiScale, bayW - rightTabW - 6.0f * uiScale);
        const std::string fitEye = FitText(fSmall, subSz, eye, maxEyeW - 30.0f * uiScale);
        const ImVec2 ets = fSmall->CalcTextSizeA(subSz, maxEyeW, 0.0f, fitEye.c_str());
        const float ew = std::min(maxEyeW, ets.x + 32.0f * uiScale);
        const float eh = subSz + 6.0f * uiScale;
        const ImVec2 emin(bayX + 6.0f * uiScale, bayY - eh - 2.0f);
        const ImVec2 emax(bayX + 6.0f * uiScale + ew, bayY - 2.0f);
        DrawChamferedPanel(dl, emin, emax, ChamferSpec{5.0f * uiScale, 10.0f * uiScale, 0.0f, 0.0f},
                           PanelMaterial::Carbon, bayAlpha, eyeAccent, true, blurTex, atlasTex,
                           ctx.layout.DisplaySize(), false, true);
        dl->AddCircleFilled(ImVec2(emin.x + 10.0f * uiScale, emin.y + eh * 0.5f), 2.5f * uiScale,
                            ScaleAlpha(eyeAccent, bayAlpha), 10);
        dl->AddText(fSmall, subSz, ImVec2(emin.x + 19.0f * uiScale, emin.y + (eh - ets.y) * 0.5f),
                    ScaleAlpha(theme.textPrimary, bayAlpha), fitEye.c_str());
    }
}

float DrawSlotRack(ImDrawList* dl, int slotCount, float startX, float midY, float slotW,
                   float slotH, float slotGap, float bayAlpha, bool loadPulseActive,
                   float loadPulseT, const CarriedSpan* packedSpans, const size_t* indices,
                   size_t indexCount, ImTextureID atlasTex, const UiContext& ctx) {
    const UiThemeColors& theme = ctx.theme;
    const float uiScale = ctx.layout.uiScale;
    float x = startX;
    int rem = slotCount;

    for (size_t ii = 0; ii < indexCount; ++ii) {
        const CarriedSpan& sp = packedSpans[indices[ii]];
        if (sp.slots > rem) continue;
        const float bw = sp.slots * slotW + (sp.slots - 1) * slotGap;
        const ImVec2 s0(x, midY - slotH * 0.5f);
        const ImVec2 s1(x + bw, midY + slotH * 0.5f);
        const ImU32 slotAccent = sp.loose ? theme.warn : theme.slateBlue;
        DrawChamferedPanel(dl, s0, s1, ChamferSpec{3.0f, 3.0f, 3.0f, 3.0f}, PanelMaterial::Carbon,
                           bayAlpha, slotAccent, false, 0, atlasTex, ctx.layout.DisplaySize(),
                           false, true);
        if (sp.loose) {
            dl->AddRectFilled(s0, s1, ScaleAlpha(theme.looseSlotTint, bayAlpha), 2.0f);
            dl->AddRect(s0, s1, ScaleAlpha(theme.warn, 0.92f * bayAlpha), 2.0f, 0, 1.4f);
        } else {
            dl->AddRect(s0, s1, ScaleAlpha(theme.slateBlue, 0.72f * bayAlpha), 2.0f, 0, 1.1f);
        }
        if (loadPulseActive) {
            const float slotGlowA = std::sin(loadPulseT * kPi) * 0.65f * bayAlpha;
            dl->AddRect(s0, s1, ScaleAlpha(theme.emerald, slotGlowA), 2.5f, 0, 1.8f);
        }
        DrawCargoSprite(dl, sp.sprite, ImVec2(s0.x + 2.0f, s0.y + 1.5f),
                        ImVec2(s1.x - 2.0f, s1.y - 1.5f), bayAlpha, atlasTex);
        if (sp.loose) {
            dl->AddCircleFilled(ImVec2(s1.x - 4.0f, s0.y + 4.0f), 2.3f * uiScale,
                                ScaleAlpha(theme.warn, bayAlpha), 8);
        }
        x += bw + slotGap;
        rem -= sp.slots;
    }

    while (rem > 0) {
        const ImVec2 s0(x, midY - slotH * 0.5f);
        const ImVec2 s1(x + slotW, midY + slotH * 0.5f);
        dl->AddRectFilled(s0, s1, ScaleAlpha(theme.bgSlotEmpty, bayAlpha), 2.5f);
        dl->AddLine(ImVec2(s0.x + 2.0f, s0.y + 1.5f), ImVec2(s1.x - 2.0f, s0.y + 1.5f),
                    ScaleAlpha(theme.shadowInsetLine, bayAlpha), 1.5f);
        dl->AddRect(s0, s1, ScaleAlpha(theme.borderStrong, 0.65f * bayAlpha), 2.5f, 0, 1.0f);
        x += slotW + slotGap;
        --rem;
    }
    return x;
}

void DrawMissionChipsSection(ImDrawList* dl, float rightAreaStart, float rightAreaEnd,
                             const ImVec2& pmin, const ImVec2& pmax, float midY, float bayAlpha,
                             float dt, float iconBoxW, const MapLogistics& logi,
                             const ChipSpec* chips, size_t chipCount, int doneCount, ImFont* fBold,
                             ImFont* fSmall, float cntSz, float subSz, ImTextureID atlasTex,
                             HudRuntimeState::CargoBayState& bayState, const UiContext& ctx) {
    const UiThemeColors& theme = ctx.theme;
    const float uiScale = ctx.layout.uiScale;
    const TrackedJobSummary& tj = logi.tracked;

    dl->AddLine(ImVec2(rightAreaStart, pmin.y + 8.0f * uiScale),
                ImVec2(rightAreaStart, pmax.y - 8.0f * uiScale),
                ScaleAlpha(theme.divider, bayAlpha), 1.0f);
    float rx = rightAreaStart + 12.0f * uiScale;

    if (chipCount > 0) {
        for (size_t i = 0; i < chipCount; ++i) {
            const ChipSpec& cs = chips[i];
            const TrackedCargoRow& row = *cs.row;

            if (row.kind == TrackedRowKind::Cargo) {
                const float dFrac = row.aim > 0 ? static_cast<float>(row.cur) / row.aim : 0.0f;
                const int onT = row.onTruckPacked + row.onTruckLoose;
                const float oFrac =
                    row.aim > 0
                        ? static_cast<float>(std::min(onT, std::max(0, row.aim - row.cur))) / row.aim
                        : 0.0f;
                const float targetTotalFrac = std::clamp(dFrac + oFrac, 0.0f, 1.0f);
                const std::string ringKey = row.cargoId + "#" + std::to_string(i);
                float& curAnim = bayState.ringAnim[ringKey];
                if (dt <= 0.001f) curAnim = targetTotalFrac;
                else curAnim += (targetTotalFrac - curAnim) * ExpSmoothAlpha(dt, 9.0f);
                const float animOnboard = std::max(0.0f, curAnim - dFrac);
                const bool readyFull = (row.aim > 0 && row.cur + onT >= row.aim);

                if (atlasTex) {
                    DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                                    ImVec2(rx - 2.0f, midY - 18.0f * uiScale),
                                    ImVec2(rx + iconBoxW, midY + 12.0f * uiScale),
                                    ScaleAlpha(readyFull ? theme.emerald : theme.amber,
                                               0.20f * bayAlpha));
                }
                DrawCargoSprite(dl, ClassifyCargoVisual(row.cargoId, row.cargoName),
                                ImVec2(rx, midY - 17.0f * uiScale),
                                ImVec2(rx + iconBoxW - 2.0f * uiScale, midY + 9.0f * uiScale),
                                bayAlpha, atlasTex);
                DrawSegmentedProgressBar(
                    dl, ImVec2(rx, midY + 11.5f * uiScale),
                    ImVec2(rx + iconBoxW - 3.0f * uiScale, midY + 15.5f * uiScale),
                    std::min(dFrac, curAnim), animOnboard, std::clamp(row.aim, 1, 6),
                    ScaleAlpha(theme.progressTrack, bayAlpha), ScaleAlpha(theme.emerald, bayAlpha),
                    ScaleAlpha(readyFull ? theme.emerald : theme.slateBlue, bayAlpha),
                    1.5f * uiScale);

                const float tx = rx + iconBoxW + 8.0f * uiScale;
                const float tw = std::max(28.0f * uiScale, rx + cs.width - tx - 8.0f * uiScale);
                const std::string fitCnt = FitText(fBold, cntSz, cs.cnt, tw);
                dl->AddText(fBold, cntSz, ImVec2(tx, midY - cntSz + 1.0f),
                            ScaleAlpha(readyFull ? theme.emerald
                                                 : (onT > 0 ? theme.slateBlue : theme.textPrimary),
                                       bayAlpha),
                            fitCnt.c_str());
                dl->AddText(fSmall, subSz, ImVec2(tx, midY + 1.5f),
                            ScaleAlpha(theme.textSecondary, bayAlpha),
                            FitText(fSmall, subSz, cs.sub, tw).c_str());
            } else {
                const bool hitched = (row.kind == TrackedRowKind::Trailer && row.onTruckPacked > 0);
                const ImU32 ic = ScaleAlpha(hitched ? theme.emerald : theme.amber, bayAlpha);
                DrawIconTowTruck(dl, ImVec2(rx + iconBoxW * 0.5f, midY), 10.5f * uiScale, ic,
                                 atlasTex);
                const float tx = rx + iconBoxW + 8.0f * uiScale;
                const float tw = std::max(28.0f * uiScale, rx + cs.width - tx - 4.0f * uiScale);
                dl->AddText(fBold, cntSz, ImVec2(tx, midY - cntSz + 0.5f), ic, cs.cnt);
                dl->AddText(fSmall, subSz, ImVec2(tx, midY + 1.5f),
                            ScaleAlpha(theme.textSecondary, bayAlpha),
                            FitText(fSmall, subSz, cs.sub, tw).c_str());
            }
            rx += cs.width;
        }
        if (doneCount > 0 && rightAreaEnd - rx >= 28.0f * uiScale) {
            DrawIconCheck(dl, ImVec2(rx + 8.0f * uiScale, midY), 7.5f * uiScale,
                          ScaleAlpha(theme.emerald, bayAlpha), theme, atlasTex);
            char dbuf[12];
            std::snprintf(dbuf, sizeof(dbuf), "%d", doneCount);
            dl->AddText(fBold, cntSz, ImVec2(rx + 20.0f * uiScale, midY - cntSz * 0.5f),
                        ScaleAlpha(theme.emerald, bayAlpha), dbuf);
        }
    } else if (doneCount > 0) {
        DrawIconCheck(dl, ImVec2(rx + 8.0f * uiScale, midY), 7.5f * uiScale,
                      ScaleAlpha(theme.emerald, bayAlpha), theme, atlasTex);
        char dbuf[16];
        std::snprintf(dbuf, sizeof(dbuf), "%d done", doneCount);
        dl->AddText(fBold, subSz, ImVec2(rx + 20.0f * uiScale, midY - subSz * 0.5f),
                    ScaleAlpha(theme.emerald, bayAlpha), dbuf);
    } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
        const std::string line = "CARGO: " + logi.onboardSummary;
        dl->AddText(fSmall, subSz, ImVec2(rx, midY - subSz * 0.5f),
                    ScaleAlpha(theme.emerald, bayAlpha),
                    FitText(fSmall, subSz, line, rightAreaEnd - rx).c_str());
    } else if (!tj.fallbackSummary.empty()) {
        dl->AddText(fSmall, subSz, ImVec2(rx, midY - subSz * 0.5f),
                    ScaleAlpha(theme.textSecondary, bayAlpha),
                    FitText(fSmall, subSz, tj.fallbackSummary, rightAreaEnd - rx).c_str());
    }
}

}  // namespace

void DrawRigCargoBay(ImDrawList* dl, const SaveState& save, const Config& cfg,
                     const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                     ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                     HudRuntimeState& state, const UiContext& ctx) {
    const TrackedJobSummary& tj = logi.tracked;
    const bool hasContent =
        tj.hasTracked || save.totalCarriedUnits > 0 || tj.capacityKnown || logi.onboardHold;

    auto& bayState = state.cargoBay;
    const ImGuiIO& io = ImGui::GetIO();
    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float uiScale = layout.uiScale;
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);

    const float targetAlpha = hasContent ? 1.0f : 0.0f;
    if (dt <= 0.001f) bayState.bayAlpha = targetAlpha;
    else bayState.bayAlpha += (targetAlpha - bayState.bayAlpha) * ExpSmoothAlpha(dt, 11.0f);
    const float bayAlpha = bayState.bayAlpha;
    if (bayAlpha <= 0.02f || !hasContent) return;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szSmall = layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);
    const float cntSz = std::max(17.5f * uiScale, szSmall - 1.0f * uiScale);
    const float subSz = std::max(15.5f * uiScale, szSmall - 2.5f * uiScale);
    const bool metric = save.metricSystem;

    // Respect SnowRunner's native bottom-left (Fuel/Damage) & bottom-right (Gearbox) HUDs
    float leftBound = layout.safeX0 + 216.0f * uiScale;
    float rightBound = layout.safeX1 - 258.0f * uiScale;
    if (mapRect.drawn && mapRect.y1 > layout.displayH - 170.0f * uiScale) {
        if (cfg.minimapCorner == 3) {
            leftBound = std::max(leftBound, mapRect.x1 + 14.0f * uiScale);
        } else if (cfg.minimapCorner == 2) {
            rightBound = std::min(rightBound, mapRect.x0 - 14.0f * uiScale);
        }
    }
    const float availW = rightBound - leftBound;
    if (availW < 180.0f * uiScale) return;

    CarriedSpan packedSpans[kMaxCargoSpans];
    const size_t packedSpanCount = CollectCarriedSpans(save, strings, packedSpans);

    const bool trlOnlyTractor =
        (save.cargoCapacityValid && tj.truckCapacitySlots == 0 && save.truckCargoCapacity == 0 &&
         (tj.trailerCapacitySlots > 0 || save.trailerCargoCapacity > 0));
    const int bedCap = trlOnlyTractor
                           ? 0
                           : (tj.truckCapacitySlots > 0
                                  ? tj.truckCapacitySlots
                                  : (save.truckCargoCapacity > 0
                                         ? save.truckCargoCapacity
                                         : (tj.capacitySlots > 0 && !tj.trailerAttached
                                                ? tj.capacitySlots
                                                : 2)));
    const int trlCap =
        tj.trailerCapacitySlots > 0 ? tj.trailerCapacitySlots : save.trailerCargoCapacity;
    const int shownBed = trlOnlyTractor ? 0 : std::clamp(bedCap, 1, 4);
    const int shownTrl = std::clamp(trlCap, 0, 6);

    const float slotW = 28.0f * uiScale;
    const float slotH = 26.0f * uiScale;
    const float slotGap = 3.5f * uiScale;

    char capBuf[24];
    if (tj.capacityKnown && tj.capacitySlots > 0) {
        std::snprintf(capBuf, sizeof(capBuf), "%d/%d", tj.occupiedSlots, tj.capacitySlots);
    } else if (tj.trailerAttached) {
        std::snprintf(capBuf, sizeof(capBuf), "TRL?");
    } else {
        std::snprintf(capBuf, sizeof(capBuf), "%d/%d", save.totalCarriedUnits, shownBed + shownTrl);
    }
    const ImVec2 capSz = fBold->CalcTextSizeA(cntSz, 60.0f * uiScale, 0.0f, capBuf);

    float rigW = 14.0f * uiScale + 40.0f * uiScale;
    rigW += static_cast<float>(shownBed) * (slotW + slotGap);
    if (shownTrl > 0) {
        rigW += 9.0f * uiScale + static_cast<float>(shownTrl) * (slotW + slotGap);
    }
    rigW += 6.0f * uiScale + capSz.x + 12.0f * uiScale;

    int doneCount = 0;
    auto& activeRowIdx = state.scratch.activeCargoRowIdx;
    activeRowIdx.clear();
    for (size_t ri = 0; ri < tj.cargoRows.size(); ++ri) {
        const TrackedCargoRow& row = tj.cargoRows[ri];
        if (row.completed || (row.cur >= row.aim && row.aim > 0)) ++doneCount;
        else activeRowIdx.push_back(ri);
    }

    const float iconBoxW = 34.0f * uiScale;
    const float maxChipW = 258.0f * uiScale;
    ChipSpec chips[kMaxMissionChips];
    float chipsTotalW = 0.0f;
    const size_t chipCount =
        BuildMissionChips(tj, activeRowIdx, metric, uiScale, iconBoxW, maxChipW, rigW, availW,
                          fBold, fSmall, cntSz, subSz, chips, chipsTotalW);

    float rightSectionW = 0.0f;
    if (chipCount > 0) {
        rightSectionW = 12.0f * uiScale + chipsTotalW +
                        (doneCount > 0 ? 38.0f * uiScale : 6.0f * uiScale);
    } else if (doneCount > 0) {
        rightSectionW = 54.0f * uiScale;
    } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
        const std::string line = "CARGO: " + logi.onboardSummary;
        rightSectionW = 16.0f * uiScale +
                        std::min(250.0f * uiScale,
                                 fSmall->CalcTextSizeA(subSz, 250.0f * uiScale, 0.0f, line.c_str()).x) +
                        12.0f * uiScale;
    } else if (!tj.fallbackSummary.empty()) {
        rightSectionW =
            16.0f * uiScale +
            std::min(240.0f * uiScale,
                     fSmall->CalcTextSizeA(subSz, 240.0f * uiScale, 0.0f, tj.fallbackSummary.c_str())
                         .x) +
            12.0f * uiScale;
    }

    const bool hasEyebrow =
        tj.hasTracked ||
        (!tj.hasTracked && logi.route.active && logi.route.autoSuggested &&
         !logi.route.autoSuggestedTitle.empty());
    const float minBayW = hasEyebrow ? (230.0f * uiScale) : (130.0f * uiScale);
    const float targetW =
        std::clamp(rigW + rightSectionW, minBayW, std::min(760.0f * uiScale, availW));
    if (save.lastLevel != bayState.bayLevel) {
        bayState.bayW = 0.0f;
        bayState.bayWidthOla.Reset();
        bayState.lastCarriedUnits = -1;
        bayState.loadPulseSec = 1.0f;
        bayState.ringAnim.clear();
        bayState.bayLevel = save.lastLevel;
    }
    if (!bayState.bayWidthOla.initialized || bayState.bayW <= 1.0f || dt <= 0.001f ||
        targetW > bayState.bayWidthOla.Value() + 20.0f) {
        bayState.bayWidthOla.Snap(targetW);
    } else {
        bayState.bayWidthOla.SetTarget(targetW, 0.26f);
        bayState.bayWidthOla.Advance(dt);
    }
    bayState.bayW = bayState.bayWidthOla.Value();

    if (bayState.lastCarriedUnits >= 0 && save.totalCarriedUnits != bayState.lastCarriedUnits &&
        dt > 0.001f) {
        bayState.loadPulseSec = dt;
    } else if (bayState.loadPulseSec < 1.0f) {
        bayState.loadPulseSec =
            (dt <= 0.001f) ? 1.0f : std::min(1.0f, bayState.loadPulseSec + dt);
    }
    bayState.lastCarriedUnits = save.totalCarriedUnits;
    const bool loadPulseActive = (bayState.loadPulseSec < 0.48f);
    const float loadPulseT = loadPulseActive ? (bayState.loadPulseSec / 0.48f) : 1.0f;

    const float bayW = bayState.bayW;
    const float bayH = 54.0f * uiScale;
    const float bayX = leftBound + (availW - bayW) * 0.5f;
    const float bayY = layout.displayH - bayH - 14.0f * uiScale;

    DrawBayEyebrows(dl, bayX, bayY, bayW, bayAlpha, save, logi, fBold, fSmall, subSz, blurTex,
                    atlasTex, ctx);

    const ImVec2 pmin(bayX, bayY);
    const ImVec2 pmax(bayX + bayW, bayY + bayH);
    DrawChamferedPanel(
        dl, pmin, pmax,
        ChamferSpec{12.0f * uiScale, 12.0f * uiScale, 3.0f * uiScale, 3.0f * uiScale},
        PanelMaterial::Carbon, bayAlpha, theme.amber, false, blurTex, atlasTex,
        layout.DisplaySize(), true, true);
    if (atlasTex) {
        const float tw = std::min(bayW * 0.45f, 160.0f * uiScale);
        DrawAtlasSprite(dl, atlasTex, HudSprite::TopoHeaderAccent,
                        ImVec2(pmax.x - tw, pmin.y + 1.0f), ImVec2(pmax.x - 1.0f, pmax.y - 1.0f),
                        ScaleAlpha(theme.topoAccentTint, bayAlpha));
    }
    if (loadPulseActive) {
        DrawShimmerSweep(dl, pmin, pmax, loadPulseT, theme.emerald, 0.20f * bayAlpha);
    }

    const float midY = bayY + bayH * 0.5f;
    float lx = bayX + (rightSectionW <= 1.0f
                           ? std::max(12.0f * uiScale, (bayW - (rigW - 26.0f * uiScale)) * 0.5f)
                           : 12.0f * uiScale);
    DrawMiniTruckCab(dl, ImVec2(lx, midY - 14.0f * uiScale),
                     ImVec2(lx + 38.0f * uiScale, midY + 14.0f * uiScale), bayAlpha, atlasTex);
    lx += 40.0f * uiScale;

    const StackRackAssignment rackAssign =
        AssignSpansToRacksStack(packedSpans, packedSpanCount, shownBed, shownTrl);

    if (shownBed > 0) {
        lx = DrawSlotRack(dl, shownBed, lx, midY, slotW, slotH, slotGap, bayAlpha, loadPulseActive,
                          loadPulseT, packedSpans, rackAssign.bedIndices, rackAssign.bedCount,
                          atlasTex, ctx);
    }
    if (shownTrl > 0) {
        dl->AddLine(ImVec2(lx, midY), ImVec2(lx + 7.0f * uiScale, midY),
                    ScaleAlpha(theme.textMuted, bayAlpha), 2.0f);
        lx += 9.0f * uiScale;
        lx = DrawSlotRack(dl, shownTrl, lx, midY, slotW, slotH, slotGap, bayAlpha, loadPulseActive,
                          loadPulseT, packedSpans, rackAssign.trailerIndices,
                          rackAssign.trailerCount, atlasTex, ctx);
    }

    const int shownCap =
        (tj.capacityKnown && tj.capacitySlots > 0) ? tj.capacitySlots : (shownBed + shownTrl);
    const int shownOcc =
        (tj.capacityKnown && tj.capacitySlots > 0) ? tj.occupiedSlots : save.totalCarriedUnits;
    const bool overBedCap = (shownCap > 0 && shownOcc > shownCap);
    const ImU32 capCol = (tj.overpackSlots > 0 || tj.cargoUnknown)
                             ? theme.warn
                             : ((save.totalLooseUnits > 0 || overBedCap) ? theme.amber
                                                                         : theme.textPrimary);
    dl->AddText(fBold, cntSz, ImVec2(lx + 5.0f * uiScale, midY - capSz.y * 0.5f),
                ScaleAlpha(capCol, bayAlpha), capBuf);
    lx += capSz.x + 12.0f * uiScale;

    if (rightSectionW <= 1.0f) return;

    const float rightAreaStart = lx;
    const float rightAreaEnd = pmax.x - 10.0f * uiScale;
    if (rightAreaEnd - rightAreaStart < 36.0f * uiScale) return;

    DrawMissionChipsSection(dl, rightAreaStart, rightAreaEnd, pmin, pmax, midY, bayAlpha, dt,
                            iconBoxW, logi, chips, chipCount, doneCount, fBold, fSmall, cntSz,
                            subSz, atlasTex, bayState, ctx);
}

}  // namespace ui_internal

// SPDX-License-Identifier: MIT
// Milestone celebration ribbons, action toast stack, and non-intrusive context hints.
#include "internal.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace ui_internal {

namespace {

using ui_art::ChamferSpec;
using ui_art::DrawChamferedPanel;
using ui_art::DrawShimmerSweep;
using ui_art::DrawSkewedRibbon;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;

}  // namespace

void DrawMilestoneRibbon(ImDrawList* dl, const MilestoneBanner& banner, const Config& cfg,
                         const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                         const UiContext& ctx, float minTopY) {
    if (!dl || banner.headline.empty()) return;
    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float s = layout.uiScale;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szBold = layout.ScaleFont(fBold->FontSize > 0 ? fBold->FontSize : 26.0f);
    const float szSmall = layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);
    const float kickSz = std::max(13.5f * s, szSmall - 3.5f * s);

    const float enterT = std::clamp(banner.elapsedSec / 0.30f, 0.0f, 1.0f);
    const float enterEase = 1.0f - (1.0f - enterT) * (1.0f - enterT) * (1.0f - enterT);
    const float remain = std::max(0.0f, banner.durationSec - banner.elapsedSec);
    const float exitEase = std::clamp(remain / 0.55f, 0.0f, 1.0f);
    const float alpha = enterEase * exitEase;
    if (alpha <= 0.02f) return;

    ImU32 accent = theme.amber;
    switch (banner.kind) {
        case MilestoneKind::MissionComplete: accent = theme.amber; break;
        case MilestoneKind::CargoDelivered: accent = theme.emerald; break;
        case MilestoneKind::WatchpointFound: accent = theme.cyan; break;
        case MilestoneKind::UpgradeFound: accent = theme.violet; break;
    }

    const ImVec2 ks = fBold->CalcTextSizeA(kickSz, 260.0f * s, 0.0f, banner.kicker.c_str());
    const ImVec2 hs = fBold->CalcTextSizeA(szBold, 480.0f * s, 0.0f, banner.headline.c_str());
    const ImVec2 ss = banner.subline.empty()
                          ? ImVec2(0.0f, 0.0f)
                          : fSmall->CalcTextSizeA(szSmall, 440.0f * s, 0.0f, banner.subline.c_str());
    const float contentW = std::max({ks.x + 28.0f * s, hs.x, ss.x});
    const float bw = std::clamp(contentW + 64.0f * s, 300.0f * s,
                                std::min(560.0f * s, layout.safeW * 0.52f));
    const float bh =
        kickSz + szBold + (banner.subline.empty() ? (22.0f * s) : (szSmall + 26.0f * s));
    const float targetY =
        std::max({118.0f * s, (cfg.topClearance + 98.0f) * s, minTopY + 8.0f * s});
    const float y = targetY - (1.0f - enterEase) * 20.0f * s;
    const ImVec2 pmin(layout.safeCenterX - bw * 0.5f, y);
    const ImVec2 pmax(pmin.x + bw, y + bh);

    DrawChamferedPanel(dl, pmin, pmax, ChamferSpec{5.0f * s, 16.0f * s, 5.0f * s, 16.0f * s},
                       PanelMaterial::Carbon, alpha, accent, true, blurTex, atlasTex,
                       layout.DisplaySize(), true, true);

    if (banner.elapsedSec < 0.95f) {
        const float st = std::clamp(banner.elapsedSec / 0.95f, 0.0f, 1.0f);
        DrawShimmerSweep(dl, pmin, pmax, st, accent, 0.24f * alpha);
    }

    const float stBase = std::max(0.0f, banner.elapsedSec - 0.06f);
    const float kProg = (banner.elapsedSec >= 0.45f)
                            ? 1.0f
                            : hud_motion::StaggerProgress(stBase, 0, 0.08f, 0.20f);
    const float hProg = (banner.elapsedSec >= 0.45f)
                            ? 1.0f
                            : hud_motion::StaggerProgress(stBase, 1, 0.08f, 0.22f);
    const float sProg = (banner.elapsedSec >= 0.45f)
                            ? 1.0f
                            : hud_motion::StaggerProgress(stBase, 2, 0.08f, 0.22f);

    const float cx = (pmin.x + pmax.x) * 0.5f;
    float cy = pmin.y + 9.0f * s;
    if (alpha * kProg > 0.02f) {
        const float ka = alpha * kProg;
        const float ky = cy + (1.0f - kProg) * 6.0f * s;
        const float kw = ks.x + 18.0f * s;
        const ImVec2 k0(cx - kw * 0.5f, ky);
        const ImVec2 k1(cx + kw * 0.5f, ky + kickSz + 4.0f * s);
        DrawSkewedRibbon(dl, k0, k1, 4.0f * s, ScaleAlpha(accent, 0.24f * ka),
                         ScaleAlpha(accent, 0.14f * ka), ScaleAlpha(accent, 0.65f * ka), atlasTex,
                         ScaleAlpha(accent, 0.14f * ka));
        dl->AddText(fBold, kickSz, ImVec2(cx - ks.x * 0.5f, ky + 2.0f * s), ScaleAlpha(accent, ka),
                    banner.kicker.c_str());
    }
    cy += kickSz + 8.0f * s;

    if (alpha * hProg > 0.02f) {
        const float ha = alpha * hProg;
        const float hy = cy + (1.0f - hProg) * 6.0f * s;
        const std::string fitHead = FitText(fBold, szBold, banner.headline, bw - 32.0f * s);
        const ImVec2 fhs = fBold->CalcTextSizeA(szBold, bw - 32.0f * s, 0.0f, fitHead.c_str());
        DrawShadowText(dl, fBold, szBold, ImVec2(cx - fhs.x * 0.5f, hy),
                       ScaleAlpha(theme.textPrimary, ha), fitHead.c_str(), theme);
    }
    cy += szBold + 3.0f * s;

    if (!banner.subline.empty() && alpha * sProg > 0.02f) {
        const float sa = alpha * sProg;
        const float sy = cy + (1.0f - sProg) * 6.0f * s;
        const std::string fitSub = FitText(fSmall, szSmall, banner.subline, bw - 32.0f * s);
        const ImVec2 fss = fSmall->CalcTextSizeA(szSmall, bw - 32.0f * s, 0.0f, fitSub.c_str());
        dl->AddText(fSmall, szSmall, ImVec2(cx - fss.x * 0.5f, sy), ScaleAlpha(accent, sa * 0.92f),
                    fitSub.c_str());
    }
}

float DrawToastPill(ImDrawList* dl, const UiToast& toast, const Config& cfg, const UiFonts& fonts,
                    ImTextureID blurTex, ImTextureID atlasTex, const UiContext& ctx, float minTopY,
                    HudRuntimeState::ToastStackState* stack) {
    if (toast.remainingSec <= 0.0f || toast.text.empty()) return minTopY;
    const ToastVisual tv = EvaluateToastVisual(toast.remainingSec, toast.totalDurationSec);
    if (tv.alpha <= 0.02f) return minTopY;

    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float s = layout.uiScale;

    ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
    ImFont* fBold = fonts.bold ? fonts.bold : fSmall;
    const float sz = layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f);

    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const float maxTextW = std::min(560.0f * s, layout.safeW * 0.56f);
    const std::string fitTxt = FitText(fBold, sz, toast.text, maxTextW);
    const ImVec2 ts = fBold->CalcTextSizeA(sz, maxTextW + 8.0f * s, 0.0f, fitTxt.c_str());
    const float bw = ts.x + 34.0f * s;
    const float bh = sz + 13.0f * s;
    const float bx = layout.safeCenterX - bw * 0.5f;
    const float by =
        std::max({72.0f * s, (cfg.topClearance + 54.0f) * s, minTopY + 6.0f * s}) + tv.offsetY * s;
    const ImVec2 pmin(bx, by);
    const ImVec2 pmax(bx + bw, by + bh);
    const ImU32 accent = toast.accent ? toast.accent : theme.amber;

    bool hasGhost = false;
    if (stack) {
        if (!stack->activeText.empty() && stack->activeText != toast.text &&
            stack->lastRemaining > 0.05f && dt > 0.001f) {
            stack->ghostText = stack->activeText;
            stack->ghostAccent = stack->activeAccent;
            stack->ghostFadeSec = 0.36f;
        }
        stack->activeText = toast.text;
        stack->activeAccent = accent;
        stack->lastRemaining = toast.remainingSec;

        if (stack->ghostFadeSec > 0.0f && !stack->ghostText.empty()) {
            if (dt <= 0.001f) {
                stack->ghostFadeSec = 0.0f;
            } else {
                const float gRatio = std::clamp(stack->ghostFadeSec / 0.36f, 0.0f, 1.0f);
                const float gAlpha = 0.55f * gRatio * tv.alpha;
                if (gAlpha > 0.02f) {
                    const float gw = bw * 0.93f;
                    const float gx = layout.safeCenterX - gw * 0.5f;
                    const ImVec2 gmin(gx, by + 6.0f * s);
                    const ImVec2 gmax(gx + gw, by + 6.0f * s + bh);
                    const ImU32 gAccent = stack->ghostAccent ? stack->ghostAccent : theme.amber;
                    DrawChamferedPanel(dl, gmin, gmax,
                                       ChamferSpec{4.0f * s, 12.0f * s, 4.0f * s, 12.0f * s},
                                       PanelMaterial::Carbon, gAlpha, gAccent, false, 0, atlasTex,
                                       layout.DisplaySize(), false, true);
                    const std::string fitGhost =
                        FitText(fSmall, sz, stack->ghostText, std::max(40.0f * s, gw - 28.0f * s));
                    const ImVec2 gts = fSmall->CalcTextSizeA(sz, gw, 0.0f, fitGhost.c_str());
                    dl->AddText(fSmall, sz,
                                ImVec2(gmin.x + 14.0f * s, gmin.y + (bh - gts.y) * 0.5f),
                                ScaleAlpha(theme.textMuted, gAlpha), fitGhost.c_str());
                    hasGhost = true;
                }
                stack->ghostFadeSec = std::max(0.0f, stack->ghostFadeSec - dt);
            }
        }
    }

    DrawChamferedPanel(dl, pmin, pmax, ChamferSpec{4.0f * s, 12.0f * s, 4.0f * s, 12.0f * s},
                       PanelMaterial::Carbon, tv.alpha, accent, true, blurTex, atlasTex,
                       layout.DisplaySize(), true, true);
    if (tv.sheenT > 0.0f && tv.sheenT < 1.0f) {
        DrawShimmerSweep(dl, pmin, pmax, tv.sheenT, accent, 0.22f * tv.alpha);
    }
    if (tv.progressFrac > 0.01f) {
        const float barSpan = std::max(0.0f, bw - 24.0f * s) * tv.progressFrac;
        if (barSpan >= 1.5f) {
            dl->AddRectFilled(ImVec2(pmin.x + 12.0f * s, pmax.y - 2.5f),
                              ImVec2(pmin.x + 12.0f * s + barSpan, pmax.y - 1.0f),
                              ScaleAlpha(accent, 0.78f * tv.alpha), 0.75f);
        }
    }
    dl->AddText(fBold, sz, ImVec2(pmin.x + 17.0f * s, pmin.y + (bh - ts.y) * 0.5f),
                ScaleAlpha(theme.textPrimary, tv.alpha), fitTxt.c_str());
    return hasGhost ? (pmax.y + 6.0f * s) : pmax.y;
}

void DrawMenuHiddenNotice(ImDrawList* dl, const GameState& gs, const Config& cfg,
                          const UiFonts& fonts, const UiContext& ctx) {
    // Strictly zero pixels in Photo Mode or when the user disabled in-game HUD.
    if (!dl || !gs.uiStateKnown || gs.inPhotoMode || !gs.hudVisibleInGame) return;
    if (!gs.inMapScreen && !gs.inMenuOrGarage) return;

    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float s = layout.uiScale;
    ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
    const float sz = std::max(12.5f * s, layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f) - 4.0f * s);

    const char* modeTag = gs.inMapScreen ? "MAP" : "MENU";
    char buf[96];
    std::snprintf(buf, sizeof(buf), "VXNQR · HUD PAUSED (%s) · %s BOARD", modeTag,
                  FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    const ImVec2 ts = fSmall->CalcTextSizeA(sz, 360.0f * s, 0.0f, buf);
    const float pw = ts.x + 18.0f * s;
    const float ph = ts.y + 8.0f * s;
    const ImVec2 pmin(layout.safeX1 - pw - 16.0f * s, layout.displayH - ph - 12.0f * s);
    const ImVec2 pmax(pmin.x + pw, pmin.y + ph);

    constexpr float kSubtleAlpha = 0.62f;
    dl->AddRectFilled(pmin, pmax, ScaleAlpha(theme.bgPlateDark, kSubtleAlpha), 3.0f);
    dl->AddRect(pmin, pmax, ScaleAlpha(theme.borderStrong, kSubtleAlpha), 3.0f, 0, 1.0f);
    dl->AddText(fSmall, sz, ImVec2(pmin.x + 9.0f * s, pmin.y + (ph - ts.y) * 0.5f),
                ScaleAlpha(theme.textSecondary, kSubtleAlpha), buf);
}

void DrawFirstRunShortcutHint(ImDrawList* dl, const Config& cfg, const UiFonts& fonts,
                              const UiContext& ctx, float minTopY) {
    if (!dl) return;
    const UiLayoutMetrics& layout = ctx.layout;
    const UiThemeColors& theme = ctx.theme;
    const float s = layout.uiScale;
    ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
    const float sz = std::max(13.0f * s, layout.ScaleFont(fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f) - 3.5f * s);

    const std::string modeCap = FormatAltChordName(cfg.hotkeyCycleRouteMode);
    char buf[160];
    std::snprintf(buf, sizeof(buf), "%s Preset · %s Zoom · %s Mode · %s Board · %s Drawer",
                  FormatVirtualKeyName(cfg.hotkeyCyclePreset).c_str(),
                  FormatVirtualKeyName(cfg.hotkeyCycleZoom).c_str(), modeCap.c_str(),
                  FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str(),
                  FormatVirtualKeyName(cfg.hotkeyDrawerPeek).c_str());
    const ImVec2 ts = fSmall->CalcTextSizeA(sz, 620.0f * s, 0.0f, buf);
    const float pw = ts.x + 20.0f * s;
    const float ph = ts.y + 8.0f * s;
    const float py = std::max(minTopY + 12.0f * s, (cfg.topClearance + 58.0f) * s);
    const ImVec2 pmin(layout.safeCenterX - pw * 0.5f, py);
    const ImVec2 pmax(pmin.x + pw, pmin.y + ph);

    constexpr float kHintAlpha = 0.84f;
    dl->AddRectFilled(pmin, pmax, ScaleAlpha(theme.bgPlateDark, kHintAlpha), 3.0f);
    dl->AddRect(pmin, pmax, ScaleAlpha(theme.borderStrong, kHintAlpha), 3.0f, 0, 1.0f);
    dl->AddText(fSmall, sz, ImVec2(pmin.x + 10.0f * s, pmin.y + (ph - ts.y) * 0.5f),
                ScaleAlpha(theme.textSecondary, kHintAlpha), buf);
}

}  // namespace ui_internal

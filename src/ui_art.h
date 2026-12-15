// SPDX-License-Identifier: MIT
// Visual cargo sprites, rally turn geometry, curved gauges, and frosted surface helpers.
#pragma once

#include "hud_motion.h"
#include "imgui.h"
#include "logistics.h"
#include "types.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <string>
#include <vector>

namespace ui_art {

constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

enum class CargoVisualKind {
    Beams,
    Planks,
    Pipes,
    Parts,
    Fuel,
    Logs,
    Concrete,
    Bricks,
    Container,
    Bags,
    Generic
};

enum class RallyTurnKind { Straight, Left, Right, SharpLeft, SharpRight };

struct UpcomingTurn {
    bool valid = false;
    RallyTurnKind kind = RallyTurnKind::Straight;
    float distMeters = 0.0f;
};

inline std::string LowerAscii(const std::string& s) {
    std::string out = s;
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

inline ImU32 ScaleAlpha(ImU32 col, float alpha) {
    const float a = std::clamp(alpha, 0.0f, 1.0f);
    const int cur = static_cast<int>((col >> IM_COL32_A_SHIFT) & 0xFF);
    const int next = std::clamp(static_cast<int>(std::round(cur * a)), 0, 255);
    return (col & ~IM_COL32_A_MASK) | (static_cast<ImU32>(next) << IM_COL32_A_SHIFT);
}

enum class HudSprite {
    CargoBeams,
    CargoPlanks,
    CargoPipes,
    CargoParts,
    CargoFuel,
    CargoLogs,
    CargoConcrete,
    CargoBricks,
    CargoContainer,
    CargoBags,
    CargoGeneric,
    TruckCab6x6,
    CraneHook,
    DepotWarehouse,
    GatewayPortal,
    CheckSeal,
    TurnStraight,
    TurnLeft,
    TurnRight,
    TurnSharpLeft,
    TurnSharpRight,
    Padlock,
    CompassArrow,
    GlowSoft,
    HazardStripe,
    TopBevelGlint,
    LeftAccentGlow,
    TopoHeaderAccent,
    SurfaceCarbon,
    SurfaceTopo
};

inline HudSprite CargoKindToSprite(CargoVisualKind kind) {
    switch (kind) {
        case CargoVisualKind::Beams: return HudSprite::CargoBeams;
        case CargoVisualKind::Planks: return HudSprite::CargoPlanks;
        case CargoVisualKind::Pipes: return HudSprite::CargoPipes;
        case CargoVisualKind::Parts: return HudSprite::CargoParts;
        case CargoVisualKind::Fuel: return HudSprite::CargoFuel;
        case CargoVisualKind::Logs: return HudSprite::CargoLogs;
        case CargoVisualKind::Concrete: return HudSprite::CargoConcrete;
        case CargoVisualKind::Bricks: return HudSprite::CargoBricks;
        case CargoVisualKind::Container: return HudSprite::CargoContainer;
        case CargoVisualKind::Bags: return HudSprite::CargoBags;
        case CargoVisualKind::Generic: return HudSprite::CargoGeneric;
    }
    return HudSprite::CargoGeneric;
}

inline void HudSpriteUv(HudSprite s, ImVec2& uv0, ImVec2& uv1) {
    constexpr float kInv = 1.0f / 1024.0f;
    auto cell = [&](int col, int row) {
        const float px0 = static_cast<float>(col * 128) + 1.0f;
        const float py0 = static_cast<float>(row * 128) + 1.0f;
        const float px1 = static_cast<float>((col + 1) * 128) - 1.0f;
        const float py1 = static_cast<float>((row + 1) * 128) - 1.0f;
        uv0 = ImVec2(px0 * kInv, py0 * kInv);
        uv1 = ImVec2(px1 * kInv, py1 * kInv);
    };
    auto strip = [&](int idx) {
        const float px0 = static_cast<float>(idx * 256) + 1.0f;
        const float py0 = 384.0f + 1.0f;
        const float px1 = static_cast<float>((idx + 1) * 256) - 1.0f;
        const float py1 = 512.0f - 1.0f;
        uv0 = ImVec2(px0 * kInv, py0 * kInv);
        uv1 = ImVec2(px1 * kInv, py1 * kInv);
    };
    switch (s) {
        case HudSprite::CargoBeams: cell(0, 0); break;
        case HudSprite::CargoPlanks: cell(1, 0); break;
        case HudSprite::CargoPipes: cell(2, 0); break;
        case HudSprite::CargoParts: cell(3, 0); break;
        case HudSprite::CargoFuel: cell(4, 0); break;
        case HudSprite::CargoLogs: cell(5, 0); break;
        case HudSprite::CargoConcrete: cell(6, 0); break;
        case HudSprite::CargoBricks: cell(7, 0); break;
        case HudSprite::CargoContainer: cell(0, 1); break;
        case HudSprite::CargoBags: cell(1, 1); break;
        case HudSprite::CargoGeneric: cell(2, 1); break;
        case HudSprite::TruckCab6x6: cell(3, 1); break;
        case HudSprite::CraneHook: cell(4, 1); break;
        case HudSprite::DepotWarehouse: cell(5, 1); break;
        case HudSprite::GatewayPortal: cell(6, 1); break;
        case HudSprite::CheckSeal: cell(7, 1); break;
        case HudSprite::TurnStraight: cell(0, 2); break;
        case HudSprite::TurnLeft: cell(1, 2); break;
        case HudSprite::TurnRight: cell(2, 2); break;
        case HudSprite::TurnSharpLeft: cell(3, 2); break;
        case HudSprite::TurnSharpRight: cell(4, 2); break;
        case HudSprite::Padlock: cell(5, 2); break;
        case HudSprite::CompassArrow: cell(6, 2); break;
        case HudSprite::GlowSoft: cell(7, 2); break;
        case HudSprite::HazardStripe: strip(0); break;
        case HudSprite::TopBevelGlint: strip(1); break;
        case HudSprite::LeftAccentGlow: strip(2); break;
        case HudSprite::TopoHeaderAccent: strip(3); break;
        case HudSprite::SurfaceCarbon:
            uv0 = ImVec2(1.0f * kInv, 513.0f * kInv);
            uv1 = ImVec2(511.0f * kInv, 1023.0f * kInv);
            break;
        case HudSprite::SurfaceTopo:
            uv0 = ImVec2(513.0f * kInv, 513.0f * kInv);
            uv1 = ImVec2(1023.0f * kInv, 1023.0f * kInv);
            break;
    }
}

inline void DrawAtlasSprite(ImDrawList* dl, ImTextureID atlasTex, HudSprite s, const ImVec2& pmin,
                            const ImVec2& pmax, ImU32 tint = IM_COL32(255, 255, 255, 255)) {
    if (!atlasTex || pmax.x <= pmin.x || pmax.y <= pmin.y) return;
    ImVec2 uv0, uv1;
    HudSpriteUv(s, uv0, uv1);
    dl->AddImage(atlasTex, pmin, pmax, uv0, uv1, tint);
}

inline void DrawAtlasSpriteAspect(ImDrawList* dl, ImTextureID atlasTex, HudSprite s,
                                  const ImVec2& pmin, const ImVec2& pmax,
                                  ImU32 tint = IM_COL32(255, 255, 255, 255)) {
    if (!atlasTex || pmax.x <= pmin.x || pmax.y <= pmin.y) return;
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    const float side = std::min(w, h);
    const ImVec2 mid((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
    DrawAtlasSprite(dl, atlasTex, s, ImVec2(mid.x - side * 0.5f, mid.y - side * 0.5f),
                    ImVec2(mid.x + side * 0.5f, mid.y + side * 0.5f), tint);
}

inline void DrawAtlasSpriteRotated(ImDrawList* dl, ImTextureID atlasTex, HudSprite s,
                                   const ImVec2& center, float halfSize, float dirX, float dirY,
                                   ImU32 tint = IM_COL32(255, 255, 255, 255)) {
    if (!atlasTex || halfSize <= 0.5f) return;
    ImVec2 uv0, uv1;
    HudSpriteUv(s, uv0, uv1);
    // Sprite points UP (-Y) in atlas; map (0, -1) -> (dirX, dirY)
    const ImVec2 up(dirX, dirY);
    const ImVec2 right(-dirY, dirX);
    auto pt = [&](float sx, float sy) {
        return ImVec2(center.x + (right.x * sx - up.x * sy) * halfSize,
                      center.y + (right.y * sx - up.y * sy) * halfSize);
    };
    const ImVec2 p1 = pt(-1.0f, -1.0f);  // top-left in sprite space (uv0.x, uv0.y)
    const ImVec2 p2 = pt(1.0f, -1.0f);   // top-right (uv1.x, uv0.y)
    const ImVec2 p3 = pt(1.0f, 1.0f);    // bot-right (uv1.x, uv1.y)
    const ImVec2 p4 = pt(-1.0f, 1.0f);   // bot-left (uv0.x, uv1.y)
    dl->AddImageQuad(atlasTex, p1, p2, p3, p4, uv0, ImVec2(uv1.x, uv0.y), uv1,
                     ImVec2(uv0.x, uv1.y), tint);
}

inline void DrawTexturedConvexPoly(ImDrawList* dl, ImTextureID tex, const ImVec2* pts, int count,
                                   const ImVec2& uvMin, const ImVec2& uvMax, const ImVec2& boxMin,
                                   const ImVec2& boxMax, ImU32 tint) {
    if (!tex || !pts || count < 3) return;
    const float w = std::max(1e-4f, boxMax.x - boxMin.x);
    const float h = std::max(1e-4f, boxMax.y - boxMin.y);
    const float du = uvMax.x - uvMin.x;
    const float dv = uvMax.y - uvMin.y;

    const bool pushTex = (tex != dl->_CmdHeader.TextureId);
    if (pushTex) dl->PushTextureID(tex);

    dl->PrimReserve((count - 2) * 3, count);
    const ImDrawIdx baseIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    for (int i = 0; i < count; ++i) {
        const float nx = std::clamp((pts[i].x - boxMin.x) / w, 0.0f, 1.0f);
        const float ny = std::clamp((pts[i].y - boxMin.y) / h, 0.0f, 1.0f);
        dl->PrimWriteVtx(pts[i], ImVec2(uvMin.x + nx * du, uvMin.y + ny * dv), tint);
    }
    for (int i = 1; i + 1 < count; ++i) {
        dl->PrimWriteIdx(baseIdx);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i + 1));
    }

    if (pushTex) dl->PopTextureID();
}

struct ChamferSpec {
    float tl = 0.0f;
    float tr = 0.0f;
    float br = 0.0f;
    float bl = 0.0f;
};

enum class PanelMaterial { Carbon, Topo };

inline int BuildChamferedPoly(const ImVec2& pmin, const ImVec2& pmax, const ChamferSpec& c,
                              ImVec2 out[8]) {
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    const float cap = std::max(0.0f, std::min(w, h) * 0.45f);
    const float tl = std::clamp(c.tl, 0.0f, cap);
    const float tr = std::clamp(c.tr, 0.0f, cap);
    const float br = std::clamp(c.br, 0.0f, cap);
    const float bl = std::clamp(c.bl, 0.0f, cap);

    int n = 0;
    auto push = [&](float px, float py) {
        if (n > 0 && std::fabs(out[n - 1].x - px) < 0.05f && std::fabs(out[n - 1].y - py) < 0.05f) {
            return;
        }
        out[n++] = ImVec2(px, py);
    };
    push(pmin.x + tl, pmin.y);
    push(pmax.x - tr, pmin.y);
    if (tr > 0.25f) push(pmax.x, pmin.y + tr);
    push(pmax.x, pmax.y - br);
    if (br > 0.25f) push(pmax.x - br, pmax.y);
    push(pmin.x + bl, pmax.y);
    if (bl > 0.25f) push(pmin.x, pmax.y - bl);
    push(pmin.x, pmin.y + tl);
    if (n > 1 && std::fabs(out[0].x - out[n - 1].x) < 0.05f &&
        std::fabs(out[0].y - out[n - 1].y) < 0.05f) {
        --n;
    }
    return n;
}

inline void DrawChamferedPanel(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax,
                               const ChamferSpec& chamfer, PanelMaterial mat, float alpha,
                               ImU32 accentCol, bool leftAccentBar, ImTextureID blurTex,
                               ImTextureID atlasTex, const ImVec2& displaySize,
                               bool cornerBrackets = true, bool darkSurface = false) {
    if (alpha <= 0.01f || pmax.x <= pmin.x + 2.0f || pmax.y <= pmin.y + 2.0f) return;

    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    ImVec2 pts[8];
    const int n = BuildChamferedPoly(pmin, pmax, chamfer, pts);
    if (n < 3) return;

    // 1. Two-stage soft directional elevation shadow
    ImVec2 shFar[8], shNear[8];
    for (int i = 0; i < n; ++i) {
        shFar[i] = ImVec2(pts[i].x + 2.0f, pts[i].y + 5.0f);
        shNear[i] = ImVec2(pts[i].x + 0.5f, pts[i].y + 2.0f);
    }
    dl->AddConvexPolyFilled(shFar, n, ScaleAlpha(IM_COL32(2, 3, 5, 95), alpha));
    dl->AddConvexPolyFilled(shNear, n, ScaleAlpha(IM_COL32(2, 3, 5, 155), alpha));

    // 2. Clipped live DX11 frosted glass backdrop
    if (blurTex && displaySize.x > 16.0f && displaySize.y > 16.0f) {
        const ImVec2 uv0(std::clamp(pmin.x / displaySize.x, 0.0f, 1.0f),
                         std::clamp(pmin.y / displaySize.y, 0.0f, 1.0f));
        const ImVec2 uv1(std::clamp(pmax.x / displaySize.x, 0.0f, 1.0f),
                         std::clamp(pmax.y / displaySize.y, 0.0f, 1.0f));
        DrawTexturedConvexPoly(dl, blurTex, pts, n, uv0, uv1, pmin, pmax,
                               ScaleAlpha(IM_COL32(234, 232, 226, 235), alpha));
    }

    // 3. Textured Carbon-Twill or Topographic Material Chassis (aspect-locked UV crop!)
    if (atlasTex) {
        ImVec2 baseUv0, baseUv1;
        HudSpriteUv(mat == PanelMaterial::Carbon ? HudSprite::SurfaceCarbon : HudSprite::SurfaceTopo,
                    baseUv0, baseUv1);
        const float maxU = baseUv1.x - baseUv0.x;
        const float maxV = baseUv1.y - baseUv0.y;
        const float texPx = 510.0f;
        const float uFrac = std::clamp(w / texPx, 0.15f, 1.0f);
        const float vFrac = std::clamp(h / texPx, 0.12f, 1.0f);
        const ImVec2 uvMin(baseUv0.x, baseUv0.y);
        const ImVec2 uvMax(baseUv0.x + maxU * uFrac, baseUv0.y + maxV * vFrac);
        const int surfA = blurTex ? (darkSurface ? 228 : 206) : (darkSurface ? 242 : 228);
        DrawTexturedConvexPoly(dl, atlasTex, pts, n, uvMin, uvMax, pmin, pmax,
                               ScaleAlpha(IM_COL32(255, 255, 255, surfA), alpha));
    } else {
        dl->AddConvexPolyFilled(pts, n, ScaleAlpha(IM_COL32(14, 16, 20, blurTex ? 196 : 228), alpha));
    }

    // 4. Inner Specular Top Glint & Left Accent Edge Luminous Bleed (clipped safely)
    dl->PushClipRect(pmin, pmax, true);
    if (atlasTex) {
        if (leftAccentBar && (accentCol & IM_COL32_A_MASK) != 0) {
            const float bleedW = std::min(w * 0.48f, 76.0f);
            DrawAtlasSprite(dl, atlasTex, HudSprite::LeftAccentGlow, pmin,
                            ImVec2(pmin.x + bleedW, pmax.y),
                            ScaleAlpha(accentCol, 0.28f * alpha));
        }
        DrawAtlasSprite(dl, atlasTex, HudSprite::TopBevelGlint, ImVec2(pmin.x, pmin.y),
                        ImVec2(pmax.x, pmin.y + std::min(h * 0.55f, 18.0f)),
                        ScaleAlpha(IM_COL32(255, 252, 244, 28), alpha));
    }
    if (leftAccentBar && (accentCol & IM_COL32_A_MASK) != 0) {
        const float y0 = pmin.y + std::max(2.0f, chamfer.tl * 0.65f);
        const float y1 = pmax.y - std::max(2.0f, chamfer.bl * 0.65f);
        dl->AddRectFilled(ImVec2(pmin.x, y0), ImVec2(pmin.x + 3.2f, y1),
                          ScaleAlpha(accentCol, 0.96f * alpha), 0.5f);
    }
    dl->PopClipRect();

    // 5. Outer Machined Chamfer Perimeter & Top Crisp Rim
    dl->AddPolyline(pts, n, ScaleAlpha(IM_COL32(242, 240, 232, 62), alpha), ImDrawFlags_Closed,
                    1.05f);
    if (w > chamfer.tl + chamfer.tr + 12.0f) {
        dl->AddLine(ImVec2(pmin.x + chamfer.tl + 2.0f, pmin.y + 1.0f),
                    ImVec2(pmax.x - chamfer.tr - 2.0f, pmin.y + 1.0f),
                    ScaleAlpha(IM_COL32(255, 252, 245, 58), alpha), 1.0f);
    }

    // 6. Machined Corner L-Brackets / Chamfer Accent Ribs
    if (cornerBrackets) {
        const ImU32 brkCol = (accentCol & IM_COL32_A_MASK) != 0
                                 ? ScaleAlpha(accentCol, 0.72f * alpha)
                                 : ScaleAlpha(IM_COL32(236, 234, 226, 140), alpha);
        const float arm = std::clamp(std::min(w, h) * 0.22f, 5.5f, 10.0f);
        const float cap = std::max(0.0f, std::min(w, h) * 0.45f);
        const float effBl = std::clamp(chamfer.bl, 0.0f, cap);
        const float effTr = std::clamp(chamfer.tr, 0.0f, cap);
        const float effTl = std::clamp(chamfer.tl, 0.0f, cap);
        const float effBr = std::clamp(chamfer.br, 0.0f, cap);

        if (effBl <= 4.5f) {
            dl->AddLine(ImVec2(pmin.x, pmax.y - arm), ImVec2(pmin.x, pmax.y), brkCol, 1.4f);
            dl->AddLine(ImVec2(pmin.x, pmax.y), ImVec2(pmin.x + arm, pmax.y), brkCol, 1.4f);
        } else {
            dl->AddLine(ImVec2(pmin.x, pmax.y - effBl), ImVec2(pmin.x + effBl, pmax.y), brkCol,
                        1.7f);
        }
        if (effTr <= 4.5f) {
            dl->AddLine(ImVec2(pmax.x - arm, pmin.y), ImVec2(pmax.x, pmin.y), brkCol, 1.4f);
            dl->AddLine(ImVec2(pmax.x, pmin.y), ImVec2(pmax.x, pmin.y + arm), brkCol, 1.4f);
        } else {
            dl->AddLine(ImVec2(pmax.x - effTr, pmin.y), ImVec2(pmax.x, pmin.y + effTr), brkCol,
                        1.7f);
        }
        if (effTl <= 5.0f && !leftAccentBar) {
            dl->AddLine(ImVec2(pmin.x, pmin.y + arm), ImVec2(pmin.x, pmin.y), brkCol, 1.3f);
            dl->AddLine(ImVec2(pmin.x, pmin.y), ImVec2(pmin.x + arm, pmin.y), brkCol, 1.3f);
        }
        if (effBr <= 5.0f) {
            dl->AddLine(ImVec2(pmax.x - arm, pmax.y), ImVec2(pmax.x, pmax.y), brkCol, 1.3f);
            dl->AddLine(ImVec2(pmax.x, pmax.y), ImVec2(pmax.x, pmax.y - arm), brkCol, 1.3f);
        }
    }
}

inline void DrawSkewedRibbon(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax, float skewPx,
                             ImU32 fillTop, ImU32 fillBot, ImU32 borderCol,
                             ImTextureID atlasTex = 0, ImU32 hazardTint = 0) {
    const float h = pmax.y - pmin.y;
    const float w = pmax.x - pmin.x;
    if (h <= 2.0f || w <= 2.0f) return;
    const float sk = std::clamp(skewPx, -w * 0.25f, w * 0.25f);
    const ImVec2 quad[4] = {
        ImVec2(pmin.x + sk, pmin.y),
        ImVec2(pmax.x + sk, pmin.y),
        ImVec2(pmax.x - sk, pmax.y),
        ImVec2(pmin.x - sk, pmax.y),
    };
    // Subtle vertical shading via split or solid poly
    dl->AddConvexPolyFilled(quad, 4, fillBot);
    const ImVec2 topHalf[4] = {
        quad[0],
        quad[1],
        ImVec2((quad[1].x + quad[2].x) * 0.5f, (pmin.y + pmax.y) * 0.5f),
        ImVec2((quad[0].x + quad[3].x) * 0.5f, (pmin.y + pmax.y) * 0.5f),
    };
    dl->AddConvexPolyFilled(topHalf, 4, fillTop);
    if (atlasTex && (hazardTint & IM_COL32_A_MASK) != 0) {
        ImVec2 uv0, uv1;
        HudSpriteUv(HudSprite::HazardStripe, uv0, uv1);
        const float rep = std::clamp(w / 140.0f, 0.2f, 1.0f);
        dl->AddImageQuad(atlasTex, quad[0], quad[1], quad[2], quad[3], uv0,
                         ImVec2(uv0.x + (uv1.x - uv0.x) * rep, uv0.y),
                         ImVec2(uv0.x + (uv1.x - uv0.x) * rep, uv1.y), ImVec2(uv0.x, uv1.y),
                         hazardTint);
    }
    if ((borderCol & IM_COL32_A_MASK) != 0) {
        dl->AddPolyline(quad, 4, borderCol, ImDrawFlags_Closed, 1.0f);
    }
    dl->AddLine(ImVec2(quad[0].x + 2.0f, pmin.y + 1.0f),
                ImVec2(quad[1].x - 2.0f, pmin.y + 1.0f),
                ScaleAlpha(IM_COL32(255, 255, 255, 72),
                           ((fillTop >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f),
                1.0f);
}

inline void DrawSegmentedProgressBar(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax,
                                     float deliveredFrac, float onboardFrac, int segments,
                                     ImU32 trackCol, ImU32 delivCol, ImU32 onboardCol,
                                     float skewPx = 2.0f) {
    const int segs = std::clamp(segments, 2, 10);
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    if (w <= 4.0f || h <= 1.0f) return;
    const float gap = std::clamp(w * 0.04f, 1.5f, 3.0f);
    const float segW = (w - gap * static_cast<float>(segs - 1)) / static_cast<float>(segs);
    if (segW <= 1.5f) return;

    const float dFrac = std::clamp(deliveredFrac, 0.0f, 1.0f);
    const float oFrac = std::clamp(onboardFrac, 0.0f, 1.0f - dFrac);
    const int dSegs = static_cast<int>(std::round(dFrac * segs));
    const int totSegs = static_cast<int>(std::round((dFrac + oFrac) * segs));

    const float trkAlpha = static_cast<float>((trackCol >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    dl->AddRectFilled(
        ImVec2(pmin.x - 1.0f, pmin.y - 1.0f),
        ImVec2(pmax.x + skewPx + 1.0f, pmax.y + 1.0f),
        ScaleAlpha(IM_COL32(6, 8, 11, 145), std::clamp(trkAlpha * 4.0f, 0.0f, 1.0f)), 1.5f);

    for (int i = 0; i < segs; ++i) {
        const float x0 = pmin.x + static_cast<float>(i) * (segW + gap);
        const float x1 = x0 + segW;
        const ImVec2 pts[4] = {
            ImVec2(x0 + skewPx, pmin.y),
            ImVec2(x1 + skewPx, pmin.y),
            ImVec2(x1 - skewPx * 0.5f, pmax.y),
            ImVec2(x0 - skewPx * 0.5f, pmax.y),
        };
        const ImU32 col = (i < dSegs) ? delivCol : ((i < totSegs) ? onboardCol : trackCol);
        dl->AddConvexPolyFilled(pts, 4, col);
    }
}

inline CargoVisualKind ClassifyCargoVisual(const std::string& cargoId,
                                           const std::string& cargoName) {
    const std::string key = LowerAscii(cargoId + " " + cargoName);
    if (key.find("log") != std::string::npos) return CargoVisualKind::Logs;
    if (key.find("pipe") != std::string::npos) return CargoVisualKind::Pipes;
    if (key.find("metalplanks") != std::string::npos || key.find("beam") != std::string::npos ||
        key.find("ironroad") != std::string::npos || key.find("rail") != std::string::npos ||
        key.find("metalroll") != std::string::npos) {
        return CargoVisualKind::Beams;
    }
    if (key.find("plank") != std::string::npos || key.find("wood") != std::string::npos ||
        key.find("cellulose") != std::string::npos) {
        return CargoVisualKind::Planks;
    }
    if (key.find("drill") != std::string::npos || key.find("oversized") != std::string::npos ||
        key.find("oilrig") != std::string::npos || key.find("oil rig") != std::string::npos ||
        key.find("salvage") != std::string::npos) {
        if (key.find("container") != std::string::npos) return CargoVisualKind::Container;
        return CargoVisualKind::Parts;
    }
    if (key.find("fuel") != std::string::npos || key.find("barrel") != std::string::npos ||
        key.find("oil") != std::string::npos || key.find("cistern") != std::string::npos ||
        key.find("bigbar") != std::string::npos) {
        return CargoVisualKind::Fuel;
    }
    if (key.find("repair") != std::string::npos || key.find("spare") != std::string::npos ||
        key.find("service") != std::string::npos || key.find("boiler") != std::string::npos ||
        key.find("chiller") != std::string::npos || key.find("ba20") != std::string::npos ||
        key.find("minecart") != std::string::npos || key.find("cable") != std::string::npos) {
        return CargoVisualKind::Parts;
    }
    if (key.find("concrete") != std::string::npos || key.find("slab") != std::string::npos) {
        return CargoVisualKind::Concrete;
    }
    if (key.find("brick") != std::string::npos) return CargoVisualKind::Bricks;
    if (key.find("container") != std::string::npos || key.find("cabin") != std::string::npos ||
        key.find("crate") != std::string::npos || key.find("consumable") != std::string::npos ||
        key.find("shelter") != std::string::npos || key.find("pod") != std::string::npos ||
        key.find("metaljunk") != std::string::npos) {
        return CargoVisualKind::Container;
    }
    if (key.find("bag") != std::string::npos || key.find("cement") != std::string::npos ||
        key.find("sand") != std::string::npos || key.find("fertilizer") != std::string::npos ||
        key.find("gold") != std::string::npos) {
        return CargoVisualKind::Bags;
    }
    return CargoVisualKind::Generic;
}

inline void DrawCargoSprite(ImDrawList* dl, CargoVisualKind kind, const ImVec2& pmin,
                            const ImVec2& pmax, float alpha = 1.0f, ImTextureID atlasTex = 0) {
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    if (w < 6.0f || h < 6.0f || alpha <= 0.01f) return;

    if (atlasTex) {
        // Fit square 1:1 studio isometric cell centered inside [pmin, pmax]
        const float side = std::max(w, h) * 1.04f;
        const float clampedSide = std::min(side, std::min(w, h) * 1.28f);
        const ImVec2 mid((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
        const ImVec2 c0(mid.x - clampedSide * 0.5f, mid.y - clampedSide * 0.5f);
        const ImVec2 c1(mid.x + clampedSide * 0.5f, mid.y + clampedSide * 0.5f);
        DrawAtlasSprite(dl, atlasTex, CargoKindToSprite(kind), c0, c1,
                        ScaleAlpha(IM_COL32(255, 255, 255, 255), alpha));
        return;
    }

    auto C = [&](int r, int g, int b, int a = 255) -> ImU32 {
        return ScaleAlpha(IM_COL32(r, g, b, a), alpha);
    };
    const ImU32 darkEdge = C(12, 13, 15, 235);

    switch (kind) {
        case CargoVisualKind::Beams: {
            // Stacked twin I-beams with bright top specular edge, dark recessed web, & ribs
            const float y0 = pmin.y + h * 0.14f;
            const float y1 = pmin.y + h * 0.86f;
            const float flangeH = std::max(2.2f, (y1 - y0) * 0.25f);
            dl->AddRectFilled(ImVec2(pmin.x + w * 0.05f, y0 + flangeH * 0.65f),
                              ImVec2(pmax.x - w * 0.05f, y1 - flangeH * 0.65f), C(60, 74, 94));
            dl->AddRectFilled(ImVec2(pmin.x, y0), ImVec2(pmax.x, y0 + flangeH), C(176, 190, 208),
                              1.2f);
            dl->AddLine(ImVec2(pmin.x + 1.0f, y0 + 0.8f), ImVec2(pmax.x - 1.0f, y0 + 0.8f),
                        C(241, 245, 249, 220), 1.0f);
            dl->AddRectFilled(ImVec2(pmin.x, y1 - flangeH), ImVec2(pmax.x, y1), C(148, 163, 184),
                              1.2f);
            dl->AddRect(ImVec2(pmin.x, y0), ImVec2(pmax.x, y0 + flangeH), darkEdge, 1.2f, 0, 0.9f);
            dl->AddRect(ImVec2(pmin.x, y1 - flangeH), ImVec2(pmax.x, y1), darkEdge, 1.2f, 0, 0.9f);
            for (int i = 1; i <= 3; ++i) {
                const float rx = pmin.x + w * (0.25f * static_cast<float>(i));
                dl->AddLine(ImVec2(rx, y0 + flangeH), ImVec2(rx, y1 - flangeH), C(203, 213, 225),
                            1.2f);
            }
            break;
        }
        case CargoVisualKind::Planks: {
            // 3-tier staggered timber stack with bright top face, end-cut highlights, & steel straps
            const float x0 = pmin.x + w * 0.03f;
            const float x1 = pmax.x - w * 0.03f;
            const float layerH = std::max(2.4f, h * 0.24f);
            const ImU32 cols[3] = {C(251, 191, 36), C(245, 158, 11), C(217, 119, 6)};
            for (int i = 0; i < 3; ++i) {
                const float inset = (2 - i) * w * 0.045f;
                const float ly = pmin.y + h * (0.12f + 0.24f * static_cast<float>(i));
                const ImVec2 b0(x0 + inset, ly), b1(x1 - inset, ly + layerH);
                dl->AddRectFilled(b0, b1, cols[i], 1.0f);
                dl->AddRectFilled(ImVec2(b1.x - std::max(2.5f, w * 0.08f), b0.y), b1,
                                  C(254, 240, 138, 220), 0.5f);
                dl->AddRect(b0, b1, C(69, 26, 3, 220), 1.0f, 0, 0.9f);
            }
            dl->AddLine(ImVec2(pmin.x + w * 0.27f, pmin.y + h * 0.11f),
                        ImVec2(pmin.x + w * 0.27f, pmin.y + h * 0.88f), C(30, 41, 59), 1.6f);
            dl->AddLine(ImVec2(pmin.x + w * 0.70f, pmin.y + h * 0.11f),
                        ImVec2(pmin.x + w * 0.70f, pmin.y + h * 0.88f), C(30, 41, 59), 1.6f);
            break;
        }
        case CargoVisualKind::Pipes: {
            // 3-pipe stacked pyramid with metallic highlights & hollow dark bores
            const float rBore = std::max(2.1f, h * 0.175f);
            const float yBot = pmin.y + h * 0.70f;
            const float yMid = pmin.y + h * 0.50f;
            const float yTop = pmin.y + h * 0.30f;
            auto drawPipe = [&](float xStart, float xEnd, float yc, ImU32 bodyCol) {
                dl->AddRectFilled(ImVec2(xStart, yc - rBore), ImVec2(xEnd - rBore, yc + rBore),
                                  bodyCol, 2.0f);
                dl->AddLine(ImVec2(xStart + 1.5f, yc - rBore * 0.55f),
                            ImVec2(xEnd - rBore * 1.3f, yc - rBore * 0.55f),
                            C(226, 232, 240, 175), 1.0f);
                dl->AddRect(ImVec2(xStart, yc - rBore), ImVec2(xEnd - rBore * 0.3f, yc + rBore),
                            darkEdge, 2.0f, 0, 0.8f);
                dl->AddCircleFilled(ImVec2(xEnd - rBore, yc), rBore, C(20, 28, 42), 12);
                dl->AddCircle(ImVec2(xEnd - rBore, yc), rBore, C(203, 213, 225), 12, 1.15f);
            };
            drawPipe(pmin.x + w * 0.04f, pmax.x - w * 0.03f, yBot, C(100, 116, 139));
            drawPipe(pmin.x + w * 0.06f, pmax.x - w * 0.09f, yMid, C(125, 140, 160));
            drawPipe(pmin.x + w * 0.10f, pmax.x - w * 0.04f, yTop, C(156, 170, 190));
            break;
        }
        case CargoVisualKind::Parts: {
            // Industrial slate-steel tool crate with corner bumpers + crisp bone-ice service cross
            const float padX = w * 0.08f;
            const float padY = h * 0.08f;
            const ImVec2 b0(pmin.x + padX, pmin.y + padY);
            const ImVec2 b1(pmax.x - padX, pmax.y - padY);
            dl->AddRectFilled(b0, b1, C(40, 50, 62), 2.5f);
            dl->AddRectFilled(b0, ImVec2(b1.x, b0.y + (b1.y - b0.y) * 0.24f), C(62, 78, 96), 2.0f);
            dl->AddRect(b0, b1, C(124, 190, 224), 2.5f, 0, 1.3f);
            const ImVec2 c((b0.x + b1.x) * 0.5f, b0.y + (b1.y - b0.y) * 0.58f);
            const float cr = std::min(b1.x - b0.x, b1.y - b0.y) * 0.28f;
            dl->AddLine(ImVec2(c.x - cr, c.y), ImVec2(c.x + cr, c.y), C(224, 238, 246), 2.1f);
            dl->AddLine(ImVec2(c.x, c.y - cr), ImVec2(c.x, c.y + cr), C(224, 238, 246), 2.1f);
            break;
        }
        case CargoVisualKind::Fuel: {
            // Twin hazard drums with top caps, dark bands, & highlight sheen
            const float dw = std::min(w * 0.36f, h * 0.68f);
            const float gap = dw * 0.20f;
            const float cx = (pmin.x + pmax.x) * 0.5f;
            const float y0 = pmin.y + h * 0.14f;
            const float y1 = pmax.y - h * 0.10f;
            auto drawDrum = [&](float dx0, float dx1, ImU32 bodyCol) {
                const ImVec2 d0(dx0, y0), d1(dx1, y1);
                dl->AddRectFilled(d0, d1, bodyCol, 2.2f);
                dl->AddLine(ImVec2(dx0 + 2.0f, y0 + 2.0f), ImVec2(dx0 + 2.0f, y1 - 2.0f),
                            C(254, 249, 195, 190), 1.1f);
                dl->AddRectFilled(ImVec2(dx0 + dw * 0.22f, y0 - 2.0f),
                                  ImVec2(dx0 + dw * 0.52f, y0 + 1.0f), C(226, 232, 240), 1.0f);
                dl->AddRect(d0, d1, C(66, 32, 6, 225), 2.2f, 0, 1.0f);
                dl->AddLine(ImVec2(dx0, y0 + (y1 - y0) * 0.35f),
                            ImVec2(dx1, y0 + (y1 - y0) * 0.35f), C(66, 32, 6), 1.2f);
                dl->AddLine(ImVec2(dx0, y0 + (y1 - y0) * 0.68f),
                            ImVec2(dx1, y0 + (y1 - y0) * 0.68f), C(66, 32, 6), 1.2f);
            };
            drawDrum(cx - gap * 0.5f - dw, cx - gap * 0.5f, C(250, 204, 21));
            drawDrum(cx + gap * 0.5f, cx + gap * 0.5f + dw, C(234, 179, 8));
            break;
        }
        case CargoVisualKind::Logs: {
            // 3-log stacked pyramid with bark shading + cream end-grain circles + pith dot
            const float rLog = std::max(2.1f, h * 0.175f);
            const float yBot = pmin.y + h * 0.70f;
            const float yMid = pmin.y + h * 0.50f;
            const float yTop = pmin.y + h * 0.30f;
            auto drawLog = [&](float xStart, float xEnd, float yc, ImU32 barkCol) {
                dl->AddRectFilled(ImVec2(xStart, yc - rLog), ImVec2(xEnd - rLog, yc + rLog),
                                  barkCol, 2.0f);
                dl->AddRect(ImVec2(xStart, yc - rLog), ImVec2(xEnd - rLog * 0.3f, yc + rLog),
                            C(55, 22, 4, 220), 2.0f, 0, 0.8f);
                const ImVec2 endC(xEnd - rLog, yc);
                dl->AddCircleFilled(endC, rLog, C(253, 230, 138), 10);
                dl->AddCircle(endC, rLog, C(69, 26, 3), 10, 1.05f);
                dl->AddCircleFilled(endC, std::max(0.9f, rLog * 0.28f), C(120, 53, 15), 6);
            };
            drawLog(pmin.x + w * 0.04f, pmax.x - w * 0.03f, yBot, C(146, 64, 14));
            drawLog(pmin.x + w * 0.06f, pmax.x - w * 0.09f, yMid, C(164, 74, 12));
            drawLog(pmin.x + w * 0.10f, pmax.x - w * 0.04f, yTop, C(188, 90, 14));
            break;
        }
        case CargoVisualKind::Concrete: {
            const ImVec2 b0(pmin.x + w * 0.04f, pmin.y + h * 0.20f);
            const ImVec2 b1(pmax.x - w * 0.04f, pmax.y - h * 0.16f);
            dl->AddRectFilled(b0, b1, C(164, 162, 156), 2.0f);
            dl->AddRectFilled(b0, ImVec2(b1.x, b0.y + (b1.y - b0.y) * 0.34f), C(218, 216, 210),
                              1.5f);
            dl->AddRect(b0, b1, darkEdge, 2.0f, 0, 1.0f);
            dl->AddCircleFilled(ImVec2(b0.x + w * 0.20f, b0.y + (b1.y - b0.y) * 0.65f), 1.4f,
                                C(82, 82, 78), 6);
            dl->AddCircleFilled(ImVec2(b1.x - w * 0.20f, b0.y + (b1.y - b0.y) * 0.65f), 1.4f,
                                C(82, 82, 78), 6);
            break;
        }
        case CargoVisualKind::Bricks: {
            const ImVec2 b0(pmin.x + w * 0.10f, pmin.y + h * 0.14f);
            const ImVec2 b1(pmax.x - w * 0.10f, pmax.y - h * 0.14f);
            dl->AddRectFilled(b0, b1, C(194, 82, 58), 1.5f);
            dl->AddRect(b0, b1, darkEdge, 1.5f, 0, 1.0f);
            const float y1 = b0.y + (b1.y - b0.y) * 0.33f;
            const float y2 = b0.y + (b1.y - b0.y) * 0.66f;
            const float xm = (b0.x + b1.x) * 0.5f;
            dl->AddLine(ImVec2(b0.x, y1), ImVec2(b1.x, y1), C(241, 195, 180, 210), 1.0f);
            dl->AddLine(ImVec2(b0.x, y2), ImVec2(b1.x, y2), C(241, 195, 180, 210), 1.0f);
            dl->AddLine(ImVec2(xm, b0.y), ImVec2(xm, y1), C(241, 195, 180, 210), 1.0f);
            dl->AddLine(ImVec2(xm, y2), ImVec2(xm, b1.y), C(241, 195, 180, 210), 1.0f);
            break;
        }
        case CargoVisualKind::Container: {
            const ImVec2 b0(pmin.x + w * 0.05f, pmin.y + h * 0.12f);
            const ImVec2 b1(pmax.x - w * 0.05f, pmax.y - h * 0.12f);
            dl->AddRectFilled(b0, b1, C(30, 64, 118), 2.5f);
            dl->AddLine(ImVec2(b0.x + 2.0f, b0.y + 1.2f), ImVec2(b1.x - 2.0f, b0.y + 1.2f),
                        C(147, 197, 253, 190), 1.0f);
            dl->AddRect(b0, b1, C(96, 165, 250), 2.5f, 0, 1.2f);
            for (int i = 1; i <= 3; ++i) {
                const float rx = b0.x + (b1.x - b0.x) * (0.25f * static_cast<float>(i));
                dl->AddLine(ImVec2(rx, b0.y + 2.5f), ImVec2(rx, b1.y - 2.5f), C(96, 165, 250, 155),
                            1.1f);
            }
            break;
        }
        case CargoVisualKind::Bags: {
            const float cx = (pmin.x + pmax.x) * 0.5f;
            const float bw = std::min(w * 0.38f, h * 0.88f);
            const ImVec2 s10(cx - bw * 0.92f, pmin.y + h * 0.18f);
            const ImVec2 s11(cx + bw * 0.12f, pmax.y - h * 0.16f);
            const ImVec2 s20(cx - bw * 0.12f, pmin.y + h * 0.24f);
            const ImVec2 s21(cx + bw * 0.92f, pmax.y - h * 0.12f);
            dl->AddRectFilled(s10, s11, C(214, 210, 198), 2.5f);
            dl->AddRect(s10, s11, darkEdge, 2.5f, 0, 1.0f);
            dl->AddRectFilled(s20, s21, C(240, 237, 228), 2.5f);
            dl->AddRect(s20, s21, darkEdge, 2.5f, 0, 1.0f);
            dl->AddLine(ImVec2(s20.x + 3.0f, (s20.y + s21.y) * 0.5f),
                        ImVec2(s21.x - 3.0f, (s20.y + s21.y) * 0.5f), C(120, 114, 102), 1.0f);
            break;
        }
        case CargoVisualKind::Generic: {
            const ImVec2 b0(pmin.x + w * 0.10f, pmin.y + h * 0.12f);
            const ImVec2 b1(pmax.x - w * 0.10f, pmax.y - h * 0.12f);
            dl->AddRectFilled(b0, b1, C(148, 163, 184, 215), 2.5f);
            dl->AddRect(b0, b1, C(226, 232, 240), 2.5f, 0, 1.15f);
            dl->AddLine(b0, b1, C(71, 85, 105, 190), 1.0f);
            break;
        }
    }
}

inline UpcomingTurn ComputeUpcomingTurn(const GameState& gs, const Config& cfg,
                                        const RouteStop& stop) {
    UpcomingTurn res;
    if (!gs.valid || stop.legPoints.size() < 2) return res;

    const float mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;
    const float ang = std::atan2(gs.forward.x, -gs.forward.z) +
                      cfg.headingOffsetDeg * (kPi / 180.0f);
    const float c = std::cos(ang);
    const float s = std::sin(ang);

    auto toLocal = [&](const Vec2& pt) -> ImVec2 {
        const float dx = pt.x - gs.position.x;
        const float dz = pt.z - gs.position.z;
        const float sx = mirrorX * (c * dx + s * dz);
        const float sy = -s * dx + c * dz;
        return ImVec2(sx, sy);
    };

    size_t startIdx = 0;
    float bestDistSq = 1e30f;
    for (size_t i = 0; i < stop.legPoints.size(); ++i) {
        const float dx = stop.legPoints[i].x - gs.position.x;
        const float dz = stop.legPoints[i].z - gs.position.z;
        const float d2 = dx * dx + dz * dz;
        if (d2 < bestDistSq) {
            bestDistSq = d2;
            startIdx = i;
        }
    }

    if (startIdx + 2 >= stop.legPoints.size()) {
        res.valid = true;
        res.kind = RallyTurnKind::Straight;
        res.distMeters = stop.distFromPlayer;
        return res;
    }

    float accumDist = std::sqrt(bestDistSq);
    ImVec2 prevPt = toLocal(stop.legPoints[startIdx]);
    ImVec2 prevDir(0.0f, 0.0f);
    bool havePrevDir = false;

    for (size_t i = startIdx + 1; i < stop.legPoints.size(); ++i) {
        const ImVec2 curPt = toLocal(stop.legPoints[i]);
        const float vx = curPt.x - prevPt.x;
        const float vy = curPt.y - prevPt.y;
        const float segLen = std::hypot(vx, vy);
        if (segLen < 8.0f) continue;

        const ImVec2 dir(vx / segLen, vy / segLen);
        if (havePrevDir && accumDist >= 12.0f && accumDist <= 280.0f) {
            const float dot = std::clamp(prevDir.x * dir.x + prevDir.y * dir.y, -1.0f, 1.0f);
            const float cross = prevDir.x * dir.y - prevDir.y * dir.x;
            const float deg = std::atan2(cross, dot) * (180.0f / kPi);
            if (std::fabs(deg) >= 30.0f) {
                res.valid = true;
                res.distMeters = accumDist;
                if (deg <= -78.0f) res.kind = RallyTurnKind::SharpLeft;
                else if (deg < 0.0f) res.kind = RallyTurnKind::Left;
                else if (deg >= 78.0f) res.kind = RallyTurnKind::SharpRight;
                else res.kind = RallyTurnKind::Right;
                return res;
            }
        }
        accumDist += segLen;
        prevPt = curPt;
        prevDir = dir;
        havePrevDir = true;
        if (accumDist > 280.0f) break;
    }

    res.valid = true;
    res.kind = RallyTurnKind::Straight;
    res.distMeters = std::min(stop.distFromPlayer, accumDist);
    return res;
}

inline void DrawRallyTurnIcon(ImDrawList* dl, const ImVec2& c, float r, RallyTurnKind kind,
                              ImU32 col, ImTextureID atlasTex = 0) {
    if (atlasTex) {
        HudSprite sp = HudSprite::TurnStraight;
        switch (kind) {
            case RallyTurnKind::Straight: sp = HudSprite::TurnStraight; break;
            case RallyTurnKind::Left: sp = HudSprite::TurnLeft; break;
            case RallyTurnKind::Right: sp = HudSprite::TurnRight; break;
            case RallyTurnKind::SharpLeft: sp = HudSprite::TurnSharpLeft; break;
            case RallyTurnKind::SharpRight: sp = HudSprite::TurnSharpRight; break;
        }
        const float hs = r * 1.18f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft, ImVec2(c.x - hs * 1.45f, c.y - hs * 1.45f),
                        ImVec2(c.x + hs * 1.45f, c.y + hs * 1.45f), ScaleAlpha(col, 0.24f));
        DrawAtlasSprite(dl, atlasTex, sp, ImVec2(c.x - hs, c.y - hs), ImVec2(c.x + hs, c.y + hs),
                        col);
        return;
    }
    const float t = std::max(2.0f, r * 0.25f);
    auto arrowHead = [&](const ImVec2& tip, const ImVec2& dir) {
        const ImVec2 side(-dir.y, dir.x);
        const float aw = r * 0.44f;
        const float al = r * 0.48f;
        const ImVec2 p1(tip.x - dir.x * al + side.x * aw, tip.y - dir.y * al + side.y * aw);
        const ImVec2 p2(tip.x - dir.x * al - side.x * aw, tip.y - dir.y * al - side.y * aw);
        dl->AddTriangleFilled(tip, p1, p2, col);
    };
    switch (kind) {
        case RallyTurnKind::Straight: {
            const ImVec2 bot(c.x, c.y + r * 0.78f);
            const ImVec2 tip(c.x, c.y - r * 0.80f);
            dl->AddLine(bot, ImVec2(c.x, tip.y + r * 0.28f), col, t);
            arrowHead(tip, ImVec2(0.0f, -1.0f));
            break;
        }
        case RallyTurnKind::Left: {
            const ImVec2 p0(c.x + r * 0.36f, c.y + r * 0.78f);
            const ImVec2 p1(c.x + r * 0.36f, c.y - r * 0.08f);
            const ImVec2 p2(c.x + r * 0.16f, c.y - r * 0.26f);
            const ImVec2 p3(c.x - r * 0.42f, c.y - r * 0.26f);
            const ImVec2 pts[4] = {p0, p1, p2, p3};
            dl->AddPolyline(pts, 4, col, 0, t);
            arrowHead(ImVec2(c.x - r * 0.78f, c.y - r * 0.26f), ImVec2(-1.0f, 0.0f));
            break;
        }
        case RallyTurnKind::Right: {
            const ImVec2 p0(c.x - r * 0.36f, c.y + r * 0.78f);
            const ImVec2 p1(c.x - r * 0.36f, c.y - r * 0.08f);
            const ImVec2 p2(c.x - r * 0.16f, c.y - r * 0.26f);
            const ImVec2 p3(c.x + r * 0.42f, c.y - r * 0.26f);
            const ImVec2 pts[4] = {p0, p1, p2, p3};
            dl->AddPolyline(pts, 4, col, 0, t);
            arrowHead(ImVec2(c.x + r * 0.78f, c.y - r * 0.26f), ImVec2(1.0f, 0.0f));
            break;
        }
        case RallyTurnKind::SharpLeft: {
            const ImVec2 pts[4] = {
                ImVec2(c.x + r * 0.50f, c.y + r * 0.78f),
                ImVec2(c.x + r * 0.50f, c.y - r * 0.46f),
                ImVec2(c.x - r * 0.46f, c.y - r * 0.46f),
                ImVec2(c.x - r * 0.46f, c.y + r * 0.18f),
            };
            dl->AddPolyline(pts, 4, col, 0, t);
            arrowHead(ImVec2(c.x - r * 0.46f, c.y + r * 0.54f), ImVec2(0.0f, 1.0f));
            break;
        }
        case RallyTurnKind::SharpRight: {
            const ImVec2 pts[4] = {
                ImVec2(c.x - r * 0.50f, c.y + r * 0.78f),
                ImVec2(c.x - r * 0.50f, c.y - r * 0.46f),
                ImVec2(c.x + r * 0.46f, c.y - r * 0.46f),
                ImVec2(c.x + r * 0.46f, c.y + r * 0.18f),
            };
            dl->AddPolyline(pts, 4, col, 0, t);
            arrowHead(ImVec2(c.x + r * 0.46f, c.y + r * 0.54f), ImVec2(0.0f, 1.0f));
            break;
        }
    }
}

inline void DrawIconLock(ImDrawList* dl, const ImVec2& c, float r, ImU32 col,
                         ImTextureID atlasTex = 0) {
    if (atlasTex) {
        const float hs = r * 1.35f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::Padlock, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs), col);
        return;
    }
    dl->PathArcTo(ImVec2(c.x, c.y - r * 0.20f), r * 0.44f, kPi, kTwoPi, 10);
    dl->PathStroke(col, 0, 1.5f);
    const ImVec2 b0(c.x - r * 0.65f, c.y - r * 0.14f);
    const ImVec2 b1(c.x + r * 0.65f, c.y + r * 0.76f);
    dl->AddRectFilled(b0, b1, col, 1.6f);
    dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.30f), std::max(1.1f, r * 0.14f),
                        IM_COL32(12, 16, 24, 240), 8);
}

inline void DrawIconWarehouse(ImDrawList* dl, const ImVec2& c, float r, ImU32 col,
                              ImTextureID atlasTex = 0) {
    if (atlasTex) {
        const float hs = r * 1.65f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::DepotWarehouse, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs),
                        ScaleAlpha(IM_COL32(255, 255, 255, 255),
                                   ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f));
        return;
    }
    const ImVec2 roof[3] = {
        ImVec2(c.x, c.y - r * 0.85f),
        ImVec2(c.x + r * 0.92f, c.y - r * 0.12f),
        ImVec2(c.x - r * 0.92f, c.y - r * 0.12f),
    };
    dl->AddPolyline(roof, 3, col, ImDrawFlags_Closed, 1.4f);
    dl->AddRect(ImVec2(c.x - r * 0.72f, c.y - r * 0.12f),
                ImVec2(c.x + r * 0.72f, c.y + r * 0.80f), col, 1.0f, 0, 1.4f);
    dl->AddRectFilled(ImVec2(c.x - r * 0.26f, c.y + r * 0.22f),
                      ImVec2(c.x + r * 0.26f, c.y + r * 0.80f), ScaleAlpha(col, 0.55f), 0.5f);
}

inline void DrawIconTowTruck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col,
                             ImTextureID atlasTex = 0) {
    if (atlasTex) {
        const float hs = r * 1.55f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::CraneHook, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs),
                        ScaleAlpha(IM_COL32(255, 255, 255, 255),
                                   ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f));
        return;
    }
    const ImVec2 b0(c.x - r * 0.95f, c.y - r * 0.45f);
    const ImVec2 b1(c.x + r * 0.20f, c.y + r * 0.38f);
    dl->AddRectFilled(b0, b1, ScaleAlpha(col, 0.25f), 1.0f);
    dl->AddRect(b0, b1, col, 1.0f, 0, 1.3f);
    const ImVec2 cab[4] = {
        ImVec2(c.x + r * 0.20f, c.y - r * 0.24f),
        ImVec2(c.x + r * 0.65f, c.y - r * 0.24f),
        ImVec2(c.x + r * 0.95f, c.y + r * 0.10f),
        ImVec2(c.x + r * 0.95f, c.y + r * 0.38f),
    };
    dl->AddPolyline(cab, 4, col, 0, 1.3f);
    dl->AddLine(ImVec2(c.x + r * 0.20f, c.y + r * 0.38f), cab[3], col, 1.3f);
    dl->AddCircleFilled(ImVec2(c.x - r * 0.52f, c.y + r * 0.56f), r * 0.24f, col, 10);
    dl->AddCircleFilled(ImVec2(c.x + r * 0.56f, c.y + r * 0.56f), r * 0.24f, col, 10);
}

inline void DrawIconFuelDrop(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    const ImVec2 top(c.x, c.y - r * 0.92f);
    const ImVec2 right(c.x + r * 0.64f, c.y + r * 0.12f);
    const ImVec2 bot(c.x, c.y + r * 0.85f);
    const ImVec2 left(c.x - r * 0.64f, c.y + r * 0.12f);
    const ImVec2 pts[4] = {top, right, bot, left};
    dl->AddConvexPolyFilled(pts, 4, col);
    dl->AddCircleFilled(ImVec2(c.x, c.y + r * 0.24f), r * 0.56f, col, 12);
}

inline void DrawMiniTruckCab(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax,
                             float alpha = 1.0f, ImTextureID atlasTex = 0) {
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    if (w < 8.0f || h < 8.0f) return;
    if (atlasTex) {
        const float side = std::max(w, h) * 1.08f;
        const ImVec2 mid((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
        DrawAtlasSprite(dl, atlasTex, HudSprite::TruckCab6x6,
                        ImVec2(mid.x - side * 0.52f, mid.y - side * 0.48f),
                        ImVec2(mid.x + side * 0.52f, mid.y + side * 0.52f),
                        ScaleAlpha(IM_COL32(255, 255, 255, 255), alpha));
        return;
    }
    const ImU32 fill = ScaleAlpha(IM_COL32(74, 76, 80, 235), alpha);
    const ImU32 stroke = ScaleAlpha(IM_COL32(198, 196, 188, 240), alpha);
    const ImU32 wheelFill = ScaleAlpha(IM_COL32(18, 19, 22, 255), alpha);
    const ImVec2 cab[5] = {
        ImVec2(pmin.x + w * 0.08f, pmin.y + h * 0.16f),
        ImVec2(pmin.x + w * 0.58f, pmin.y + h * 0.16f),
        ImVec2(pmin.x + w * 0.92f, pmin.y + h * 0.48f),
        ImVec2(pmin.x + w * 0.92f, pmin.y + h * 0.74f),
        ImVec2(pmin.x + w * 0.08f, pmin.y + h * 0.74f),
    };
    dl->AddConvexPolyFilled(cab, 5, fill);
    dl->AddPolyline(cab, 5, stroke, ImDrawFlags_Closed, 1.2f);
    dl->AddLine(ImVec2(pmin.x + w * 0.54f, pmin.y + h * 0.24f),
                ImVec2(pmin.x + w * 0.78f, pmin.y + h * 0.46f),
                ScaleAlpha(IM_COL32(236, 234, 226, 220), alpha), 1.2f);
    const float wr = std::max(2.1f, h * 0.14f);
    dl->AddCircleFilled(ImVec2(pmin.x + w * 0.28f, pmin.y + h * 0.80f), wr, wheelFill, 10);
    dl->AddCircle(ImVec2(pmin.x + w * 0.28f, pmin.y + h * 0.80f), wr, stroke, 10, 1.0f);
    dl->AddCircleFilled(ImVec2(pmin.x + w * 0.74f, pmin.y + h * 0.80f), wr, wheelFill, 10);
    dl->AddCircle(ImVec2(pmin.x + w * 0.74f, pmin.y + h * 0.80f), wr, stroke, 10, 1.0f);
}

inline void DrawGlassSurface(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax, float rounding,
                             ImU32 tintCol, ImU32 borderCol, ImTextureID blurTex,
                             const ImVec2& displaySize, float alpha = 1.0f,
                             ImU32 leftAccentCol = 0) {
    if (alpha <= 0.01f || pmax.x <= pmin.x || pmax.y <= pmin.y) return;

    dl->AddRectFilled(ImVec2(pmin.x, pmin.y + 2.0f), ImVec2(pmax.x, pmax.y + 4.0f),
                      ScaleAlpha(IM_COL32(0, 0, 0, 110), alpha), rounding + 1.0f);

    if (blurTex && displaySize.x > 16.0f && displaySize.y > 16.0f) {
        const ImVec2 uv0(std::clamp(pmin.x / displaySize.x, 0.0f, 1.0f),
                         std::clamp(pmin.y / displaySize.y, 0.0f, 1.0f));
        const ImVec2 uv1(std::clamp(pmax.x / displaySize.x, 0.0f, 1.0f),
                         std::clamp(pmax.y / displaySize.y, 0.0f, 1.0f));
        dl->AddImageRounded(blurTex, pmin, pmax, uv0, uv1,
                            ScaleAlpha(IM_COL32(236, 235, 230, 255), alpha), rounding);
    }

    dl->AddRectFilled(pmin, pmax, ScaleAlpha(tintCol, alpha), rounding);

    // Subtle anodized vertical carbon sheen
    dl->PushClipRect(pmin, pmax, true);
    dl->AddRectFilledMultiColor(pmin, pmax,
                                ScaleAlpha(IM_COL32(255, 252, 245, 11), alpha),
                                ScaleAlpha(IM_COL32(255, 252, 245, 11), alpha),
                                ScaleAlpha(IM_COL32(0, 0, 0, 26), alpha),
                                ScaleAlpha(IM_COL32(0, 0, 0, 26), alpha));
    if (leftAccentCol != 0) {
        dl->AddRectFilled(ImVec2(pmin.x, pmin.y + 1.0f),
                          ImVec2(pmin.x + 3.0f, pmax.y - 1.0f),
                          ScaleAlpha(leftAccentCol, alpha), 1.0f);
    }
    dl->PopClipRect();

    if (borderCol != 0) {
        dl->AddRect(pmin, pmax, ScaleAlpha(borderCol, alpha), rounding, 0, 1.0f);
    }
    const float inset = std::max(3.0f, rounding * 0.55f);
    if (pmax.x - pmin.x > inset * 2.0f + 4.0f) {
        dl->AddLine(ImVec2(pmin.x + inset, pmin.y + 1.0f),
                    ImVec2(pmax.x - inset, pmin.y + 1.0f),
                    ScaleAlpha(IM_COL32(248, 246, 238, 34), alpha), 1.0f);
    }
}

inline void DrawHudProgressBar(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax,
                               float deliveredFrac, float onboardFrac, ImU32 trackCol,
                               ImU32 delivCol, ImU32 onboardCol, float rounding = 1.0f) {
    const float w = pmax.x - pmin.x;
    if (w <= 1.0f || pmax.y <= pmin.y) return;
    dl->AddRectFilled(pmin, pmax, trackCol, rounding);
    const float dFrac = std::clamp(deliveredFrac, 0.0f, 1.0f);
    const float oFrac = std::clamp(onboardFrac, 0.0f, 1.0f - dFrac);
    float cx = pmin.x;
    if (dFrac > 0.005f) {
        const float dx1 = std::min(pmax.x, cx + w * dFrac);
        if (dx1 > cx + 0.5f) {
            dl->AddRectFilled(ImVec2(cx, pmin.y), ImVec2(dx1, pmax.y), delivCol, rounding);
            cx = dx1;
        }
    }
    if (oFrac > 0.005f) {
        const float ox1 = std::min(pmax.x, cx + w * oFrac);
        if (ox1 > cx + 0.5f) {
            dl->AddRectFilled(ImVec2(cx, pmin.y), ImVec2(ox1, pmax.y), onboardCol, rounding);
        }
    }
}

inline void DrawArcStroke(ImDrawList* dl, const ImVec2& center, float radius, float startRad,
                          float endRad, ImU32 col, float thickness, int segs = 24) {
    if ((col & IM_COL32_A_MASK) == 0 || radius <= 1.0f) return;
    dl->PathClear();
    dl->PathArcTo(center, radius, startRad, endRad, segs);
    dl->PathStroke(col, 0, thickness);
}

inline void DrawProgressRing(ImDrawList* dl, const ImVec2& center, float radius, float thickness,
                             float deliveredFrac, float onboardFrac, ImU32 trackCol,
                             ImU32 delivCol, ImU32 onboardCol) {
    dl->AddCircle(center, radius, trackCol, 22, thickness);
    const float dFrac = std::clamp(deliveredFrac, 0.0f, 1.0f);
    const float oFrac = std::clamp(onboardFrac, 0.0f, 1.0f - dFrac);
    constexpr float kTop = -kPi * 0.5f;
    if (dFrac > 0.005f) {
        DrawArcStroke(dl, center, radius, kTop, kTop + kTwoPi * dFrac, delivCol, thickness, 22);
    }
    if (oFrac > 0.005f) {
        const float a0 = kTop + kTwoPi * dFrac;
        DrawArcStroke(dl, center, radius, a0, a0 + kTwoPi * oFrac, onboardCol, thickness, 22);
    }
}

inline float DrawSlotDots(ImDrawList* dl, const ImVec2& pos, int slots, ImU32 col) {
    if (slots <= 0) return 0.0f;
    const int n = std::min(slots, 6);
    const float sz = 5.5f;
    const float gap = 2.5f;
    for (int i = 0; i < n; ++i) {
        const float x0 = pos.x + static_cast<float>(i) * (sz + gap);
        dl->AddRectFilled(ImVec2(x0, pos.y), ImVec2(x0 + sz, pos.y + sz), col, 1.2f);
    }
    return static_cast<float>(n) * (sz + gap);
}

inline void DrawDiagonalStripedRect(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax,
                                    float rounding, ImU32 bg, ImU32 stripeCol, ImU32 borderCol) {
    dl->AddRectFilled(pmin, pmax, bg, rounding);
    dl->PushClipRect(pmin, pmax, true);
    const float h = pmax.y - pmin.y;
    for (float sx = pmin.x - h; sx < pmax.x; sx += 6.0f) {
        dl->AddLine(ImVec2(sx, pmax.y), ImVec2(sx + h, pmin.y), stripeCol, 2.2f);
    }
    dl->PopClipRect();
    if (borderCol != 0) {
        dl->AddRect(pmin, pmax, borderCol, rounding, 0, 1.0f);
    }
}

// Peripheral directional tip-over edge halo: renders soft multi-stop gradient vignette bands
// strictly on the tipping screen edge (left/right roll, top/bottom pitch) with feathered vertical
// taper caps so the player gets instant zero-eye-movement stability cues with zero harsh edges.
inline void DrawDirectionalTipHalo(ImDrawList* dl, const ImVec2& displaySize,
                                   const TipEdgeHalo& halo, float pulse, ImU32 warnCol,
                                   ImU32 dangerCol) {
    if (!dl || displaySize.x < 64.0f || displaySize.y < 64.0f) return;
    const ImU32 baseCol = halo.danger ? dangerCol : warnCol;
    const float pScale = halo.danger ? pulse : (0.84f + 0.16f * pulse);
    const ImU32 colZero = baseCol & ~IM_COL32_A_MASK;

    const float bandW = std::clamp(displaySize.x * (halo.danger ? 0.056f : 0.038f), 34.0f, 96.0f);
    const float capH = std::clamp(displaySize.y * 0.10f, 44.0f, 120.0f);
    const float yCore0 = displaySize.y * 0.18f;
    const float yCore1 = displaySize.y * 0.82f;
    const float yTop = std::max(0.0f, yCore0 - capH);
    const float yBot = std::min(displaySize.y, yCore1 + capH);
    const float rimW = halo.danger ? 3.8f : 2.4f;

    if (halo.leftAlpha > 0.01f) {
        const float a = std::clamp(halo.leftAlpha * pScale, 0.0f, 0.95f);
        const ImU32 edgeCol = ScaleAlpha(baseCol, a * (halo.danger ? 0.42f : 0.27f));
        const ImU32 midCol = ScaleAlpha(baseCol, a * (halo.danger ? 0.14f : 0.09f));
        const ImU32 rimCol = ScaleAlpha(baseCol, a * 0.90f);
        const float xMid = bandW * 0.45f;
        // Soft top feathered taper (yTop -> yCore0)
        dl->AddRectFilledMultiColor(ImVec2(0.0f, yTop), ImVec2(xMid, yCore0), colZero, colZero,
                                    midCol, edgeCol);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yTop), ImVec2(bandW, yCore0), colZero, colZero,
                                    colZero, midCol);
        dl->AddRectFilledMultiColor(ImVec2(0.0f, yTop), ImVec2(rimW, yCore0), colZero, colZero,
                                    rimCol, rimCol);
        // Core vertical side band (yCore0 -> yCore1)
        dl->AddRectFilledMultiColor(ImVec2(0.0f, yCore0), ImVec2(xMid, yCore1), edgeCol, midCol,
                                    midCol, edgeCol);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yCore0), ImVec2(bandW, yCore1), midCol, colZero,
                                    colZero, midCol);
        dl->AddRectFilled(ImVec2(0.0f, yCore0), ImVec2(rimW, yCore1), rimCol);
        // Soft bottom feathered taper (yCore1 -> yBot)
        dl->AddRectFilledMultiColor(ImVec2(0.0f, yCore1), ImVec2(xMid, yBot), edgeCol, midCol,
                                    colZero, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yCore1), ImVec2(bandW, yBot), midCol, colZero,
                                    colZero, colZero);
        dl->AddRectFilledMultiColor(ImVec2(0.0f, yCore1), ImVec2(rimW, yBot), rimCol, rimCol,
                                    colZero, colZero);
    }
    if (halo.rightAlpha > 0.01f) {
        const float a = std::clamp(halo.rightAlpha * pScale, 0.0f, 0.95f);
        const ImU32 edgeCol = ScaleAlpha(baseCol, a * (halo.danger ? 0.42f : 0.27f));
        const ImU32 midCol = ScaleAlpha(baseCol, a * (halo.danger ? 0.14f : 0.09f));
        const ImU32 rimCol = ScaleAlpha(baseCol, a * 0.90f);
        const float xR = displaySize.x;
        const float xMid = xR - bandW * 0.45f;
        const float xIn = xR - bandW;
        // Soft top feathered taper
        dl->AddRectFilledMultiColor(ImVec2(xIn, yTop), ImVec2(xMid, yCore0), colZero, colZero,
                                    midCol, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yTop), ImVec2(xR, yCore0), colZero, colZero,
                                    edgeCol, midCol);
        dl->AddRectFilledMultiColor(ImVec2(xR - rimW, yTop), ImVec2(xR, yCore0), colZero, colZero,
                                    rimCol, rimCol);
        // Core vertical side band
        dl->AddRectFilledMultiColor(ImVec2(xIn, yCore0), ImVec2(xMid, yCore1), colZero, midCol,
                                    midCol, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yCore0), ImVec2(xR, yCore1), midCol, edgeCol,
                                    edgeCol, midCol);
        dl->AddRectFilled(ImVec2(xR - rimW, yCore0), ImVec2(xR, yCore1), rimCol);
        // Soft bottom feathered taper
        dl->AddRectFilledMultiColor(ImVec2(xIn, yCore1), ImVec2(xMid, yBot), colZero, midCol,
                                    colZero, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xMid, yCore1), ImVec2(xR, yBot), midCol, edgeCol,
                                    colZero, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xR - rimW, yCore1), ImVec2(xR, yBot), rimCol, rimCol,
                                    colZero, colZero);
    }
    if (halo.pitchAlpha > 0.01f) {
        const float a = std::clamp(halo.pitchAlpha * pScale, 0.0f, 0.90f);
        const float bandH = std::clamp(displaySize.y * 0.038f, 22.0f, 54.0f);
        const ImU32 edgeCol = ScaleAlpha(baseCol, a * 0.32f);
        const ImU32 rimCol = ScaleAlpha(baseCol, a * 0.84f);
        const float xCore0 = displaySize.x * 0.30f;
        const float xCore1 = displaySize.x * 0.70f;
        const float capW = displaySize.x * 0.08f;
        const float yB = displaySize.y;
        // Feathered left/right pitch taper + center core
        dl->AddRectFilledMultiColor(ImVec2(xCore0 - capW, yB - bandH), ImVec2(xCore0, yB), colZero,
                                    colZero, edgeCol, colZero);
        dl->AddRectFilledMultiColor(ImVec2(xCore0, yB - bandH), ImVec2(xCore1, yB), colZero,
                                    colZero, edgeCol, edgeCol);
        dl->AddRectFilledMultiColor(ImVec2(xCore1, yB - bandH), ImVec2(xCore1 + capW, yB), colZero,
                                    colZero, colZero, edgeCol);
        dl->AddRectFilledMultiColor(ImVec2(xCore0 - capW, yB - 3.0f), ImVec2(xCore0, yB), colZero,
                                    rimCol, rimCol, colZero);
        dl->AddRectFilled(ImVec2(xCore0, yB - 3.0f), ImVec2(xCore1, yB), rimCol);
        dl->AddRectFilledMultiColor(ImVec2(xCore1, yB - 3.0f), ImVec2(xCore1 + capW, yB), rimCol,
                                    colZero, colZero, rimCol);
    }
}

// Compact 2-Axis Cockpit Attitude Bubble (Roll + Pitch inclinometer reticle) docked neatly on
// the left minimap bezel so drivers see side-slope roll and cliff pitch together in one glance.
inline void DrawAttitudeBubble(ImDrawList* dl, const ImVec2& center, float radius, float rollDeg,
                               float pitchDeg, ImU32 accentCol, bool danger) {
    if (!dl || radius < 8.0f) return;
    // Recessed matte-carbon housing + stability rings
    dl->AddCircleFilled(center, radius + 1.5f, IM_COL32(6, 7, 9, 215), 24);
    dl->AddCircleFilled(center, radius, IM_COL32(15, 17, 20, 232), 24);
    dl->AddCircle(center, radius * 0.50f, IM_COL32(238, 236, 228, 34), 20, 1.0f);
    dl->AddCircle(center, radius * 0.80f, ScaleAlpha(accentCol, danger ? 0.55f : 0.24f), 20, 1.0f);

    // Tilting artificial horizon bar rotated by rollDeg and shifted vertically by pitchDeg
    const float rollRad = std::clamp(rollDeg, -38.0f, 38.0f) * (kPi / 180.0f);
    const float pitchNorm = std::clamp(pitchDeg / 35.0f, -0.72f, 0.72f);
    const float c = std::cos(rollRad);
    const float s = std::sin(rollRad);
    const float halfLen = radius * 0.74f;
    const float py = center.y + pitchNorm * radius * 0.65f;
    const ImVec2 h0(center.x - c * halfLen, py - s * halfLen);
    const ImVec2 h1(center.x + c * halfLen, py + s * halfLen);
    dl->AddLine(h0, h1, ScaleAlpha(accentCol, 0.82f), danger ? 1.9f : 1.4f);

    // Fixed level crosshair tick marks at 3 & 9 o'clock
    dl->AddLine(ImVec2(center.x - radius + 2.0f, center.y),
                ImVec2(center.x - radius + 5.0f, center.y), IM_COL32(238, 236, 228, 120), 1.1f);
    dl->AddLine(ImVec2(center.x + radius - 5.0f, center.y),
                ImVec2(center.x + radius - 2.0f, center.y), IM_COL32(238, 236, 228, 120), 1.1f);

    // Live 2-axis center-of-gravity bubble dot (X = roll, Y = pitch)
    const float rx = std::clamp(rollDeg / 32.0f, -0.82f, 0.82f);
    const float ry = std::clamp(pitchDeg / 32.0f, -0.82f, 0.82f);
    const float rLen = std::sqrt(rx * rx + ry * ry);
    const float scale = (rLen > 0.82f) ? (0.82f / rLen) : 1.0f;
    const ImVec2 dot(center.x + rx * scale * (radius - 3.0f),
                     center.y + ry * scale * (radius - 3.0f));
    if (danger) {
        dl->AddCircleFilled(dot, 4.6f, ScaleAlpha(accentCol, 0.34f), 12);
    }
    dl->AddCircleFilled(dot, danger ? 2.9f : 2.3f, accentCol, 12);
    dl->AddCircle(center, radius, danger ? accentCol : IM_COL32(238, 236, 228, 68), 24,
                  danger ? 1.5f : 1.0f);
}

// Compact multi-stop route progress pips (completed = solid emerald, active = pulsing diamond,
// upcoming = muted ring) rendered cleanly on the Co-Driver Cue.
inline float DrawMultiStopPips(ImDrawList* dl, const ImVec2& rightAnchor, int totalStops,
                               int activeIndex, ImU32 doneCol, ImU32 activeCol,
                               float pulseScale = 1.0f) {
    if (!dl || totalStops < 2) return 0.0f;
    const int shown = std::min(totalStops, 6);
    const float step = 9.5f;
    const float totalW = static_cast<float>(shown - 1) * step + 7.0f;
    const float startX = rightAnchor.x - totalW;
    const float y = rightAnchor.y;
    for (int i = 0; i < shown; ++i) {
        const float px = startX + 3.5f + static_cast<float>(i) * step;
        if (i < activeIndex) {
            dl->AddCircleFilled(ImVec2(px, y), 2.8f, doneCol, 10);
        } else if (i == activeIndex) {
            const float r = 4.0f * std::clamp(pulseScale, 0.80f, 1.45f);
            const ImVec2 d[4] = {ImVec2(px, y - r), ImVec2(px + r, y), ImVec2(px, y + r),
                                 ImVec2(px - r, y)};
            dl->AddConvexPolyFilled(d, 4, activeCol);
        } else {
            dl->AddCircle(ImVec2(px, y), 2.6f, IM_COL32(200, 198, 190, 115), 10, 1.1f);
        }
    }
    return totalW;
}

inline float MeasureOdometerDigitAdvance(ImFont* font, float fontSize) {
    if (!font || fontSize <= 0.0f) return 0.0f;
    float maxW = 0.0f;
    for (char ch = '0'; ch <= '9'; ++ch) {
        const char buf[2] = {ch, '\0'};
        const float w = font->CalcTextSizeA(fontSize, 40.0f, 0.0f, buf, buf + 1).x;
        if (w > maxW) maxW = w;
    }
    return maxW;
}

// Stable tabular width for numeric telemetry (prevents horizontal badge jitter as digits roll).
inline float MeasureOdometerTextWidth(ImFont* font, float fontSize, const char* text) {
    if (!font || !text || !*text || fontSize <= 0.0f) return 0.0f;
    const float digitW = MeasureOdometerDigitAdvance(font, fontSize);
    float totalW = 0.0f;
    const char* p = text;
    while (*p != '\0') {
        if (*p >= '0' && *p <= '9') {
            totalW += digitW;
            ++p;
        } else {
            const char* runStart = p;
            while (*p != '\0' && !(*p >= '0' && *p <= '9')) {
                ++p;
            }
            totalW += font->CalcTextSizeA(fontSize, 400.0f, 0.0f, runStart, p).x;
        }
    }
    return totalW;
}

// Zero-allocation clipped rolling digit wheel (from AffectUI NumberTicker).
// Draws settled runs cleanly and animates transitioning digits vertically inside per-digit clips.
inline void DrawOdometerText(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos,
                             ImU32 col, const char* text, const hud_motion::OdometerState& odo,
                             bool withShadow = false) {
    if (!dl || !font || !text || !*text || fontSize <= 0.0f) return;

    const float digitW = MeasureOdometerDigitAdvance(font, fontSize);
    size_t totalDigits = 0;
    for (const char* p = text; *p != '\0'; ++p) {
        if (*p >= '0' && *p <= '9') ++totalDigits;
    }

    const float colAlpha = static_cast<float>((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
    const ImU32 shadowBase = IM_COL32(0, 0, 0, 170);
    const float dispX = ImGui::GetIO().DisplaySize.x;
    const float dispY = ImGui::GetIO().DisplaySize.y;
    const float travel = fontSize * 1.08f;

    float cx = pos.x;
    size_t digitIdx = 0;
    const char* p = text;
    while (*p != '\0') {
        if (*p >= '0' && *p <= '9') {
            const int rtlSlot = static_cast<int>(totalDigits - 1 - digitIdx);
            ++digitIdx;

            bool rolling = false;
            hud_motion::OdometerState::DigitCell cell{};
            if (rtlSlot >= 0 && static_cast<size_t>(rtlSlot) < odo.digitCount &&
                static_cast<size_t>(rtlSlot) < hud_motion::OdometerState::kMaxDigits) {
                cell = odo.digits[rtlSlot];
                rolling = (cell.progress < 0.999f);
            }

            if (!rolling) {
                const char buf[2] = {*p, '\0'};
                const float gw = font->CalcTextSizeA(fontSize, 40.0f, 0.0f, buf, buf + 1).x;
                const float gx = cx + (digitW - gw) * 0.5f;
                if (withShadow) {
                    dl->AddText(font, fontSize, ImVec2(gx + 1.0f, pos.y + 1.0f),
                                ScaleAlpha(shadowBase, colAlpha), buf, buf + 1);
                }
                dl->AddText(font, fontSize, ImVec2(gx, pos.y), col, buf, buf + 1);
            } else {
                const float ease = hud_motion::EaseOutQuart(cell.progress);
                const float dir = (cell.dir < 0) ? -1.0f : 1.0f;
                const float clipX0 = std::max(0.0f, cx - 1.5f);
                const float clipX1 =
                    std::min((dispX > 0.0f) ? dispX : 10000.0f, cx + digitW + 2.5f);
                const float clipY0 = std::max(0.0f, pos.y - 1.0f);
                const float clipY1 =
                    std::min((dispY > 0.0f) ? dispY : 10000.0f, pos.y + fontSize + 1.0f);
                if (clipX1 > clipX0 && clipY1 > clipY0) {
                    const ImVec4 fineClip(clipX0, clipY0, clipX1, clipY1);
                    dl->PushClipRect(ImVec2(clipX0, clipY0), ImVec2(clipX1, clipY1), true);
                    if (cell.prevChar >= '0' && cell.prevChar <= '9' && ease < 0.96f) {
                        const char prevBuf[2] = {cell.prevChar, '\0'};
                        const float pw =
                            font->CalcTextSizeA(fontSize, 40.0f, 0.0f, prevBuf, prevBuf + 1).x;
                        const float px = cx + (digitW - pw) * 0.5f;
                        const float py = pos.y - dir * ease * travel;
                        const float pa = 1.0f - ease;
                        if (withShadow) {
                            dl->AddText(font, fontSize, ImVec2(px + 1.0f, py + 1.0f),
                                        ScaleAlpha(shadowBase, colAlpha * pa), prevBuf,
                                        prevBuf + 1, 0.0f, &fineClip);
                        }
                        dl->AddText(font, fontSize, ImVec2(px, py), ScaleAlpha(col, pa), prevBuf,
                                    prevBuf + 1, 0.0f, &fineClip);
                    }
                    if (ease > 0.04f) {
                        const char curBuf[2] = {cell.curChar, '\0'};
                        const float cw =
                            font->CalcTextSizeA(fontSize, 40.0f, 0.0f, curBuf, curBuf + 1).x;
                        const float gx = cx + (digitW - cw) * 0.5f;
                        const float gy = pos.y + dir * (1.0f - ease) * travel;
                        if (withShadow) {
                            dl->AddText(font, fontSize, ImVec2(gx + 1.0f, gy + 1.0f),
                                        ScaleAlpha(shadowBase, colAlpha * ease), curBuf,
                                        curBuf + 1, 0.0f, &fineClip);
                        }
                        dl->AddText(font, fontSize, ImVec2(gx, gy), ScaleAlpha(col, ease), curBuf,
                                    curBuf + 1, 0.0f, &fineClip);
                    }
                    dl->PopClipRect();
                }
            }
            cx += digitW;
            ++p;
        } else {
            const char* runStart = p;
            while (*p != '\0' && !(*p >= '0' && *p <= '9')) {
                ++p;
            }
            const float rw = font->CalcTextSizeA(fontSize, 400.0f, 0.0f, runStart, p).x;
            if (withShadow) {
                dl->AddText(font, fontSize, ImVec2(cx + 1.0f, pos.y + 1.0f),
                            ScaleAlpha(shadowBase, colAlpha), runStart, p);
            }
            dl->AddText(font, fontSize, ImVec2(cx, pos.y), col, runStart, p);
            cx += rw;
        }
    }
}

// Angled 3-band metallic glint sweeping cleanly inside a clipped panel bounds [pmin, pmax].
inline void DrawShimmerSweep(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax, float t,
                             ImU32 col, float peakAlpha = 0.22f) {
    if (!dl || t <= 0.0f || t >= 1.0f) return;
    const float w = pmax.x - pmin.x;
    const float h = pmax.y - pmin.y;
    if (w <= 8.0f || h <= 4.0f) return;

    const float env = std::sin(std::clamp(t, 0.0f, 1.0f) * kPi);
    const float aBase = std::clamp(peakAlpha * env, 0.0f, 0.85f);
    if (aBase <= 0.005f) return;

    const float minX = pmin.x + 2.0f;
    const float maxX = pmax.x - 2.0f;
    if (maxX <= minX) return;

    const float skew = std::min(22.0f, h * 0.45f);
    const float cx = (pmin.x + 12.0f) + std::max(0.0f, w - 24.0f) * t;

    dl->PushClipRect(pmin, pmax, true);
    auto drawBand = [&](float halfW, float weight) {
        const float b0x = std::clamp(cx - halfW - skew * 0.5f, minX, maxX);
        const float t0x = std::clamp(cx - halfW + skew * 0.5f, minX, maxX);
        const float t1x = std::clamp(cx + halfW + skew * 0.5f, minX, maxX);
        const float b1x = std::clamp(cx + halfW - skew * 0.5f, minX, maxX);
        const ImVec2 quad[4] = {
            ImVec2(b0x, pmax.y),
            ImVec2(t0x, pmin.y),
            ImVec2(t1x, pmin.y),
            ImVec2(b1x, pmax.y),
        };
        dl->AddConvexPolyFilled(quad, 4, ScaleAlpha(col, aBase * weight));
    };
    drawBand(28.0f, 0.35f);
    drawBand(14.0f, 0.68f);
    drawBand(5.5f, 1.00f);
    dl->PopClipRect();
}

// Expanding concentric radar lock-on ring + 4 inward cardinal ticks around active route Stop #1.
inline void DrawStopLockRipple(ImDrawList* dl, const ImVec2& center, float baseRadius, float t,
                               ImU32 col, const ImVec2& displaySize) {
    if (!dl || t <= 0.0f || t >= 1.0f || baseRadius < 4.0f) return;
    const float e = hud_motion::EaseOutCubic(t);
    const float fade = (1.0f - t) * (1.0f - t);
    if (fade <= 0.01f) return;

    const float r = baseRadius + 2.0f + e * 13.0f;
    const float outerR = r + 2.5f;
    if (center.x - outerR < 1.0f || center.x + outerR > displaySize.x - 1.0f ||
        center.y - outerR < 1.0f || center.y + outerR > displaySize.y - 1.0f) {
        return;
    }

    dl->AddCircle(center, r, ScaleAlpha(col, 0.72f * fade), 24, 1.8f);
    const float rIn = std::max(baseRadius * 0.5f, r - 3.5f);
    const float dirs[4][2] = {{1.0f, 0.0f}, {-1.0f, 0.0f}, {0.0f, 1.0f}, {0.0f, -1.0f}};
    const ImU32 tickCol = ScaleAlpha(col, 0.85f * fade);
    for (int i = 0; i < 4; ++i) {
        const ImVec2 a(center.x + dirs[i][0] * outerR, center.y + dirs[i][1] * outerR);
        const ImVec2 b(center.x + dirs[i][0] * rIn, center.y + dirs[i][1] * rIn);
        dl->AddLine(a, b, tickCol, 1.6f);
    }
}

}  // namespace ui_art

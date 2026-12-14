// SPDX-License-Identifier: MIT
#include "ui.h"
#include "hud_motion.h"
#include "ui_art.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <set>
#include <unordered_map>
#include <vector>

namespace {

using ui_art::CargoVisualKind;
using ui_art::ChamferSpec;
using ui_art::ClassifyCargoVisual;
using ui_art::DrawArcStroke;
using ui_art::DrawAtlasSprite;
using ui_art::DrawAtlasSpriteRotated;
using ui_art::DrawAttitudeBubble;
using ui_art::DrawCargoSprite;
using ui_art::DrawChamferedPanel;
using ui_art::DrawDirectionalTipHalo;
using ui_art::DrawIconFuelDrop;
using ui_art::DrawIconLock;
using ui_art::DrawIconTowTruck;
using ui_art::DrawIconWarehouse;
using ui_art::DrawMiniTruckCab;
using ui_art::DrawMultiStopPips;
using ui_art::DrawOdometerText;
using ui_art::DrawSegmentedProgressBar;
using ui_art::DrawShimmerSweep;
using ui_art::DrawSkewedRibbon;
using ui_art::DrawSlotDots;
using ui_art::DrawStopLockRipple;
using ui_art::HudSprite;
using ui_art::MeasureOdometerTextWidth;
using ui_art::PanelMaterial;
using ui_art::ScaleAlpha;
using ui_art::kPi;
using ui_art::kTwoPi;

// SnowRunner "Field-Instrument" palette: warm matte carbon, bone ink, mission gold, tactical sage.
constexpr ImU32 kColGlassTint = IM_COL32(15, 16, 18, 174);
constexpr ImU32 kColGlassTintSolid = IM_COL32(16, 17, 19, 222);
constexpr ImU32 kColGlassModal = IM_COL32(14, 15, 17, 238);
constexpr ImU32 kColBgRecessed = IM_COL32(10, 11, 13, 228);
constexpr ImU32 kColBgPill = IM_COL32(25, 26, 29, 220);
constexpr ImU32 kColBorder = IM_COL32(238, 236, 228, 30);
constexpr ImU32 kColBorderStrong = IM_COL32(238, 236, 228, 62);
constexpr ImU32 kColDivider = IM_COL32(238, 236, 228, 18);

constexpr ImU32 kColTextPrimary = IM_COL32(244, 242, 236, 255);
constexpr ImU32 kColTextSecondary = IM_COL32(190, 188, 180, 244);
constexpr ImU32 kColTextMuted = IM_COL32(134, 133, 128, 228);

constexpr ImU32 kColAmber = IM_COL32(236, 184, 52, 255);
constexpr ImU32 kColEmerald = IM_COL32(104, 204, 144, 255);
constexpr ImU32 kColCyan = IM_COL32(124, 190, 224, 255);
constexpr ImU32 kColSlateBlue = IM_COL32(132, 176, 218, 255);
constexpr ImU32 kColWarn = IM_COL32(235, 122, 46, 255);
constexpr ImU32 kColDanger = IM_COL32(224, 72, 64, 255);
constexpr ImU32 kColViolet = IM_COL32(218, 166, 82, 255);  // weathered brass (unlocks)
constexpr ImU32 kColFuelYellow = IM_COL32(234, 196, 68, 255);

bool HasType(const Zone& z, const char* type) {
    if (z.typeMask != 0 && type) {
        if (std::strcmp(type, "pickup") == 0) return (z.typeMask & kZoneBitPickup) != 0;
        if (std::strcmp(type, "pickup_manual") == 0) return (z.typeMask & kZoneBitPickupManual) != 0;
        if (std::strcmp(type, "dropoff") == 0) return (z.typeMask & kZoneBitDropoff) != 0;
        if (std::strcmp(type, "objective") == 0) return (z.typeMask & kZoneBitObjective) != 0;
        if (std::strcmp(type, "objective_cargo") == 0)
            return (z.typeMask & kZoneBitObjectiveCargo) != 0;
        if (std::strcmp(type, "garage") == 0) return (z.typeMask & kZoneBitGarage) != 0;
        if (std::strcmp(type, "garage_exit") == 0) return (z.typeMask & kZoneBitGarageExit) != 0;
        if (std::strcmp(type, "fuel") == 0) return (z.typeMask & kZoneBitFuel) != 0;
        if (std::strcmp(type, "refuel") == 0) return (z.typeMask & kZoneBitRefuel) != 0;
        if (std::strcmp(type, "trailer") == 0) return (z.typeMask & kZoneBitTrailer) != 0;
        if (std::strcmp(type, "watchpoint") == 0) return (z.typeMask & kZoneBitWatchpoint) != 0;
        if (std::strcmp(type, "upgrade") == 0) return (z.typeMask & kZoneBitUpgrade) != 0;
        if (std::strcmp(type, "gateway") == 0) return (z.typeMask & kZoneBitGateway) != 0;
        if (std::strcmp(type, "gateway_winch") == 0)
            return (z.typeMask & kZoneBitGatewayWinch) != 0;
    }
    return std::find(z.types.begin(), z.types.end(), type) != z.types.end();
}

std::string Shorten(const std::string& value, size_t limit) {
    return ShortenUtf8(value, limit);
}

std::string FitText(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (text.empty() || maxWidth <= 4.0f || !font) return {};
    if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, text.c_str()).x <= maxWidth) return text;
    const char* ell = "...";
    const float ellW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, ell).x;
    if (ellW >= maxWidth) return {};
    // Collect valid UTF-8 codepoint boundary offsets so binary search never splits a multi-byte glyph.
    std::vector<size_t> bounds;
    bounds.reserve(text.size() + 1);
    bounds.push_back(0);
    size_t pos = 0;
    while (pos < text.size()) {
        const size_t next = Utf8SafePrefixBytes(text, pos + 1);
        if (next > pos) {
            pos = next;
        } else {
            // Advance across the multi-byte sequence starting at pos.
            const unsigned char c = static_cast<unsigned char>(text[pos]);
            size_t step = 1;
            if ((c & 0xE0) == 0xC0) step = 2;
            else if ((c & 0xF0) == 0xE0) step = 3;
            else if ((c & 0xF8) == 0xF0) step = 4;
            if (pos + step > text.size()) break;
            const size_t verified = Utf8SafePrefixBytes(text, pos + step);
            if (verified <= pos) break;
            pos = verified;
        }
        bounds.push_back(pos);
    }
    size_t lo = 0;
    size_t hi = bounds.size() - 1;
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        const std::string cand = text.substr(0, bounds[mid]);
        if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, cand.c_str()).x + ellW <= maxWidth) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return bounds[lo] == 0 ? std::string{} : (text.substr(0, bounds[lo]) + ell);
}

std::string FormatDist(float meters, bool metric) {
    char buf[32];
    const float m = std::max(0.0f, meters);
    if (metric) {
        if (m < 950.0f) std::snprintf(buf, sizeof(buf), "%.0f m", m);
        else std::snprintf(buf, sizeof(buf), "%.1f km", m / 1000.0f);
    } else {
        const float ft = m * 3.28084f;
        if (ft < 1000.0f) std::snprintf(buf, sizeof(buf), "%.0f ft", ft);
        else std::snprintf(buf, sizeof(buf), "%.1f mi", m * 0.000621371f);
    }
    return buf;
}

std::string FormatDistCompact(float meters, bool metric) {
    char buf[24];
    const float m = std::max(0.0f, meters);
    if (metric) {
        if (m < 950.0f) std::snprintf(buf, sizeof(buf), "%.0fm", m);
        else std::snprintf(buf, sizeof(buf), "%.1fk", m / 1000.0f);
    } else {
        const float ft = m * 3.28084f;
        if (ft < 1000.0f) std::snprintf(buf, sizeof(buf), "%.0fft", ft);
        else std::snprintf(buf, sizeof(buf), "%.1fmi", m * 0.000621371f);
    }
    return buf;
}

std::string FormatSpeed(float kmh, bool metric) {
    char buf[24];
    if (metric) std::snprintf(buf, sizeof(buf), "%.0f km/h", kmh);
    else std::snprintf(buf, sizeof(buf), "%.0f mph", kmh * 0.621371f);
    return buf;
}

std::string FormatSlotsTag(int totalSlots, bool hasLogs) {
    if (totalSlots <= 0 && !hasLogs) return {};
    if (totalSlots > 0 && hasLogs) return std::to_string(totalSlots) + "S+LOG";
    if (hasLogs) return "LOG";
    return std::to_string(totalSlots) + "s";
}

void DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, ImU32 col,
                    const char* text) {
    if (!text || !*text) return;
    const float alphaScale = ((col >> IM_COL32_A_SHIFT) & 0xFF) * (1.0f / 255.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + 1.2f, pos.y + 1.8f),
                ScaleAlpha(IM_COL32(4, 6, 10, 185), alphaScale), text);
    dl->AddText(font, fontSize, ImVec2(pos.x + 0.6f, pos.y + 0.8f),
                ScaleAlpha(IM_COL32(0, 0, 0, 235), alphaScale), text);
    dl->AddText(font, fontSize, pos, col, text);
}

void DrawHairline(ImDrawList* dl, float x0, float x1, float y, float alpha = 1.0f) {
    dl->AddLine(ImVec2(x0, y), ImVec2(x1, y), ScaleAlpha(kColDivider, alpha), 1.0f);
}

ImVec2 DrawBadge(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, const char* text,
                 ImU32 bg, ImU32 fg, ImU32 border = kColBorder) {
    const ImVec2 ts = font->CalcTextSizeA(fontSize, 400.0f, 0.0f, text);
    const float padX = 5.5f;
    const float padY = 1.5f;
    const ImVec2 bmax(pos.x + ts.x + padX * 2.0f, pos.y + ts.y + padY * 2.0f);
    dl->AddRectFilled(pos, bmax, bg, 2.5f);
    if (border != 0) dl->AddRect(pos, bmax, border, 2.5f, 0, 1.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + padX, pos.y + padY), fg, text);
    return ImVec2(bmax.x - pos.x, bmax.y - pos.y);
}

void DrawIconPortal(ImDrawList* dl, const ImVec2& c, float r, ImU32 col, ImTextureID atlasTex = 0) {
    if (atlasTex) {
        const float hs = r * 1.55f;
        const float a = ((col >> IM_COL32_A_SHIFT) & 0xFF) / 255.0f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::GatewayPortal, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs), ScaleAlpha(IM_COL32(255, 255, 255, 255), a));
        return;
    }
    dl->PathArcTo(ImVec2(c.x, c.y - r * 0.1f), r * 0.78f, kPi, kTwoPi, 10);
    dl->PathLineTo(ImVec2(c.x + r * 0.78f, c.y + r * 0.88f));
    dl->PathStroke(col, 0, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.78f, c.y - r * 0.1f),
                ImVec2(c.x - r * 0.78f, c.y + r * 0.88f), col, 1.5f);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.88f), ImVec2(c.x, c.y + r * 0.05f), col, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
    dl->AddLine(ImVec2(c.x + r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
}

void DrawIconCheck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col, ImTextureID atlasTex = 0) {
    if (atlasTex) {
        const float hs = r * 1.35f;
        DrawAtlasSprite(dl, atlasTex, HudSprite::CheckSeal, ImVec2(c.x - hs, c.y - hs),
                        ImVec2(c.x + hs, c.y + hs), col);
        return;
    }
    dl->AddCircleFilled(c, r * 0.92f, IM_COL32(8, 11, 16, 175), 14);
    dl->AddCircle(c, r * 0.92f, ScaleAlpha(col, 0.55f), 14, 1.3f);
    const ImVec2 pts[3] = {
        ImVec2(c.x - r * 0.44f, c.y + r * 0.04f),
        ImVec2(c.x - r * 0.10f, c.y + r * 0.38f),
        ImVec2(c.x + r * 0.48f, c.y - r * 0.32f),
    };
    dl->AddPolyline(pts, 3, col, 0, 1.8f);
}

void DrawBearingArrow(ImDrawList* dl, const ImVec2& center, float radius, float relAngleRad,
                      ImU32 color) {
    const ImVec2 dir(std::sin(relAngleRad), -std::cos(relAngleRad));
    const ImVec2 right(-dir.y, dir.x);
    const ImVec2 tip(center.x + dir.x * radius, center.y + dir.y * radius);
    const ImVec2 left(center.x - dir.x * (radius * 0.7f) + right.x * (radius * 0.72f),
                      center.y - dir.y * (radius * 0.7f) + right.y * (radius * 0.72f));
    const ImVec2 tail(center.x - dir.x * (radius * 0.35f),
                      center.y - dir.y * (radius * 0.35f));
    const ImVec2 rpt(center.x - dir.x * (radius * 0.7f) - right.x * (radius * 0.72f),
                     center.y - dir.y * (radius * 0.7f) - right.y * (radius * 0.72f));
    const ImVec2 pts[4] = {tip, left, tail, rpt};
    dl->AddConvexPolyFilled(pts, 4, color);
    dl->AddPolyline(pts, 4, IM_COL32(0, 0, 0, 200), ImDrawFlags_Closed, 1.0f);
}

// --- Minimap polygon clipper & textured disc drawer ---

template <typename EvalFn>
void ClipPolygonHalfPlane(const std::vector<HudMapVertScratch>& in,
                          std::vector<HudMapVertScratch>& out, EvalFn&& eval) {
    out.clear();
    if (in.empty()) return;
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        const HudMapVertScratch& a = in[i];
        const HudMapVertScratch& b = in[(i + 1) % n];
        const float fa = eval(a.u, a.v);
        const float fb = eval(b.u, b.v);
        const bool ina = fa >= 0.0f;
        const bool inb = fb >= 0.0f;
        if (ina && inb) {
            out.push_back(b);
        } else if (ina && !inb) {
            const float t = fa / (fa - fb);
            out.push_back(HudMapVertScratch{a.x + t * (b.x - a.x), a.y + t * (b.y - a.y),
                                            a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)});
        } else if (!ina && inb) {
            const float t = fa / (fa - fb);
            out.push_back(HudMapVertScratch{a.x + t * (b.x - a.x), a.y + t * (b.y - a.y),
                                            a.u + t * (b.u - a.u), a.v + t * (b.v - a.v)});
            out.push_back(b);
        }
    }
}

void DrawTexturedMapPoly(ImDrawList* dl, ImTextureID texture, const ImVec2& center, float half,
                         bool circular, float mapPx, float mapPz, float c, float s, float mpp,
                         float mirrorX, float mapX, float mapZ, ImU32 tint,
                         HudRuntimeState::FrameScratch& scratch) {
    if (!texture || mapX <= 0.0f || mapZ <= 0.0f || (tint & IM_COL32_A_MASK) == 0) return;

    const float hx = mapX * 0.5f;
    const float hz = mapZ * 0.5f;
    auto screenToUv = [&](float px, float py) -> ImVec2 {
        const float sx = px - center.x;
        const float sy = py - center.y;
        const float rx = (sx * mpp) / mirrorX;
        const float ry = sy * mpp;
        const float dx = c * rx - s * ry;
        const float dz = s * rx + c * ry;
        const float wx = mapPx + dx;
        const float wz = mapPz + dz;
        return ImVec2((wx + hx) / mapX, (wz + hz) / mapZ);
    };

    auto& poly = scratch.mapPolyA;
    auto& tmp = scratch.mapPolyB;
    poly.clear();
    if (circular) {
        constexpr int kSegs = 72;
        if (poly.capacity() < kSegs) poly.reserve(kSegs);
        const float r = std::max(4.0f, half - 1.0f);
        for (int i = 0; i < kSegs; ++i) {
            const float a = (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSegs);
            const float px = center.x + std::cos(a) * r;
            const float py = center.y + std::sin(a) * r;
            const ImVec2 uv = screenToUv(px, py);
            poly.push_back(HudMapVertScratch{px, py, uv.x, uv.y});
        }
    } else {
        const ImVec2 corners[4] = {
            ImVec2(center.x - half, center.y - half),
            ImVec2(center.x + half, center.y - half),
            ImVec2(center.x + half, center.y + half),
            ImVec2(center.x - half, center.y + half),
        };
        for (const ImVec2& p : corners) {
            const ImVec2 uv = screenToUv(p.x, p.y);
            poly.push_back(HudMapVertScratch{p.x, p.y, uv.x, uv.y});
        }
    }

    ClipPolygonHalfPlane(poly, tmp, [](float u, float) { return u; });
    ClipPolygonHalfPlane(tmp, poly, [](float u, float) { return 1.0f - u; });
    ClipPolygonHalfPlane(poly, tmp, [](float, float v) { return v; });
    ClipPolygonHalfPlane(tmp, poly, [](float, float v) { return 1.0f - v; });

    if (poly.size() < 3) return;

    const int n = static_cast<int>(poly.size());
    const bool pushTex = (texture != dl->_CmdHeader.TextureId);
    if (pushTex) dl->PushTextureID(texture);

    dl->PrimReserve((n - 2) * 3, n);
    const ImDrawIdx baseIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    for (int i = 0; i < n; ++i) {
        dl->PrimWriteVtx(ImVec2(poly[i].x, poly[i].y), ImVec2(poly[i].u, poly[i].v), tint);
    }
    for (int i = 1; i + 1 < n; ++i) {
        dl->PrimWriteIdx(baseIdx);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i + 1));
    }

    if (pushTex) dl->PopTextureID();
}

enum class MarkerShape { TriangleUp, TriangleDown, Diamond, Square, Circle, Ring, Star, Flag };

void DrawShape(ImDrawList* dl, const ImVec2& p, float r, ImU32 color, MarkerShape shape) {
    const ImU32 outline = IM_COL32(6, 10, 14, 230);
    switch (shape) {
        case MarkerShape::TriangleUp: {
            const ImVec2 a(p.x, p.y - r);
            const ImVec2 b(p.x - r * 0.95f, p.y + r * 0.75f);
            const ImVec2 c(p.x + r * 0.95f, p.y + r * 0.75f);
            dl->AddTriangleFilled(a, b, c, color);
            dl->AddTriangle(a, b, c, outline, 1.3f);
            break;
        }
        case MarkerShape::TriangleDown: {
            const ImVec2 a(p.x, p.y + r);
            const ImVec2 b(p.x - r * 0.95f, p.y - r * 0.75f);
            const ImVec2 c(p.x + r * 0.95f, p.y - r * 0.75f);
            dl->AddTriangleFilled(a, b, c, color);
            dl->AddTriangle(a, b, c, outline, 1.3f);
            break;
        }
        case MarkerShape::Diamond: {
            const ImVec2 pts[4] = {ImVec2(p.x, p.y - r), ImVec2(p.x + r, p.y),
                                   ImVec2(p.x, p.y + r), ImVec2(p.x - r, p.y)};
            dl->AddConvexPolyFilled(pts, 4, color);
            dl->AddPolyline(pts, 4, outline, ImDrawFlags_Closed, 1.3f);
            break;
        }
        case MarkerShape::Square: {
            const ImVec2 a(p.x - r, p.y - r);
            const ImVec2 b(p.x + r, p.y + r);
            dl->AddRectFilled(a, b, color, 1.5f);
            dl->AddRect(a, b, outline, 1.5f, 0, 1.3f);
            break;
        }
        case MarkerShape::Circle: {
            dl->AddCircleFilled(p, r, color, 14);
            dl->AddCircle(p, r, outline, 14, 1.3f);
            break;
        }
        case MarkerShape::Ring: {
            dl->AddCircleFilled(p, r, IM_COL32(8, 12, 16, 170), 14);
            dl->AddCircle(p, r, color, 14, 2.0f);
            break;
        }
        case MarkerShape::Star: {
            ImVec2 outer[5];
            ImVec2 inner[5];
            constexpr float kStart = -kPi * 0.5f;
            constexpr float kStep = kTwoPi / 5.0f;
            const float ro = r * 1.25f;
            const float ri = r * 0.52f;
            for (int i = 0; i < 5; ++i) {
                const float ao = kStart + kStep * static_cast<float>(i);
                const float ai = ao + kStep * 0.5f;
                outer[i] = ImVec2(p.x + std::cos(ao) * ro, p.y + std::sin(ao) * ro);
                inner[i] = ImVec2(p.x + std::cos(ai) * ri, p.y + std::sin(ai) * ri);
            }
            dl->AddConvexPolyFilled(inner, 5, color);
            for (int i = 0; i < 5; ++i) {
                const ImVec2 prevIn = inner[(i + 4) % 5];
                dl->AddTriangleFilled(outer[i], inner[i], prevIn, color);
                dl->AddLine(prevIn, outer[i], outline, 1.15f);
                dl->AddLine(outer[i], inner[i], outline, 1.15f);
            }
            break;
        }
        case MarkerShape::Flag: {
            const ImVec2 poleTop(p.x - r * 0.45f, p.y - r);
            const ImVec2 poleBottom(p.x - r * 0.45f, p.y + r);
            dl->AddLine(poleBottom, poleTop, IM_COL32(235, 240, 245, 240), 1.6f);
            dl->AddTriangleFilled(poleTop, ImVec2(p.x + r * 0.95f, p.y - r * 0.35f),
                                  ImVec2(p.x - r * 0.45f, p.y + r * 0.15f), color);
            break;
        }
    }
}

ImU32 MinimapGlyphColor(MinimapZoneGlyph glyph) {
    switch (glyph) {
        case MinimapZoneGlyph::Fuel:         return kColFuelYellow;
        case MinimapZoneGlyph::Garage:       return IM_COL32(82, 162, 255, 245);
        case MinimapZoneGlyph::TrailerStore: return IM_COL32(94, 214, 208, 245);
        case MinimapZoneGlyph::Gateway:      return IM_COL32(210, 222, 236, 245);
        case MinimapZoneGlyph::Warehouse:    return IM_COL32(52, 214, 146, 245);
        case MinimapZoneGlyph::CraftYard:    return IM_COL32(146, 152, 255, 245);
        case MinimapZoneGlyph::Watchtower:   return IM_COL32(68, 216, 255, 245);
        case MinimapZoneGlyph::Upgrade:      return IM_COL32(196, 134, 255, 245);
        case MinimapZoneGlyph::Dropoff:      return IM_COL32(255, 146, 56, 235);
        case MinimapZoneGlyph::Objective:    return IM_COL32(255, 102, 152, 235);
        case MinimapZoneGlyph::GarageExit:   return IM_COL32(82, 128, 214, 210);
        case MinimapZoneGlyph::None:         return 0;
    }
    return 0;
}

// Draws a zoom-stable, high-contrast minimap landmark badge with an unmistakable pictorial glyph.
// Facilities (Garage, Warehouse, CraftYard, TrailerStore) use rounded square plates;
// field landmarks (Fuel, Gateway, Watchtower, Upgrade) use circular plates;
// ambient zones stay compact geometric dots so they never compete with essential landmarks.
void DrawMinimapZoneIcon(ImDrawList* dl, const ImVec2& p, float r, MinimapZoneGlyph glyph,
                         float alpha) {
    const ImU32 rawCol = MinimapGlyphColor(glyph);
    if (rawCol == 0 || alpha <= 0.02f) return;
    const ImU32 col = ScaleAlpha(rawCol, alpha);
    const ImU32 bg = ScaleAlpha(IM_COL32(10, 14, 19, 234), alpha);
    const ImU32 halo = ScaleAlpha(IM_COL32(4, 6, 10, 195), alpha);

    auto drawSquarePlate = [&]() {
        const float hs = r * 0.96f;
        const float rnd = std::max(2.0f, r * 0.34f);
        dl->AddRectFilled(ImVec2(p.x - hs - 1.0f, p.y - hs - 1.0f),
                          ImVec2(p.x + hs + 1.0f, p.y + hs + 1.0f), halo, rnd + 0.8f);
        dl->AddRectFilled(ImVec2(p.x - hs, p.y - hs), ImVec2(p.x + hs, p.y + hs), bg, rnd);
        dl->AddRect(ImVec2(p.x - hs, p.y - hs), ImVec2(p.x + hs, p.y + hs), col, rnd, 0, 1.55f);
    };
    auto drawCirclePlate = [&]() {
        dl->AddCircleFilled(p, r + 1.1f, halo, 18);
        dl->AddCircleFilled(p, r, bg, 18);
        dl->AddCircle(p, r, col, 18, 1.55f);
    };

    switch (glyph) {
        case MinimapZoneGlyph::Fuel: {
            drawCirclePlate();
            DrawIconFuelDrop(dl, ImVec2(p.x, p.y + r * 0.04f), r * 0.62f, col);
            break;
        }
        case MinimapZoneGlyph::Garage: {
            drawSquarePlate();
            // Peaked garage roof + bay doorway silhouette
            const ImVec2 roof[3] = {
                ImVec2(p.x - r * 0.56f, p.y - r * 0.04f),
                ImVec2(p.x, p.y - r * 0.56f),
                ImVec2(p.x + r * 0.56f, p.y - r * 0.04f),
            };
            dl->AddPolyline(roof, 3, col, 0, 1.65f);
            dl->AddRectFilled(ImVec2(p.x - r * 0.40f, p.y - r * 0.04f),
                              ImVec2(p.x + r * 0.40f, p.y + r * 0.52f), col, 0.8f);
            dl->AddRectFilled(ImVec2(p.x - r * 0.19f, p.y + r * 0.14f),
                              ImVec2(p.x + r * 0.19f, p.y + r * 0.52f), bg, 0.5f);
            break;
        }
        case MinimapZoneGlyph::TrailerStore: {
            drawSquarePlate();
            // Flatbed trailer deck + hitch tongue + dual wheels
            dl->AddRectFilled(ImVec2(p.x - r * 0.54f, p.y - r * 0.24f),
                              ImVec2(p.x + r * 0.34f, p.y + r * 0.14f), col, 0.8f);
            dl->AddLine(ImVec2(p.x + r * 0.32f, p.y + r * 0.06f),
                        ImVec2(p.x + r * 0.60f, p.y + r * 0.06f), col, 1.5f);
            dl->AddCircleFilled(ImVec2(p.x - r * 0.26f, p.y + r * 0.34f), r * 0.19f, col, 10);
            dl->AddCircleFilled(ImVec2(p.x + r * 0.12f, p.y + r * 0.34f), r * 0.19f, col, 10);
            break;
        }
        case MinimapZoneGlyph::Gateway: {
            drawCirclePlate();
            // Crisp double-chevron map transition portal (>>)
            const float dx = r * 0.24f;
            const float dy = r * 0.38f;
            for (float ox : {-dx * 0.72f, dx * 0.68f}) {
                const ImVec2 chev[3] = {
                    ImVec2(p.x + ox - dx * 0.65f, p.y - dy),
                    ImVec2(p.x + ox + dx * 0.55f, p.y),
                    ImVec2(p.x + ox - dx * 0.65f, p.y + dy),
                };
                dl->AddPolyline(chev, 3, col, 0, 1.55f);
            }
            break;
        }
        case MinimapZoneGlyph::Warehouse: {
            drawSquarePlate();
            // Cargo crate box with horizontal plank groove
            const ImVec2 c0(p.x - r * 0.46f, p.y - r * 0.44f);
            const ImVec2 c1(p.x + r * 0.46f, p.y + r * 0.44f);
            dl->AddRectFilled(c0, c1, col, 1.0f);
            dl->AddLine(ImVec2(c0.x + 1.0f, p.y), ImVec2(c1.x - 1.0f, p.y), bg, 1.35f);
            dl->AddLine(ImVec2(p.x, c0.y + 1.0f), ImVec2(p.x, p.y), bg, 1.25f);
            break;
        }
        case MinimapZoneGlyph::CraftYard: {
            drawSquarePlate();
            // Interlocking craft diamond + emerald center spark
            const ImVec2 pts[4] = {
                ImVec2(p.x, p.y - r * 0.54f),
                ImVec2(p.x + r * 0.54f, p.y),
                ImVec2(p.x, p.y + r * 0.54f),
                ImVec2(p.x - r * 0.54f, p.y),
            };
            dl->AddConvexPolyFilled(pts, 4, col);
            dl->AddCircleFilled(p, r * 0.20f, ScaleAlpha(kColEmerald, alpha), 10);
            break;
        }
        case MinimapZoneGlyph::Watchtower: {
            drawCirclePlate();
            // Tapered lookout tower tripod + glowing apex eye
            const ImVec2 top(p.x, p.y - r * 0.42f);
            dl->AddLine(ImVec2(p.x - r * 0.42f, p.y + r * 0.48f), top, col, 1.55f);
            dl->AddLine(ImVec2(p.x + r * 0.42f, p.y + r * 0.48f), top, col, 1.55f);
            dl->AddLine(ImVec2(p.x - r * 0.26f, p.y + r * 0.14f),
                        ImVec2(p.x + r * 0.26f, p.y + r * 0.14f), col, 1.35f);
            dl->AddCircleFilled(top, r * 0.20f, col, 10);
            break;
        }
        case MinimapZoneGlyph::Upgrade: {
            drawCirclePlate();
            DrawShape(dl, p, r * 0.56f, col, MarkerShape::Star);
            break;
        }
        case MinimapZoneGlyph::Dropoff:
            DrawShape(dl, p, r, col, MarkerShape::TriangleDown);
            break;
        case MinimapZoneGlyph::Objective:
            DrawShape(dl, p, r, col, MarkerShape::Diamond);
            break;
        case MinimapZoneGlyph::GarageExit:
            DrawShape(dl, p, r * 0.90f, col, MarkerShape::Square);
            break;
        case MinimapZoneGlyph::None:
            break;
    }
}

void DrawDashedClippedLine(ImDrawList* dl, const ImVec2& a, const ImVec2& b, const ImVec2& center,
                           float maxR, bool circular, ImU32 color, float thickness, float dashLen,
                           float gapLen) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float segLen = std::hypot(dx, dy);
    if (segLen < 4.0f || maxR <= 4.0f) return;

    float t0 = 0.0f;
    float t1 = 1.0f;
    if (circular) {
        const float fx = a.x - center.x;
        const float fy = a.y - center.y;
        const float A = dx * dx + dy * dy;
        const float B = 2.0f * (fx * dx + fy * dy);
        const float C = fx * fx + fy * fy - maxR * maxR;
        const float disc = B * B - 4.0f * A * C;
        if (disc <= 0.0f || A < 1e-6f) return;
        const float sq = std::sqrt(disc);
        t0 = std::max(0.0f, (-B - sq) / (2.0f * A));
        t1 = std::min(1.0f, (-B + sq) / (2.0f * A));
    } else {
        auto clipAxis = [&](float p0, float d, float minB, float maxB) -> bool {
            if (std::fabs(d) < 1e-6f) return p0 >= minB && p0 <= maxB;
            float u0 = (minB - p0) / d;
            float u1 = (maxB - p0) / d;
            if (u0 > u1) std::swap(u0, u1);
            t0 = std::max(t0, u0);
            t1 = std::min(t1, u1);
            return t0 <= t1;
        };
        if (!clipAxis(a.x, dx, center.x - maxR, center.x + maxR) ||
            !clipAxis(a.y, dy, center.y - maxR, center.y + maxR)) {
            return;
        }
    }
    if (t1 <= t0) return;

    const float ux = dx / segLen;
    const float uy = dy / segLen;
    float dist = t0 * segLen;
    const float endDist = t1 * segLen;
    const float step = std::max(2.0f, dashLen + gapLen);
    if (!std::isfinite(dist) || !std::isfinite(endDist) || !std::isfinite(step)) return;
    constexpr int kMaxDashes = 512;
    for (int iter = 0; iter < kMaxDashes && dist < endDist; ++iter) {
        const float dEnd = std::min(endDist, dist + dashLen);
        dl->AddLine(ImVec2(a.x + ux * dist, a.y + uy * dist),
                    ImVec2(a.x + ux * dEnd, a.y + uy * dEnd), color, thickness);
        const float next = dist + step;
        if (!(next > dist)) break;
        dist = next;
    }
}

ImU32 TripBadgeColor(TripBadgeKind b) {
    switch (b) {
        case TripBadgeKind::GrabHere:
        case TripBadgeKind::SameCargo:
        case TripBadgeKind::Onboard: return kColEmerald;
        case TripBadgeKind::OnRoute: return kColCyan;
        case TripBadgeKind::QuickWin: return IM_COL32(163, 230, 53, 255);
        case TripBadgeKind::Infra: return kColWarn;
        case TripBadgeKind::Accept: return kColSlateBlue;
        case TripBadgeKind::Nearby: return kColTextSecondary;
    }
    return kColCyan;
}

void DrawEdgeChevron(ImDrawList* dl, const ImVec2& center, const ImVec2& target, float half,
                     bool circular, ImU32 color) {
    ImVec2 d(target.x - center.x, target.y - center.y);
    const float len = std::sqrt(d.x * d.x + d.y * d.y);
    if (len < 1e-3f) return;
    d.x /= len;
    d.y /= len;
    float rimDist = half - 10.0f;
    if (!circular) {
        const float tx = std::fabs(d.x) > 1e-4f ? (half - 10.0f) / std::fabs(d.x) : 1e6f;
        const float ty = std::fabs(d.y) > 1e-4f ? (half - 10.0f) / std::fabs(d.y) : 1e6f;
        rimDist = std::min(tx, ty);
    }
    const ImVec2 rim(center.x + d.x * rimDist, center.y + d.y * rimDist);
    const ImVec2 side(-d.y, d.x);
    const ImVec2 a(rim.x + d.x * 7.5f, rim.y + d.y * 7.5f);
    const ImVec2 b(rim.x - d.x * 4.5f + side.x * 5.2f, rim.y - d.y * 4.5f + side.y * 5.2f);
    const ImVec2 c(rim.x - d.x * 4.5f - side.x * 5.2f, rim.y - d.y * 4.5f - side.y * 5.2f);
    dl->AddTriangleFilled(a, b, c, color);
    dl->AddTriangle(a, b, c, IM_COL32(6, 10, 14, 230), 1.2f);
}

ImVec2 WorldToMap(float dx, float dz, float c, float s, float mpp, float mirrorX,
                  const ImVec2& center) {
    return ImVec2(center.x + mirrorX * (c * dx + s * dz) / mpp,
                  center.y + (-s * dx + c * dz) / mpp);
}

bool VisibleInMap(const ImVec2& p, const ImVec2& center, float half, bool circular,
                  float margin) {
    const float limit = half + margin;
    if (p.x < center.x - limit || p.x > center.x + limit || p.y < center.y - limit ||
        p.y > center.y + limit)
        return false;
    if (!circular) return true;
    const float dx = p.x - center.x;
    const float dy = p.y - center.y;
    return dx * dx + dy * dy <= limit * limit;
}

struct MicroLabel {
    ImVec2 anchor;
    std::string text;
    ImU32 accent;
    int priority;
};

ImU32 SurfaceLegColor(ImU32 baseCol, RoadSurfaceKind surf) {
    switch (surf) {
        case RoadSurfaceKind::Tarmac: return baseCol;
        case RoadSurfaceKind::Dirt:
            return (baseCol == kColAmber) ? IM_COL32(236, 146, 52, 248)
                                          : IM_COL32(236, 174, 68, 248);
        case RoadSurfaceKind::MudOffroad: return IM_COL32(232, 82, 62, 255);
    }
    return baseCol;
}

bool ClipSegmentToMap(const ImVec2& a, const ImVec2& b, const ImVec2& center, float maxR,
                      bool circular, float& t0Out, float& t1Out) {
    const float dx = b.x - a.x;
    const float dy = b.y - a.y;
    const float segLen = std::hypot(dx, dy);
    if (segLen < 0.8f || maxR <= 4.0f) return false;

    float t0 = 0.0f;
    float t1 = 1.0f;
    if (circular) {
        const float fx = a.x - center.x;
        const float fy = a.y - center.y;
        const float A = dx * dx + dy * dy;
        const float B = 2.0f * (fx * dx + fy * dy);
        const float C = fx * fx + fy * fy - maxR * maxR;
        const float disc = B * B - 4.0f * A * C;
        if (disc <= 0.0f || A < 1e-6f) return false;
        const float sq = std::sqrt(disc);
        t0 = std::max(0.0f, (-B - sq) / (2.0f * A));
        t1 = std::min(1.0f, (-B + sq) / (2.0f * A));
    } else {
        auto clipAxis = [&](float p0, float d, float minB, float maxB) -> bool {
            if (std::fabs(d) < 1e-6f) return p0 >= minB && p0 <= maxB;
            float u0 = (minB - p0) / d;
            float u1 = (maxB - p0) / d;
            if (u0 > u1) std::swap(u0, u1);
            t0 = std::max(t0, u0);
            t1 = std::min(t1, u1);
            return t0 <= t1;
        };
        if (!clipAxis(a.x, dx, center.x - maxR, center.x + maxR) ||
            !clipAxis(a.y, dy, center.y - maxR, center.y + maxR)) {
            return false;
        }
    }
    if (t1 <= t0) return false;
    t0Out = t0;
    t1Out = t1;
    return true;
}

bool DrawClippedRoadPolyline(ImDrawList* dl, const std::vector<Vec2>& worldPts, float camX,
                             float camZ, float c, float s, float mpp, float mirrorX,
                             const ImVec2& center, float clipR, bool circular, ImU32 col,
                             float thickness, bool dashed, bool withChevrons,
                             HudRuntimeState::FrameScratch& scratch,
                             const RoadNavGrid* roadGrid = nullptr,
                             uint64_t activeBlockerMask = 0ULL,
                             uint64_t builtBlockerMask = 0ULL, float revealFrac = 1.0f) {
    if (worldPts.size() < 2) return false;

    const bool useSurfaceCoding = (!dashed && roadGrid != nullptr && roadGrid->loaded());

    auto& segs = scratch.clippedSegs;
    segs.clear();
    if (segs.capacity() < worldPts.size() * 2) {
        segs.reserve(worldPts.size() * 2);
    }

    auto emitWorldSubSeg = [&](const Vec2& wa, const Vec2& wb) {
        const ImVec2 pa = WorldToMap(wa.x - camX, wa.z - camZ, c, s, mpp, mirrorX, center);
        const ImVec2 pb = WorldToMap(wb.x - camX, wb.z - camZ, c, s, mpp, mirrorX, center);
        float t0 = 0.0f, t1 = 1.0f;
        if (!ClipSegmentToMap(pa, pb, center, clipR, circular, t0, t1)) return;
        const float dx = pb.x - pa.x;
        const float dy = pb.y - pa.y;
        const ImVec2 c0(pa.x + dx * t0, pa.y + dy * t0);
        const ImVec2 c1(pa.x + dx * t1, pa.y + dy * t1);
        const float clen = std::hypot(c1.x - c0.x, c1.y - c0.y);
        if (clen < 0.7f) return;

        ImU32 segCol = col;
        float widthBoost = 0.0f;
        if (useSurfaceCoding) {
            const float midT = 0.5f * (t0 + t1);
            const float mx = wa.x + (wb.x - wa.x) * midT;
            const float mz = wa.z + (wb.z - wa.z) * midT;
            const float cost =
                roadGrid->SampleEffectiveCostAt(mx, mz, activeBlockerMask, builtBlockerMask);
            const RoadSurfaceKind surf = ClassifyRoadSurfaceCost(cost);
            segCol = SurfaceLegColor(col, surf);
            if (surf == RoadSurfaceKind::MudOffroad) widthBoost = 0.55f;
        }
        segs.push_back(HudPolylineSegScratch{c0.x, c0.y, c1.x, c1.y, clen, segCol, widthBoost});
    };

    for (size_t i = 1; i < worldPts.size(); ++i) {
        const Vec2& wa = worldPts[i - 1];
        const Vec2& wb = worldPts[i];
        if (useSurfaceCoding) {
            const float wLen = std::hypot(wb.x - wa.x, wb.z - wa.z);
            const int divs =
                (wLen > 20.0f) ? std::min(16, static_cast<int>(std::ceil(wLen / 18.0f))) : 1;
            if (divs > 1) {
                Vec2 subPrev = wa;
                for (int d = 1; d <= divs; ++d) {
                    const float frac = static_cast<float>(d) / static_cast<float>(divs);
                    const Vec2 subCur{wa.x + (wb.x - wa.x) * frac, wa.z + (wb.z - wa.z) * frac};
                    emitWorldSubSeg(subPrev, subCur);
                    subPrev = subCur;
                }
                continue;
            }
        }
        emitWorldSubSeg(wa, wb);
    }
    if (segs.empty()) return false;

    if (dashed) {
        constexpr float kDashLen = 6.5f;
        constexpr float kGapLen = 5.0f;
        float phase = 0.0f;
        auto& dashSegs = scratch.dashSegs;
        if (dashSegs.capacity() < 64) dashSegs.reserve(64);
        for (const HudPolylineSegScratch& sg : segs) {
            const float ux = (sg.x1 - sg.x0) / sg.len;
            const float uy = (sg.y1 - sg.y0) / sg.len;
            StepDashSegment(sg.len, phase, kDashLen, kGapLen, dashSegs);
            for (const DashInterval& iv : dashSegs) {
                const ImVec2 d0(sg.x0 + ux * iv.start, sg.y0 + uy * iv.start);
                const ImVec2 d1(sg.x0 + ux * iv.end, sg.y0 + uy * iv.end);
                dl->AddLine(d0, d1, IM_COL32(6, 10, 16, 150), thickness + 1.8f);
                dl->AddLine(d0, d1, sg.segCol, thickness);
            }
        }
        return true;
    }

    bool hasRevealTip = false;
    ImVec2 revealTipPos{};
    if (revealFrac < 0.999f) {
        const float rFrac = hud_motion::Clamp01(revealFrac);
        float totalLen = 0.0f;
        for (const HudPolylineSegScratch& sg : segs) totalLen += sg.len;
        const float maxLen = std::max(0.8f, totalLen * rFrac);
        float acc = 0.0f;
        size_t keepCount = 0;
        for (size_t si = 0; si < segs.size(); ++si) {
            HudPolylineSegScratch& sg = segs[si];
            if (acc >= maxLen) break;
            if (acc + sg.len <= maxLen) {
                acc += sg.len;
                revealTipPos = ImVec2(sg.x1, sg.y1);
                ++keepCount;
            } else {
                const float rem = std::max(0.5f, maxLen - acc);
                const float t = std::clamp(rem / std::max(0.01f, sg.len), 0.0f, 1.0f);
                sg.x1 = sg.x0 + (sg.x1 - sg.x0) * t;
                sg.y1 = sg.y0 + (sg.y1 - sg.y0) * t;
                sg.len = std::hypot(sg.x1 - sg.x0, sg.y1 - sg.y0);
                revealTipPos = ImVec2(sg.x1, sg.y1);
                ++keepCount;
                break;
            }
        }
        if (keepCount == 0) return false;
        segs.resize(keepCount);
        hasRevealTip = true;
    }

    const float now = static_cast<float>(ImGui::GetTime());
    const float breathe = 0.5f + 0.5f * std::sin(now * 3.1f);
    const float haloAlpha = 0.18f + 0.14f * breathe;
    const float haloWidth = thickness + 3.8f + 1.4f * breathe;

    for (size_t si = 0; si < segs.size(); ++si) {
        const HudPolylineSegScratch& sg = segs[si];
        const ImVec2 p0(sg.x0, sg.y0);
        const ImVec2 p1(sg.x1, sg.y1);
        const float segTh = thickness + sg.widthBoost;
        dl->AddLine(p0, p1, ScaleAlpha(sg.segCol, haloAlpha), haloWidth + sg.widthBoost);
        dl->AddLine(p0, p1, IM_COL32(6, 10, 16, 200), segTh + 2.2f);
        if (si > 0 && std::hypot(sg.x0 - segs[si - 1].x1, sg.y0 - segs[si - 1].y1) < 1.5f) {
            dl->AddCircleFilled(p0, (segTh + 2.2f) * 0.5f, IM_COL32(6, 10, 16, 200), 8);
        }
    }

    // Subtle animated forward-gliding highlight & softly drifting chevrons along active leg
    constexpr float kPulsePeriod = 135.0f;
    constexpr float kPulseLen = 34.0f;
    const float pulsePhase = std::fmod(now * 58.0f, kPulsePeriod);
    const ImU32 pulseCol = IM_COL32(236, 250, 255, static_cast<int>(130.0f + 75.0f * breathe));

    constexpr float kChevSpacing = 56.0f;
    float nextChevAt = 14.0f + std::fmod(now * 22.0f, kChevSpacing);
    float accumPx = 0.0f;
    for (size_t si = 0; si < segs.size(); ++si) {
        const HudPolylineSegScratch& sg = segs[si];
        const ImVec2 p0(sg.x0, sg.y0);
        const ImVec2 p1(sg.x1, sg.y1);
        const float segTh = thickness + sg.widthBoost;
        dl->AddLine(p0, p1, sg.segCol, segTh);
        if (si > 0 && std::hypot(sg.x0 - segs[si - 1].x1, sg.y0 - segs[si - 1].y1) < 1.5f) {
            dl->AddCircleFilled(p0, segTh * 0.5f, sg.segCol, 8);
        }
        const float ux = (sg.x1 - sg.x0) / sg.len;
        const float uy = (sg.y1 - sg.y0) / sg.len;

        // Gliding luminous energy dash every kPulsePeriod px along route. The wrap normalisation
        // can round inWave up to exactly kPulsePeriod (step 0), and a step below float resolution
        // is a no-op, so both cases must not re-enter with the same cursor or the frame never ends.
        float pCursor = 0.0f;
        while (pCursor < sg.len) {
            const float distAlong = accumPx + pCursor;
            float inWave = std::fmod(distAlong - pulsePhase, kPulsePeriod);
            if (inWave < 0.0f) inWave += kPulsePeriod;
            if (inWave >= kPulsePeriod) inWave = 0.0f;
            const float rem = sg.len - pCursor;
            float step = 0.0f;
            if (inWave < kPulseLen) {
                const float span = std::min(rem, kPulseLen - inWave);
                const ImVec2 h0(sg.x0 + ux * pCursor, sg.y0 + uy * pCursor);
                const ImVec2 h1(sg.x0 + ux * (pCursor + span), sg.y0 + uy * (pCursor + span));
                dl->AddLine(h0, h1, pulseCol, segTh + 0.9f);
                step = span;
            } else {
                step = std::min(rem, kPulsePeriod - inWave);
            }
            const float next = pCursor + step;
            if (!(next > pCursor)) break;  // no representable progress left in this segment
            pCursor = next;
        }

        if (withChevrons && std::isfinite(accumPx) && std::isfinite(sg.len) &&
            std::isfinite(nextChevAt)) {
            const float px = -uy;
            const float py = ux;
            constexpr int kMaxChevsPerSeg = 128;
            for (int ci = 0; ci < kMaxChevsPerSeg && accumPx + sg.len >= nextChevAt; ++ci) {
                const float local = nextChevAt - accumPx;
                const ImVec2 tip(sg.x0 + ux * local, sg.y0 + uy * local);
                const ImVec2 lWing(tip.x - ux * 5.8f + px * 4.0f, tip.y - uy * 5.8f + py * 4.0f);
                const ImVec2 rWing(tip.x - ux * 5.8f - px * 4.0f, tip.y - uy * 5.8f - py * 4.0f);
                dl->AddLine(lWing, tip, IM_COL32(6, 10, 16, 210), 3.0f);
                dl->AddLine(rWing, tip, IM_COL32(6, 10, 16, 210), 3.0f);
                dl->AddLine(lWing, tip, sg.segCol, 1.8f);
                dl->AddLine(rWing, tip, sg.segCol, 1.8f);
                const float next = nextChevAt + kChevSpacing;
                if (!(next > nextChevAt)) break;
                nextChevAt = next;
            }
        }
        accumPx += sg.len;
    }

    if (hasRevealTip) {
        dl->AddCircleFilled(revealTipPos, thickness + 3.4f, ScaleAlpha(col, 0.34f), 14);
        dl->AddCircleFilled(revealTipPos, thickness + 0.7f, IM_COL32(246, 252, 255, 240), 12);
    }
    return true;
}

struct MinimapRect {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    bool drawn = false;
};

MinimapRect DrawMinimap(ImDrawList* dl, const GameState& gs, const SaveState& save,
                        const Config& cfg, const LevelInfo& level, ImTextureID mapTex,
                        const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                        ImTextureID blurTex, ImTextureID atlasTex, HudRuntimeState& state,
                        const DroppedCargoAlert* droppedCargo = nullptr,
                        const RouteSurfaceProfile* activeSurfProf = nullptr) {
    MinimapRect outRect{};
    if (!level.loaded || !mapTex) return outRect;

    auto& mm = state.minimap;
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const bool metric = save.metricSystem;

    const int zoomStep = std::clamp(cfg.minimapZoomStep, 0, 2);
    const bool isRegional = (zoomStep == 1);
    const bool isFullMap = (zoomStep == 2);
    const bool useCircle = isFullMap ? false : cfg.circularMinimap;
    const bool effRotate = isFullMap ? false : cfg.rotateWithPlayer;

    const ImGuiIO& io = ImGui::GetIO();
    const float mmDt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const float baseSize = static_cast<float>(cfg.minimapSize);
    const float targetSize = isFullMap
                                 ? std::clamp(baseSize * 1.44f, 420.0f, 520.0f)
                                 : (isRegional ? std::min(baseSize * 1.10f, 380.0f) : baseSize);
    const float size = mm.sizeAnim.Update(level.id, targetSize, mmDt);
    const float half = size * 0.5f;
    const bool onLeft = cfg.minimapCorner == 1 || cfg.minimapCorner == 3;
    const bool onBottom = cfg.minimapCorner >= 2;
    const float uiScale = io.DisplaySize.y > 100.0f ? (io.DisplaySize.y / 1080.0f) : 1.0f;
    const float topMargin = std::max(cfg.minimapMargin, cfg.topClearance * uiScale);
    const float bottomMargin = std::max(cfg.minimapMargin, cfg.bottomClearance * uiScale);
    const float rawCy = onBottom ? (io.DisplaySize.y - half - bottomMargin) : (half + topMargin);
    const float minCy = half + topMargin + (onBottom ? 62.0f : 0.0f);
    const float maxCy = std::max(minCy, io.DisplaySize.y - half - 22.0f);
    const float leftBezelPad =
        (useCircle && cfg.showInstruments) ? std::max(cfg.minimapMargin, 96.0f * uiScale)
                                           : cfg.minimapMargin;
    const float rightBezelPad =
        (useCircle && cfg.showInstruments) ? std::max(cfg.minimapMargin, 44.0f * uiScale)
                                           : cfg.minimapMargin;
    const ImVec2 center(onLeft ? (leftBezelPad + half)
                               : (io.DisplaySize.x - half - rightBezelPad),
                        std::clamp(rawCy, minCy, maxCy));
    const ImVec2 pmin(center.x - half, center.y - half);
    const ImVec2 pmax(center.x + half, center.y + half);
    const float mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;

    outRect = MinimapRect{pmin.x - 16.0f * uiScale, pmin.y - 8.0f * uiScale,
                          pmax.x + 16.0f * uiScale, pmax.y + 38.0f * uiScale, true};

    // Speed- and yard-arrival-adaptive minimap zoom in Cruising mode (zoomStep == 0).
    // Automatically yields if the player taps manual +/- zoom keys.
    float activeStopDistForZoom = -1.0f;
    if (logi.route.active && logi.route.activeStopIndex >= 0 &&
        logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size())) {
        activeStopDistForZoom =
            logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)].distFromPlayer;
    }
    const float adaptiveCruiseZoom = mm.adaptiveZoom.Update(
        level.id, zoomStep, cfg.zoomMeters, gs.valid ? gs.speedKmh : 0.0f, activeStopDistForZoom,
        std::clamp(io.DeltaTime, 0.0f, 0.25f));
    const float effZoomMeters =
        isFullMap ? (0.52f * std::max(level.mapX, level.mapZ))
                  : (isRegional ? std::max(cfg.zoomMeters, 520.0f) : adaptiveCruiseZoom);
    const float camX = isFullMap ? 0.0f : gs.position.x;
    const float camZ = isFullMap ? 0.0f : gs.position.z;

    if (effRotate && std::hypot(gs.forward.x, gs.forward.z) > 1e-3f) {
        mm.lastValidRotAng =
            std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * (kPi / 180.0f);
    }
    const float targetAng = effRotate ? mm.lastValidRotAng : kPi;
    if (!mm.haveSmooth || mm.lastLevelId != level.id || mm.lastRotate != effRotate ||
        mm.lastZoomStep != zoomStep) {
        mm.smoothAng = targetAng;
        mm.haveSmooth = true;
        mm.lastLevelId = level.id;
        mm.lastRotate = effRotate;
        mm.lastZoomStep = zoomStep;
    } else if (cfg.smoothHeading) {
        const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
        const float diff = std::remainder(targetAng - mm.smoothAng, kTwoPi);
        mm.smoothAng += diff * ExpSmoothAlpha(dt, 14.0f);
    } else {
        mm.smoothAng = targetAng;
    }
    const float c = std::cos(mm.smoothAng);
    const float s = std::sin(mm.smoothAng);
    const float mpp = effZoomMeters / half;

    const ImU32 bg = IM_COL32(9, 12, 17, static_cast<int>(224 * cfg.opacity));
    if (useCircle) {
        dl->AddCircleFilled(ImVec2(center.x, center.y + 4.0f), half + 8.0f,
                            IM_COL32(0, 0, 0, 42), 72);
        dl->AddCircleFilled(ImVec2(center.x, center.y + 2.5f), half + 4.0f,
                            IM_COL32(0, 0, 0, 78), 72);
        dl->AddCircleFilled(center, half, bg, 72);
    } else {
        dl->AddRectFilled(ImVec2(pmin.x - 3.0f, pmin.y + 3.0f),
                          ImVec2(pmax.x + 3.0f, pmax.y + 6.0f), IM_COL32(0, 0, 0, 95), 12.0f);
        dl->AddRectFilled(pmin, pmax, bg, 10.0f);
    }

    const float mapPx = camX + cfg.mapOffsetX;
    const float mapPz = camZ + cfg.mapOffsetZ;
    DrawTexturedMapPoly(dl, mapTex, center, half, useCircle, mapPx, mapPz, c, s, mpp, mirrorX,
                        level.mapX, level.mapZ,
                        IM_COL32(255, 255, 255, static_cast<int>(255 * cfg.opacity)),
                        state.scratch);

    dl->PushClipRect(pmin, pmax, true);

    // Terrain-Memory Breadcrumb Trail: connected speed & camber-tilt heat ribbon
    if (cfg.showBreadcrumbs) {
        mm.trail.Update(level.id, gs);
        const auto& pts = mm.trail.samples;
        const size_t nPts = pts.size();
        for (size_t i = 1; i < nPts; ++i) {
            const float age = static_cast<float>(i) / static_cast<float>(nPts);
            const ImVec2 p0 =
                WorldToMap(pts[i - 1].x - camX, pts[i - 1].z - camZ, c, s, mpp, mirrorX, center);
            const ImVec2 p1 =
                WorldToMap(pts[i].x - camX, pts[i].z - camZ, c, s, mpp, mirrorX, center);
            float t0 = 0.0f, t1 = 1.0f;
            if (!ClipSegmentToMap(p0, p1, center, half - 4.0f, useCircle, t0, t1)) continue;
            const ImVec2 c0(p0.x + (p1.x - p0.x) * t0, p0.y + (p1.y - p0.y) * t0);
            const ImVec2 c1(p0.x + (p1.x - p0.x) * t1, p0.y + (p1.y - p0.y) * t1);

            const BreadcrumbHazard hz = pts[i].hazard;
            const float alphaF = 0.30f + 0.60f * age;
            ImU32 segCol = ScaleAlpha(IM_COL32(96, 202, 246, 255), alphaF);
            float segW = 1.7f;
            int casingAlpha = static_cast<int>(120.0f * alphaF);
            if (hz == BreadcrumbHazard::SteepTilt) {
                segCol = ScaleAlpha(IM_COL32(236, 78, 68, 255), std::min(1.0f, alphaF + 0.14f));
                segW = 2.4f;
                casingAlpha = static_cast<int>(175.0f * alphaF);
            } else if (hz == BreadcrumbHazard::SlowMud) {
                segCol = ScaleAlpha(IM_COL32(238, 168, 56, 255), std::min(1.0f, alphaF + 0.10f));
                segW = 2.1f;
                casingAlpha = static_cast<int>(165.0f * alphaF);
            }
            // Subtle dark casing on every segment ensures crisp readability on snowy maps too
            dl->AddLine(c0, c1, IM_COL32(8, 10, 14, casingAlpha), segW + 1.5f);
            dl->AddLine(c0, c1, segCol, segW);
            if (hz != BreadcrumbHazard::Clean && VisibleInMap(p1, center, half, useCircle, -5.0f)) {
                dl->AddCircleFilled(p1, hz == BreadcrumbHazard::SteepTilt ? 2.6f : 2.1f, segCol, 8);
            }
        }
    }

    auto routeStopColor = [](const RouteStop& st) -> ImU32 {
        if (st.isGateway) return kColCyan;
        if (st.isCraft) return kColViolet;
        switch (st.kind) {
            case RouteStopKind::Pickup: return kColEmerald;
            case RouteStopKind::Dropoff: return kColAmber;
            case RouteStopKind::Accept: return kColCyan;
            case RouteStopKind::Visit: return kColSlateBlue;
        }
        return kColAmber;
    };

    auto drawStraightRouteLeg = [&](ImVec2 a, ImVec2 b, ImU32 col, float thickness, bool dashed,
                                    bool withChevrons) {
        if (dashed) {
            DrawDashedClippedLine(dl, a, b, center, half - 4.0f, useCircle, col, thickness, 7.0f,
                                  5.0f);
            return;
        }
        float t0 = 0.0f, t1 = 1.0f;
        if (!ClipSegmentToMap(a, b, center, half - 4.0f, useCircle, t0, t1)) return;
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
                    const ImVec2 lWing(tip.x - ux * 6.0f + px * 4.2f,
                                       tip.y - uy * 6.0f + py * 4.2f);
                    const ImVec2 rWing(tip.x - ux * 6.0f - px * 4.2f,
                                       tip.y - uy * 6.0f - py * 4.2f);
                    dl->AddLine(lWing, tip, col, 1.8f);
                    dl->AddLine(rWing, tip, col, 1.8f);
                }
            }
        }
    };

    const ImVec2 playerScreenPos =
        WorldToMap(gs.position.x - camX, gs.position.z - camZ, c, s, mpp, mirrorX, center);

    std::vector<MicroLabel> labels;

    const bool hasRouteGuide = logi.route.active && logi.route.activeStopIndex >= 0 &&
                               logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
    if (!hasRouteGuide) {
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
            if ((sameLevelPrev || wasNoneOnSameLvl) && mmDt > 0.001f) {
                mm.routeRevealSec = mmDt;
            } else {
                mm.routeRevealSec = 2.0f;
            }
            mm.routeRevealKey = revealKey;
        } else if (mm.routeRevealSec < 2.0f) {
            mm.routeRevealSec = (mmDt <= 0.001f) ? 2.0f : std::min(2.0f, mm.routeRevealSec + mmDt);
        }
    }
    const float activeLegRevealFrac =
        (mm.routeRevealSec < 0.52f) ? hud_motion::EaseOutCubic(mm.routeRevealSec / 0.52f) : 1.0f;

    if (hasRouteGuide) {
        if (logi.route.isOffRoute) {
            const ImVec2 backP = WorldToMap(logi.route.backToRouteX - camX,
                                            logi.route.backToRouteZ - camZ, c, s, mpp, mirrorX,
                                            center);
            drawStraightRouteLeg(playerScreenPos, backP, kColWarn, 2.2f, true, false);
        }
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        ImVec2 prevP = playerScreenPos;
        for (size_t i = firstIdx; i < logi.route.stops.size(); ++i) {
            const RouteStop& st = logi.route.stops[i];
            const ImVec2 curP =
                WorldToMap(st.x - camX, st.z - camZ, c, s, mpp, mirrorX, center);
            const bool isLeg0 = (i == firstIdx);
            const ImU32 legCol =
                isLeg0 ? (logi.route.autoSuggested ? kColCyan : routeStopColor(st))
                       : ScaleAlpha(kColCyan, 0.80f);
            if (st.legPoints.size() >= 2) {
                const RoadNavGrid* surfaceGrid =
                    (isLeg0 && level.roadGrid && level.roadGrid->loaded()) ? level.roadGrid.get()
                                                                           : nullptr;
                // Trim already-driven segments behind the truck into reusable scratch buffer
                // (zero heap allocation per frame) so the heat trail behind stays unobstructed.
                const std::vector<Vec2>* drawPts = &st.legPoints;
                if (isLeg0 && !isFullMap && gs.valid && !logi.route.isOffRoute) {
                    TrimPolylineFromPlayerInto(st.legPoints, gs.position.x, gs.position.z,
                                               state.scratch.trimmedLeg, 85.0f);
                    if (state.scratch.trimmedLeg.size() >= 2) {
                        drawPts = &state.scratch.trimmedLeg;
                    }
                }
                DrawClippedRoadPolyline(dl, *drawPts, camX, camZ, c, s, mpp, mirrorX, center,
                                        half - 4.0f, useCircle, legCol, isLeg0 ? 2.6f : 1.9f,
                                        !isLeg0 && !isFullMap, isLeg0 || isFullMap, state.scratch,
                                        surfaceGrid, logi.activeBlockerMask,
                                        logi.builtBlockerMask,
                                        isLeg0 ? activeLegRevealFrac : 1.0f);
                // Mark the first upcoming Tarmac/Dirt -> Mud/Off-road transition on the route
                if (isLeg0 && activeSurfProf && activeSurfProf->hasNearestMud &&
                    activeSurfProf->nearestMudAheadMeters > 16.0f &&
                    activeSurfProf->mudMeters >= 35.0f) {
                    const ImVec2 mp = WorldToMap(activeSurfProf->nearestMudX - camX,
                                                 activeSurfProf->nearestMudZ - camZ, c, s, mpp,
                                                 mirrorX, center);
                    if (VisibleInMap(mp, center, half, useCircle, -6.0f)) {
                        dl->AddCircleFilled(mp, 5.2f, IM_COL32(10, 12, 16, 225), 14);
                        dl->AddCircle(mp, 4.4f, IM_COL32(236, 92, 68, 245), 14, 1.6f);
                        dl->AddCircleFilled(mp, 2.0f, IM_COL32(246, 178, 72, 255), 10);
                    }
                }
            } else {
                drawStraightRouteLeg(prevP, curP, legCol, isLeg0 ? 2.3f : 1.7f, !isLeg0, isLeg0);
            }
            prevP = curP;
        }
    } else if (logi.tracked.hasTargetZone) {
        if (const Zone* tz = level.FindZone(logi.tracked.targetZoneId)) {
            const ImVec2 p =
                WorldToMap(tz->x - camX, tz->z - camZ, c, s, mpp, mirrorX, center);
            if (logi.tracked.targetDist < effZoomMeters * 1.8f) {
                drawStraightRouteLeg(playerScreenPos, p, IM_COL32(244, 184, 37, 150), 1.9f,
                                     false, true);
            }
        }
    }

    // Collect and classify visible world zones into 3 deterministic tiers (zero heap churn):
    //   Layer 0: Ambient (unfocused dropoffs, objectives, garage exits)
    //   Layer 1: Logistics & Exploration (Warehouses, Craft Yards, Watchtowers, Upgrades)
    //   Layer 2: Essential Services (Fuel, Garage, Trailer Store, Gateway)
    const auto& wpMap = save.DiscoveredWatchpoints();
    const auto& upgMap = save.CollectedUpgrades();
    const auto wpIt = wpMap.find(level.id);
    const auto upgIt = upgMap.find(level.id);
    const bool focusJob = cfg.focusTrackedJob && logi.tracked.hasTracked && logi.tracked.onCurrentMap;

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
        if (isFullMap && !isMajor && !isTrackedZone) continue;

        const float dx = z.x - camX;
        const float dz = z.z - camZ;
        const float distFromCam = std::sqrt(dx * dx + dz * dz);
        if (!isFullMap && distFromCam > effZoomMeters * 1.06f) continue;
        const ImVec2 p = WorldToMap(dx, dz, c, s, mpp, mirrorX, center);
        if (!VisibleInMap(p, center, half, useCircle, -4.0f)) continue;

        float alpha = MinimapRimEdgeAlpha(distFromCam, effZoomMeters, isFullMap);
        if (!isMajor && !isTrackedZone) {
            if (isRegional) alpha *= 0.42f;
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
        if (!hasRouteGuide || zoneId.empty()) return false;
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        for (size_t i = firstIdx; i < logi.route.stops.size(); ++i) {
            if (logi.route.stops[i].zoneId == zoneId) return true;
        }
        return false;
    };

    // Draw Layers 0 -> 1 -> 2 in strict bottom-to-top category order (zoom-stable sizes!)
    // Collect passing-by Service/Logistics candidates (<=140m cruising) and cap to the 2 closest
    // so dense town hubs (Garage + Fuel + Trailer + Warehouse) stay crisp and uncluttered.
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
        const float r = MinimapIconRadiusPx(passCat, zoomStep, cfg.markerScale);
        for (const HudZoneDrawScratch& item : visZones) {
            if (item.category != passCat) continue;
            const ImVec2 p(item.px, item.py);
            if (item.glyph != MinimapZoneGlyph::None) {
                DrawMinimapZoneIcon(dl, p, r, item.glyph, item.alpha);
            }
            if (item.hasGiver && !isFullMap) {
                dl->AddCircle(p, r + 2.8f,
                              ScaleAlpha(item.giverIsContract ? kColSlateBlue : kColCyan,
                                         item.alpha),
                              16, 1.35f);
            }
            if (cfg.showMinimapLabels && zoomStep == 0 &&
                (passCat == MinimapIconCategory::Service ||
                 passCat == MinimapIconCategory::Logistics) &&
                item.distFromCam <= 140.0f) {
                const Zone& z = level.zones[item.zoneIdx];
                if (!isActiveRouteStopZone(z.name)) {
                    const std::string zLbl = strings.ZoneName(z);
                    const std::string passLbl =
                        Shorten(FormatPassByLandmarkLabel(item.shortTag, zLbl), 18);
                    const int prio = (passCat == MinimapIconCategory::Service) ? 64 : 58;
                    PassByCand cand{item.distFromCam, p, passLbl, MinimapGlyphColor(item.glyph),
                                    prio};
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
        labels.push_back(MicroLabel{passByCands[pi].pos, std::move(passByCands[pi].text),
                                    passByCands[pi].col, passByCands[pi].prio});
    }

    // --- Layer 3: Mission & Tactical Intel (Blockers, Open Pins, Quick-Wins, Loose Crates, Waypoints) ---
    const float rMission = MinimapIconRadiusPx(MinimapIconCategory::Mission, zoomStep, cfg.markerScale);

    // 3a. Road blockers (broken bridges / rockslides) & built-bridge deck crossings
    if (hasRouteGuide && level.roadGrid && level.roadGrid->loaded()) {
        const uint64_t activeBlockerMask = logi.activeBlockerMask;
        const auto& blockers = level.roadGrid->blockers();
        if (logi.route.hasRoadDetour) {
            std::set<std::string> labeledBlockers;
            for (size_t bi = 0; bi < blockers.size(); ++bi) {
                if (bi < 64 && (activeBlockerMask & (uint64_t(1) << bi)) == 0) continue;
                const RoadBlocker& rb = blockers[bi];
                const ImVec2 bp =
                    WorldToMap(rb.x - camX, rb.z - camZ, c, s, mpp, mirrorX, center);
                if (!VisibleInMap(bp, center, half, useCircle, -5.0f)) continue;
                DrawShape(dl, bp, rMission * 0.92f, kColWarn, MarkerShape::Diamond);
                dl->AddLine(ImVec2(bp.x - 4.0f, bp.y - 4.0f), ImVec2(bp.x + 4.0f, bp.y + 4.0f),
                            kColDanger, 2.0f);
                dl->AddLine(ImVec2(bp.x + 4.0f, bp.y - 4.0f), ImVec2(bp.x - 4.0f, bp.y + 4.0f),
                            kColDanger, 2.0f);
                if (cfg.showMinimapLabels && !rb.questId.empty() &&
                    labeledBlockers.insert(rb.questId).second) {
                    const Quest* bq = level.FindQuest(rb.questId);
                    const std::string bTitle =
                        strings.QuestName(rb.questId, bq ? bq->name : std::string{});
                    labels.push_back(
                        MicroLabel{bp, "OUT: " + Shorten(bTitle, 14), kColWarn, 106});
                }
            }
        }
        if (logi.route.crossedBuiltBridge) {
            const uint64_t builtMask = logi.builtBlockerMask;
            for (size_t bi = 0; bi < blockers.size() && bi < 64; ++bi) {
                if ((builtMask & (uint64_t(1) << bi)) == 0) continue;
                const RoadBlocker& rb = blockers[bi];
                const ImVec2 bp =
                    WorldToMap(rb.x - camX, rb.z - camZ, c, s, mpp, mirrorX, center);
                if (!VisibleInMap(bp, center, half, useCircle, -5.0f)) continue;
                DrawShape(dl, bp, rMission * 0.72f, IM_COL32(36, 206, 140, 235),
                          MarkerShape::Diamond);
            }
        }
    }

    // 3b. Open mission pins
    if (cfg.showQuestZones) {
        int drawn = 0;
        for (const OpenPin& pin : logi.pins) {
            if (isFullMap && pin.status != QuestStatus::Active && !pin.sharesTrackedCargo &&
                !pin.onRoute) {
                continue;
            }
            const ImVec2 p =
                WorldToMap(pin.x - camX, pin.z - camZ, c, s, mpp, mirrorX, center);
            if (!VisibleInMap(p, center, half, useCircle, -4.0f)) {
                if (pin.sharesTrackedCargo && pin.dist < effZoomMeters * 3.0f) {
                    DrawEdgeChevron(dl, center, p, half, useCircle, kColEmerald);
                } else if (pin.onRoute && pin.dist < effZoomMeters * 2.5f) {
                    DrawEdgeChevron(dl, center, p, half, useCircle, kColCyan);
                }
                continue;
            }
            const ImU32 ringCol = pin.sharesTrackedCargo
                                      ? kColEmerald
                                      : (pin.status == QuestStatus::Active
                                             ? kColAmber
                                             : (pin.status == QuestStatus::Contract ? kColCyan
                                                                                    : kColTextSecondary));
            const float rad =
                pin.sharesTrackedCargo ? rMission
                                       : (pin.status == QuestStatus::Active ? rMission * 0.90f
                                                                            : rMission * 0.76f);
            dl->AddCircleFilled(p, rad, IM_COL32(10, 14, 20, 185), 16);
            dl->AddCircle(p, rad, ringCol, 16,
                          (pin.sharesTrackedCargo || pin.status == QuestStatus::Active) ? 2.0f
                                                                                        : 1.5f);
            if (pin.sharesTrackedCargo) {
                dl->AddCircle(p, rad + 2.5f, ScaleAlpha(kColEmerald, 0.55f), 16, 1.1f);
            }

            if (cfg.showMinimapLabels && !isFullMap &&
                (pin.sharesTrackedCargo || pin.onRoute || pin.status == QuestStatus::Active)) {
                std::string lbl;
                if (!pin.cargos.empty()) {
                    lbl = Shorten(pin.cargos[0].cargoName, 16) + " x" +
                          std::to_string(pin.cargos[0].remaining);
                } else {
                    lbl = Shorten(pin.questTitle, 16);
                }
                labels.push_back(MicroLabel{
                    p, lbl, ringCol, pin.sharesTrackedCargo ? 85 : (pin.onRoute ? 70 : 50)});
            }
            if (++drawn > 36) break;
        }
    }

    if (logi.hasSameCargoSource) {
        const ImVec2 sp = WorldToMap(logi.sameCargoSourceX - camX, logi.sameCargoSourceZ - camZ, c,
                                     s, mpp, mirrorX, center);
        if (!VisibleInMap(sp, center, half, useCircle, -4.0f)) {
            DrawEdgeChevron(dl, center, sp, half, useCircle, kColEmerald);
        } else if (cfg.showMinimapLabels) {
            labels.push_back(
                MicroLabel{sp, "Load " + Shorten(logi.sameCargoSourceLabel, 13), kColEmerald, 78});
        }
    }

    // 3c. Quick-win trip legs & ranked dropoff badges
    if (cfg.showQuestZones && !logi.quickWins.empty()) {
        const size_t shownLegs = std::min<size_t>(logi.quickWins.size(), isFullMap ? 2 : 3);
        const float dimAlpha = logi.route.hasBundled ? 0.36f : 0.72f;
        for (size_t qi = 0; qi < shownLegs; ++qi) {
            const TripSuggestion& qw = logi.quickWins[qi];
            if (qw.selected && hasRouteGuide) continue;
            const ImU32 qcol = TripBadgeColor(qw.badge);
            const ImVec2 dp =
                WorldToMap(qw.dropoffX - camX, qw.dropoffZ - camZ, c, s, mpp, mirrorX, center);
            bool ppVisible = false;
            ImVec2 pp{};
            if (qw.hasPickup) {
                pp = WorldToMap(qw.pickupX - camX, qw.pickupZ - camZ, c, s, mpp, mirrorX, center);
                if (qw.haulRoadPoints.size() >= 2) {
                    DrawClippedRoadPolyline(dl, qw.haulRoadPoints, camX, camZ, c, s, mpp, mirrorX,
                                            center, half - 4.0f, useCircle,
                                            ScaleAlpha(qcol, dimAlpha), 1.6f, true, false,
                                            state.scratch);
                } else {
                    DrawDashedClippedLine(dl, pp, dp, center, half - 4.0f, useCircle,
                                          ScaleAlpha(qcol, dimAlpha), 1.6f, 6.0f, 5.0f);
                }
                ppVisible = VisibleInMap(pp, center, half, useCircle, -5.0f);
                if (ppVisible) {
                    DrawShape(dl, pp, rMission * 0.72f,
                              ScaleAlpha(qcol, logi.route.hasBundled ? 0.55f : 1.0f),
                              MarkerShape::Diamond);
                }
            }

            if (!VisibleInMap(dp, center, half, useCircle, -5.0f)) {
                if (!logi.route.hasBundled) {
                    DrawEdgeChevron(dl, center, dp, half, useCircle, qcol);
                }
                if (cfg.showMinimapLabels && !logi.route.hasBundled && qi == 0 && ppVisible) {
                    const char* verb = qw.isVehicleRecovery ? " Tow " : " Grab ";
                    const std::string& pName =
                        qw.cargoName.empty() ? qw.pickupZoneName : qw.cargoName;
                    labels.push_back(
                        MicroLabel{pp, "#" + std::to_string(qw.rank) + verb + Shorten(pName, 11),
                                   qcol, 92});
                }
            } else {
                char rbuf[8];
                std::snprintf(rbuf, sizeof(rbuf), "#%d", qw.rank);
                const float rsz = std::max(12.5f, szSmall - 4.0f);
                const ImVec2 ts = fSmall->CalcTextSizeA(rsz, 40.0f, 0.0f, rbuf);
                const float hw = std::max(9.0f, ts.x * 0.5f + 4.0f);
                const float hh = std::max(8.5f, ts.y * 0.5f + 2.0f);
                const ImVec2 rmin(dp.x - hw, dp.y - hh);
                const ImVec2 rmax(dp.x + hw, dp.y + hh);
                const ImU32 badgeCol = ScaleAlpha(qcol, logi.route.hasBundled ? 0.55f : 1.0f);
                dl->AddRectFilled(rmin, rmax, IM_COL32(14, 15, 17, 224), 2.5f);
                dl->AddRect(rmin, rmax, badgeCol, 2.5f, 0, 1.4f);
                dl->AddText(fSmall, rsz, ImVec2(dp.x - ts.x * 0.5f, dp.y - ts.y * 0.5f), badgeCol,
                            rbuf);

                if (cfg.showMinimapLabels && !logi.route.hasBundled && qi < 2) {
                    const std::string& dLbl =
                        (qw.hasPickup && !qw.cargoName.empty()) ? qw.cargoName : qw.questTitle;
                    const std::string lbl = "#" + std::to_string(qw.rank) + " " + Shorten(dLbl, 14);
                    labels.push_back(MicroLabel{dp, lbl, qcol, qi == 0 ? 92 : 84});
                }
            }
        }
    }

    auto drawCratePin = [&](const ImVec2& cp, ImU32 pinCol, bool isDropped) {
        const float r = isDropped
                            ? (MinimapIconRadiusPx(MinimapIconCategory::ActiveNav, zoomStep,
                                                   cfg.markerScale) *
                               0.72f)
                            : (rMission * 0.72f);
        if (isDropped) {
            const float pulse =
                0.5f + 0.5f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 1.4));
            dl->AddCircleFilled(cp, r + 3.4f + pulse * 2.2f,
                                ScaleAlpha(pinCol, 0.24f + 0.18f * pulse), 18);
            dl->AddCircle(cp, r + 3.6f + pulse * 2.6f, ScaleAlpha(pinCol, 0.55f * pulse), 18,
                          1.2f);
        }
        const ImVec2 sq0(cp.x - r * 0.78f, cp.y - r * 0.78f);
        const ImVec2 sq1(cp.x + r * 0.78f, cp.y + r * 0.78f);
        dl->AddRectFilled(ImVec2(sq0.x - 1.2f, sq0.y - 1.2f), ImVec2(sq1.x + 1.2f, sq1.y + 1.2f),
                          IM_COL32(8, 10, 14, 232), 2.0f);
        dl->AddRectFilled(sq0, sq1, ScaleAlpha(pinCol, isDropped ? 0.94f : 0.85f), 1.5f);
        dl->AddLine(ImVec2(sq0.x + 1.5f, cp.y), ImVec2(sq1.x - 1.5f, cp.y),
                    IM_COL32(14, 16, 20, 210), 1.1f);
        dl->AddLine(ImVec2(cp.x, sq0.y + 1.5f), ImVec2(cp.x, sq1.y - 1.5f),
                    IM_COL32(14, 16, 20, 210), 1.1f);
    };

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
        if (hasRouteGuide) {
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
                const ImVec2 cp =
                    WorldToMap(cc.wx - camX, cc.wz - camZ, c, s, mpp, mirrorX, center);
                if (!VisibleInMap(cp, center, half, useCircle, -4.0f)) continue;
                drawCratePin(cp, kColAmber, false);
                if (cfg.showMinimapLabels && !hasDropped && !labeledOne && cc.dist <= 180.0f) {
                    labels.push_back(MicroLabel{
                        cp, Shorten(strings.CargoName(cc.cargoId), 14), kColAmber, 88});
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
            const float dx = wx - camX;
            const float dz = wz - camZ;
            const float dist = std::sqrt(dx * dx + dz * dz);
            const ImU32 col = wp.type == 0 ? IM_COL32(235, 240, 245, 240) : kColAmber;
            const ImVec2 p = WorldToMap(dx, dz, c, s, mpp, mirrorX, center);
            if ((!isFullMap && dist > effZoomMeters * 1.15f) ||
                !VisibleInMap(p, center, half, useCircle, -4.0f)) {
                DrawEdgeChevron(dl, center, p, half, useCircle, col);
                continue;
            }
            DrawShape(dl, p, rMission * 0.82f, col, MarkerShape::Flag);
        }
    }

    // --- Layer 4 (Top Priority): Active Navigation & Urgent Alerts ---
    const float rActive = MinimapIconRadiusPx(MinimapIconCategory::ActiveNav, zoomStep, cfg.markerScale);

    // 4a. Low-fuel urgent beacon
    const bool tankLow =
        gs.fuelValid && gs.fuelMax > 1.0f && (gs.fuelCur / gs.fuelMax) < 0.25f;
    if (logi.hasNearestFuel && (logi.route.lowFuelForRoute || tankLow)) {
        const ImVec2 fp = WorldToMap(logi.nearestFuelX - camX, logi.nearestFuelZ - camZ, c, s, mpp,
                                     mirrorX, center);
        if (!VisibleInMap(fp, center, half, useCircle, -4.0f)) {
            DrawEdgeChevron(dl, center, fp, half, useCircle, kColFuelYellow);
        } else {
            const float pulse =
                0.5f + 0.5f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 1.1));
            const float fRad = rActive * 0.82f;
            dl->AddCircleFilled(fp, fRad + 2.5f + pulse * 1.6f,
                                ScaleAlpha(kColFuelYellow, 0.22f + 0.14f * pulse), 18);
            DrawMinimapZoneIcon(dl, fp, fRad, MinimapZoneGlyph::Fuel, 1.0f);
            if (cfg.showMinimapLabels) {
                const std::string tag = logi.nearestFuelIsTrailer ? "Fuel Trl " : "Fuel ";
                labels.push_back(MicroLabel{fp, tag + FormatDistCompact(logi.nearestFuelDist, metric),
                                            kColFuelYellow, 105});
            }
        }
    }

    // 4b. Active Route numbered stops (drawn reverse-order so Stop #1 sits cleanly above Stop #2/#3)
    if (hasRouteGuide) {
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        for (size_t rev = logi.route.stops.size(); rev > firstIdx; --rev) {
            const size_t i = rev - 1;
            const RouteStop& st = logi.route.stops[i];
            const bool isNext = (i == firstIdx);
            const ImU32 col =
                (isNext && logi.route.autoSuggested) ? kColCyan : routeStopColor(st);
            const ImVec2 p = WorldToMap(st.x - camX, st.z - camZ, c, s, mpp, mirrorX, center);
            if (!VisibleInMap(p, center, half, useCircle, -4.0f)) {
                if (isNext || i <= firstIdx + 2) {
                    DrawEdgeChevron(dl, center, p, half, useCircle, col);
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
                if (mm.routeRevealSec > 0.34f && mm.routeRevealSec < 0.96f) {
                    DrawStopLockRipple(dl, p, rad, (mm.routeRevealSec - 0.34f) / 0.62f, col,
                                       io.DisplaySize);
                }
            }
            dl->AddCircleFilled(p, rad, IM_COL32(12, 16, 24, 245), 20);
            dl->AddCircle(p, rad, col, 20, isNext ? 2.3f : 1.7f);
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%d", st.stepNumber);
            const float nsz = isNext ? szSmall : std::max(13.0f, szSmall - 3.0f);
            const ImVec2 ts = fSmall->CalcTextSizeA(nsz, 40.0f, 0.0f, numBuf);
            dl->AddText(fSmall, nsz, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), col, numBuf);

            if (cfg.showMinimapLabels && (isNext || i == firstIdx + 1 || isFullMap)) {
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
                labels.push_back(MicroLabel{
                    p, std::to_string(st.stepNumber) + ". " + verb + Shorten(st.zoneName, 14), col,
                    isNext ? 112 : 98});
            }
        }
    } else if (cfg.showQuestZones && logi.tracked.hasTracked && logi.tracked.onCurrentMap) {
        int number = 1;
        for (const std::string& name : logi.tracked.stageZoneIds) {
            const Zone* z = level.FindZone(name);
            if (!z) continue;
            const ImVec2 p = WorldToMap(z->x - camX, z->z - camZ, c, s, mpp, mirrorX, center);
            if (!VisibleInMap(p, center, half, useCircle, -4.0f)) {
                DrawEdgeChevron(dl, center, p, half, useCircle, kColAmber);
                ++number;
                continue;
            }
            dl->AddCircleFilled(p, rActive + 1.4f, ScaleAlpha(kColAmber, 0.25f), 20);
            dl->AddCircleFilled(p, rActive * 0.86f, IM_COL32(16, 20, 28, 240), 20);
            dl->AddCircle(p, rActive * 0.92f, kColAmber, 20, 2.0f);
            char numBuf[16];
            std::snprintf(numBuf, sizeof(numBuf), "%d", number++);
            const ImVec2 ts = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, numBuf);
            dl->AddText(fSmall, szSmall, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f),
                        kColAmber, numBuf);
            if (cfg.showMinimapLabels) {
                labels.push_back(MicroLabel{p, Shorten(strings.ZoneName(*z), 16), kColAmber, 100});
            }
        }
    }

    // 4c. Active Dropped / Spilled Cargo emergency beacon (highest icon priority)
    if (droppedCargo && droppedCargo->active) {
        const ImVec2 dp = WorldToMap(droppedCargo->worldX - camX, droppedCargo->worldZ - camZ,
                                     c, s, mpp, mirrorX, center);
        if (!VisibleInMap(dp, center, half, useCircle, -4.0f)) {
            DrawEdgeChevron(dl, center, dp, half, useCircle, kColDanger);
        } else {
            drawCratePin(dp, kColDanger, true);
            if (cfg.showMinimapLabels) {
                labels.push_back(
                    MicroLabel{dp, "LOST: " + Shorten(droppedCargo->cargoName, 14), kColDanger,
                               118});
            }
        }
    }

    // Pre-compute North badge and Scale Bar footprints so micro-labels never collide with them
    ImVec2 northDir(mirrorX * s, c);
    const float nlen = std::sqrt(northDir.x * northDir.x + northDir.y * northDir.y);
    bool hasNorthBadge = false;
    ImVec2 northPos{};
    float northRad = 9.0f;
    const float northSize = std::max(14.0f, szSmall - 2.0f);
    if (nlen > 1e-4f) {
        northDir.x /= nlen;
        northDir.y /= nlen;
        hasNorthBadge = true;
        northRad = std::max(9.0f, northSize * 0.58f);
        const float northInset =
            useCircle ? (northDir.y > 0.55f ? 13.0f
                                            : (zoomStep > 0 && northDir.y < -0.65f ? 11.0f : 7.0f))
                      : 7.0f;
        northPos = useCircle ? ImVec2(center.x + northDir.x * (half - northRad - northInset),
                                      center.y + northDir.y * (half - northRad - northInset))
                             : ImVec2(pmax.x - northRad - 9.0f, pmin.y + northRad + 9.0f);
    }

    bool hasScaleBar = false;
    float scaleBarPx = 0.0f;
    std::string scaleStr;
    const float scaleFontSz = std::max(14.0f, szSmall - 2.0f);
    ImVec2 scaleTextSz{};
    ImVec2 scaleMin{};
    ImVec2 scaleMax{};
    {
        float scaleMeters = 50.0f;
        if (effZoomMeters >= 850.0f) scaleMeters = 500.0f;
        else if (effZoomMeters >= 320.0f) scaleMeters = 200.0f;
        else if (effZoomMeters >= 150.0f) scaleMeters = 100.0f;
        scaleBarPx = scaleMeters / mpp;
        if (scaleBarPx >= 24.0f && scaleBarPx <= half * 0.75f) {
            hasScaleBar = true;
            scaleStr = FormatDist(scaleMeters, metric);
            if (zoomStep == 0 && mm.adaptiveZoom.manualOverride) {
                scaleStr += " · MAN";
            }
            const float pillH = scaleFontSz + 7.5f;
            scaleTextSz = fSmall->CalcTextSizeA(scaleFontSz, 120.0f, 0.0f, scaleStr.c_str());
            const float bx = center.x - half + 12.0f;
            const float by = center.y + half - pillH - 8.0f;
            const float pillW = std::max(scaleBarPx, scaleTextSz.x) + 12.0f;
            const bool northAtBottom = useCircle && hasNorthBadge && northDir.y > 0.55f;
            scaleMin = useCircle ? ImVec2(center.x - pillW * 0.5f,
                                          northAtBottom ? (center.y + half - pillH - 44.0f)
                                                        : (center.y + half - pillH - 18.0f))
                                 : ImVec2(bx, by);
            scaleMax = ImVec2(scaleMin.x + pillW, scaleMin.y + pillH);
        }
    }

    if (cfg.showMinimapLabels && !labels.empty()) {
        std::sort(labels.begin(), labels.end(), [](const MicroLabel& a, const MicroLabel& b) {
            return a.priority > b.priority;
        });
        auto& placed = state.scratch.placedLabels;
        placed.clear();
        placed.push_back(LabelRect2D{playerScreenPos.x - 16.0f, playerScreenPos.y - 16.0f,
                                     playerScreenPos.x + 16.0f, playerScreenPos.y + 16.0f});
        if (hasNorthBadge) {
            placed.push_back(LabelRect2D{northPos.x - northRad - 3.0f, northPos.y - northRad - 3.0f,
                                         northPos.x + northRad + 3.0f,
                                         northPos.y + northRad + 3.0f});
        }
        if (hasScaleBar) {
            placed.push_back(LabelRect2D{scaleMin.x - 4.0f, scaleMin.y - 4.0f, scaleMax.x + 4.0f,
                                         scaleMax.y + 4.0f});
        }
        // Keep Service & Logistics landmark badges uncovered by neighboring micro-labels
        for (const HudZoneDrawScratch& item : visZones) {
            if (item.category != MinimapIconCategory::Service &&
                item.category != MinimapIconCategory::Logistics) {
                continue;
            }
            const float pad = MinimapIconRadiusPx(item.category, zoomStep, cfg.markerScale) + 1.5f;
            placed.push_back(LabelRect2D{item.px - pad, item.py - pad, item.px + pad, item.py + pad});
        }
        const float lblSize = std::max(14.0f, szSmall - 2.0f);
        const int maxLabels = isFullMap ? 8 : (isRegional ? 6 : 5);
        int count = 0;
        for (const MicroLabel& lb : labels) {
            if (count >= maxLabels) break;
            const ImVec2 ts = fSmall->CalcTextSizeA(lblSize, 220.0f, 0.0f, lb.text.c_str());
            const float bw = ts.x + 17.0f;
            const float bh = ts.y + 4.0f;
            ImVec2 candPos(lb.anchor.x - bw * 0.5f, lb.anchor.y - 12.0f - bh);
            const float rimPad = useCircle ? 12.0f : 8.0f;
            const float rLim = std::max(16.0f, half - rimPad);
            if (useCircle) {
                const CircularLabelPlacement pl = PlaceCircularLabelRect(
                    lb.anchor.x, lb.anchor.y, bw, bh, center.x, center.y, rLim, placed);
                if (!pl.ok) continue;
                candPos = ImVec2(pl.x, pl.y);
            } else {
                candPos.x = std::clamp(candPos.x, pmin.x + rimPad, pmax.x - rimPad - bw);
                if (candPos.y < pmin.y + rimPad + (zoomStep > 0 ? 22.0f : 0.0f)) {
                    candPos.y = lb.anchor.y + 12.0f;
                }
                if (candPos.y < pmin.y + rimPad || candPos.y + bh > pmax.y - rimPad) continue;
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
            dl->AddRectFilled(candPos, bmax, IM_COL32(14, 15, 17, 216), 2.0f);
            dl->AddRect(candPos, bmax, kColBorderStrong, 2.0f, 0, 1.0f);
            dl->AddRectFilled(ImVec2(candPos.x, candPos.y + 1.0f),
                              ImVec2(candPos.x + 2.5f, bmax.y - 1.0f), lb.accent, 0.5f);
            dl->AddText(fSmall, lblSize, ImVec2(candPos.x + 8.0f, candPos.y + 2.0f),
                        kColTextPrimary, lb.text.c_str());
            ++count;
        }
    }

    // Player chevron
    const float fx = gs.forward.x;
    const float fz = gs.forward.z;
    ImVec2 dir(mirrorX * (c * fx + s * fz), -s * fx + c * fz);
    const float dlen = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (dlen > 1e-4f) {
        dir.x /= dlen;
        dir.y /= dlen;
    } else {
        dir = ImVec2(0.0f, -1.0f);
    }
    if (isFullMap && VisibleInMap(playerScreenPos, center, half, false, 0.0f)) {
        dl->AddCircleFilled(playerScreenPos, 13.5f, ScaleAlpha(kColCyan, 0.24f), 20);
        dl->AddCircle(playerScreenPos, 13.5f, ScaleAlpha(kColCyan, 0.72f), 20, 1.4f);
    }
    if (atlasTex) {
        DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                        ImVec2(playerScreenPos.x - 18.0f, playerScreenPos.y - 18.0f),
                        ImVec2(playerScreenPos.x + 18.0f, playerScreenPos.y + 18.0f),
                        ScaleAlpha(kColCyan, isFullMap ? 0.45f : 0.25f));
        DrawAtlasSpriteRotated(dl, atlasTex, HudSprite::CompassArrow, playerScreenPos, 13.5f, dir.x,
                               dir.y, IM_COL32(252, 250, 244, 255));
    } else {
        const ImVec2 right(-dir.y, dir.x);
        const ImVec2 tip(playerScreenPos.x + dir.x * 11.5f, playerScreenPos.y + dir.y * 11.5f);
        const ImVec2 left(playerScreenPos.x - dir.x * 7.5f + right.x * 6.5f,
                          playerScreenPos.y - dir.y * 7.5f + right.y * 6.5f);
        const ImVec2 tail(playerScreenPos.x - dir.x * 4.0f, playerScreenPos.y - dir.y * 4.0f);
        const ImVec2 rightP(playerScreenPos.x - dir.x * 7.5f - right.x * 6.5f,
                            playerScreenPos.y - dir.y * 7.5f - right.y * 6.5f);
        const ImVec2 playerPoly[4] = {tip, left, tail, rightP};
        dl->AddPolyline(playerPoly, 4, IM_COL32(9, 12, 16, 245), ImDrawFlags_Closed, 3.2f);
        dl->AddConvexPolyFilled(playerPoly, 4, IM_COL32(248, 250, 252, 255));
        dl->AddPolyline(playerPoly, 4, IM_COL32(15, 23, 42, 220), ImDrawFlags_Closed, 1.1f);
    }

    if (zoomStep > 0 && !useCircle) {
        const char* zText = isFullMap ? "FULL MAP · 0" : "REGIONAL · 0";
        const float zSz = std::max(13.0f, szSmall - 3.0f);
        DrawBadge(dl, fSmall, zSz, ImVec2(pmin.x + 10.0f, pmin.y + 9.0f), zText,
                  IM_COL32(10, 14, 21, 218), kColCyan, ScaleAlpha(kColCyan, 0.55f));
    }

    if (hasNorthBadge) {
        const ImVec2 ts = fSmall->CalcTextSizeA(northSize, 40.0f, 0.0f, "N");
        dl->AddCircleFilled(northPos, northRad, IM_COL32(14, 15, 17, 228), 16);
        dl->AddCircle(northPos, northRad, kColBorderStrong, 16, 1.0f);
        dl->AddText(fSmall, northSize, ImVec2(northPos.x - ts.x * 0.5f, northPos.y - ts.y * 0.5f),
                    kColTextPrimary, "N");
    }

    // Scale bar
    if (hasScaleBar) {
        const float pillW = scaleMax.x - scaleMin.x;
        dl->AddRectFilled(scaleMin, scaleMax, IM_COL32(10, 13, 18, 212), 4.0f);
        dl->AddRect(scaleMin, scaleMax, kColBorderStrong, 4.0f, 0, 1.0f);
        const float lx = scaleMin.x + (pillW - scaleBarPx) * 0.5f;
        const float ly = scaleMax.y - 3.0f;
        dl->AddLine(ImVec2(lx, ly), ImVec2(lx + scaleBarPx, ly), kColTextPrimary, 1.4f);
        dl->AddLine(ImVec2(lx, ly - 3.0f), ImVec2(lx, ly), kColTextPrimary, 1.2f);
        dl->AddLine(ImVec2(lx + scaleBarPx, ly - 3.0f), ImVec2(lx + scaleBarPx, ly),
                    kColTextPrimary, 1.2f);
        dl->AddText(fSmall, scaleFontSz,
                    ImVec2(scaleMin.x + (pillW - scaleTextSz.x) * 0.5f, scaleMin.y + 1.0f),
                    kColTextSecondary, scaleStr.c_str());
    }

    dl->PopClipRect();

    // Outer machined instrument bezel ring (strictly >= half + 1.0f so map interior stays pure)
    if (useCircle) {
        dl->AddCircle(center, half + 4.2f, IM_COL32(14, 16, 20, 236), 80, 5.8f);
        dl->AddCircle(center, half + 1.2f, IM_COL32(236, 234, 226, 78), 80, 1.2f);
        dl->AddCircle(center, half + 7.2f, IM_COL32(236, 234, 226, 54), 80, 1.1f);
        const float northBase = std::atan2(c, mirrorX * s);
        for (int i = 0; i < 24; ++i) {
            const float a = northBase + static_cast<float>(i) * (kTwoPi / 24.0f);
            const bool cardinal = (i % 6 == 0);
            const bool mid = (i % 3 == 0);
            const float r0 = half + (cardinal ? 1.5f : (mid ? 2.4f : 3.2f));
            const float r1 = half + (cardinal ? 7.4f : (mid ? 6.6f : 5.8f));
            const ImU32 tkCol = (i == 0) ? kColAmber
                                         : (cardinal ? IM_COL32(240, 238, 230, 165)
                                                     : (mid ? IM_COL32(236, 234, 226, 95)
                                                            : IM_COL32(236, 234, 226, 48)));
            dl->AddLine(ImVec2(center.x + std::cos(a) * r0, center.y + std::sin(a) * r0),
                        ImVec2(center.x + std::cos(a) * r1, center.y + std::sin(a) * r1), tkCol,
                        cardinal ? 1.8f : 1.0f);
        }
        // Machined North pointer lug outside bezel ring
        if (nlen > 1e-4f) {
            const ImVec2 perp(-northDir.y, northDir.x);
            const ImVec2 tip(center.x + northDir.x * (half + 2.0f),
                             center.y + northDir.y * (half + 2.0f));
            const ImVec2 bL(center.x + northDir.x * (half + 9.5f) - perp.x * 4.5f,
                            center.y + northDir.y * (half + 9.5f) - perp.y * 4.5f);
            const ImVec2 bR(center.x + northDir.x * (half + 9.5f) + perp.x * 4.5f,
                            center.y + northDir.y * (half + 9.5f) + perp.y * 4.5f);
            dl->AddTriangleFilled(tip, bL, bR, kColAmber);
        }
        if (zoomStep > 0) {
            const char* zText = isFullMap ? "FULL MAP · 0" : "REGIONAL · 0";
            const float zSz = std::max(13.0f, szSmall - 3.0f);
            const ImVec2 zts = fSmall->CalcTextSizeA(zSz, 200.0f, 0.0f, zText);
            const float zw = zts.x + 18.0f;
            const float zh = zts.y + 5.0f;
            const float zy = std::max(4.0f, pmin.y - zh * 0.5f - 2.0f);
            const ImVec2 zmin(
                std::clamp(center.x - zw * 0.5f, 8.0f, io.DisplaySize.x - zw - 8.0f), zy);
            const ImVec2 zmax(zmin.x + zw, zmin.y + zh);
            DrawChamferedPanel(
                dl, zmin, zmax,
                ChamferSpec{4.0f * uiScale, 4.0f * uiScale, 6.0f * uiScale, 6.0f * uiScale},
                PanelMaterial::Carbon, 1.0f, kColCyan, false, 0, atlasTex, io.DisplaySize, false,
                true);
            dl->AddText(fSmall, zSz, ImVec2(zmin.x + 9.0f, zmin.y + 2.5f), kColCyan, zText);
            outRect.y0 = std::min(outRect.y0, zmin.y - 2.0f);
        }
    } else {
        dl->AddRect(pmin, pmax, isFullMap ? ScaleAlpha(kColCyan, 0.58f) : kColBorderStrong, 10.0f,
                    0, 1.5f);
    }

    // Curved Bezel Rim Arcs (Left = Roll Inclinometer, Right = Fuel Range) around circular minimap
    if (useCircle && cfg.showInstruments) {
        const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
        const float arcR = half + 12.8f * uiScale;
        const float rSz = std::max(14.0f, szSmall - 2.5f);
        const double nowSec = ImGui::GetTime();
        const float pulse = 0.72f + 0.28f * static_cast<float>(std::sin(nowSec * kTwoPi * 2.5));

        const float targetRoll = std::clamp(gs.rollDeg, -35.0f, 35.0f);
        const float targetPitch = std::clamp(gs.pitchDeg, -35.0f, 35.0f);
        const float targetFuelFrac =
            (gs.fuelValid && gs.fuelMax > 1.0f) ? std::clamp(gs.fuelCur / gs.fuelMax, 0.0f, 1.0f)
                                                : 1.0f;
        if (!mm.bezelInit || mm.bezelLevel != level.id || dt <= 0.001f) {
            mm.bezelLevel = level.id;
            mm.rollSpring.Snap(targetRoll);
            mm.pitchSpring.Snap(targetPitch);
            mm.fuelSpring.Snap(targetFuelFrac);
            mm.smoothRoll = mm.rollSpring.value;
            mm.smoothPitch = mm.pitchSpring.value;
            mm.smoothFuelFrac = mm.fuelSpring.value;
            mm.bezelInit = true;
        } else {
            mm.smoothRoll = mm.rollSpring.Step(targetRoll, dt, 190.0f, 22.0f);
            mm.smoothPitch = mm.pitchSpring.Step(targetPitch, dt, 190.0f, 22.0f);
            mm.smoothFuelFrac = mm.fuelSpring.Step(targetFuelFrac, dt, 120.0f, 22.0f, 0.002f, 0.01f);
        }
        const float s_smoothRoll = mm.smoothRoll;
        const float s_smoothPitch = mm.smoothPitch;
        const float s_smoothFuelFrac = mm.smoothFuelFrac;

        // Left Rim Arc (centered at PI = 9 o'clock)
        const TiltStability tilt =
            EvaluateTiltStability(gs.rollDeg, gs.rollRateDegPerSec, gs.pitchDeg);
        const bool tiltDanger = tilt.danger;
        const bool tiltWarn = tilt.warn;
        const ImU32 tiltCol =
            tiltDanger ? ScaleAlpha(kColDanger, pulse)
                       : (tiltWarn ? kColAmber : IM_COL32(203, 213, 225, 115));
        const float trackA0 = kPi - 0.56f;
        const float trackA1 = kPi + 0.56f;
        DrawArcStroke(dl, center, arcR, trackA0, trackA1, IM_COL32(255, 255, 255, 28),
                      3.2f * uiScale, 20);
        // Subtle tick notches at 0 deg, +/-15 deg, +/-25 deg
        for (float tDeg : {-25.0f, -15.0f, 0.0f, 15.0f, 25.0f}) {
            const float ta = kPi + (tDeg / 35.0f) * 0.54f;
            const float rIn = arcR - 3.0f * uiScale;
            const float rOut = arcR + 3.0f * uiScale;
            dl->AddLine(ImVec2(center.x + std::cos(ta) * rIn, center.y + std::sin(ta) * rIn),
                        ImVec2(center.x + std::cos(ta) * rOut, center.y + std::sin(ta) * rOut),
                        IM_COL32(255, 255, 255, tDeg == 0.0f ? 80 : 42), 1.0f);
        }
        const float rollNorm = std::clamp(s_smoothRoll / 35.0f, -1.0f, 1.0f);
        const float needleA = kPi + rollNorm * 0.54f;
        DrawArcStroke(dl, center, arcR, std::min(kPi, needleA), std::max(kPi, needleA), tiltCol,
                      3.6f * uiScale, 16);
        dl->AddCircleFilled(
            ImVec2(center.x + std::cos(needleA) * arcR, center.y + std::sin(needleA) * arcR),
            (tiltDanger ? 4.0f : 3.2f) * uiScale, tiltCol, 10);

        char tBuf[32];
        if (tilt.dynamicTipPredicted) {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f° TIP!", gs.rollDeg);
        } else if (tilt.pitchHazard && std::fabs(gs.rollDeg) < 12.0f) {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f° PITCH", gs.pitchDeg);
        } else {
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f°", gs.rollDeg);
        }
        const ImVec2 ts = fSmall->CalcTextSizeA(rSz, 120.0f, 0.0f, tBuf);
        const float platePadX = 5.0f * uiScale;
        const float platePadY = 2.0f * uiScale;
        const float plateW = ts.x + platePadX * 2.0f;
        const float plateH = ts.y + platePadY * 2.0f;
        const float plateX = std::max(6.0f, center.x - arcR - plateW - 6.0f * uiScale);
        const float plateY = center.y + 7.0f * uiScale;
        const ImVec2 tMin(plateX, plateY);
        const ImVec2 tMax(plateX + plateW, plateY + plateH);
        dl->AddRectFilled(tMin, tMax, IM_COL32(10, 13, 17, 198), 3.0f);
        dl->AddRect(tMin, tMax,
                    (tiltDanger || tiltWarn) ? ScaleAlpha(tiltCol, 0.72f) : kColBorderStrong, 3.0f,
                    0, 1.0f);
        dl->AddText(fSmall, rSz, ImVec2(plateX + platePadX, plateY + platePadY),
                    (tiltDanger || tiltWarn) ? tiltCol : kColTextPrimary, tBuf);
        // Compact 2-Axis Cockpit Attitude Bubble (Roll + Pitch) docked cleanly above angle plate
        const float bubbleR = 14.5f * uiScale;
        const float bubbleX = std::max(bubbleR + 8.0f, center.x - arcR - bubbleR - 10.0f * uiScale);
        const float bubbleY = std::min(center.y - bubbleR + 2.0f * uiScale, plateY - bubbleR - 4.0f);
        const ImU32 bubbleCol =
            tiltDanger ? ScaleAlpha(kColDanger, pulse) : (tiltWarn ? kColAmber : kColCyan);
        DrawAttitudeBubble(dl, ImVec2(bubbleX, bubbleY), bubbleR, s_smoothRoll, s_smoothPitch,
                           bubbleCol, tiltDanger);
        outRect.x0 = std::min(outRect.x0, std::min(plateX - 2.0f, bubbleX - bubbleR - 4.0f));

        // Right Rim Arc (centered at 0 = 3 o'clock, filling bottom -> top)
        if (gs.fuelValid && gs.fuelMax > 1.0f) {
            const float frac = s_smoothFuelFrac;
            const bool lowFuel =
                (gs.fuelRangeKm > 0.0f && logi.nearestFuelDist < 1e29f &&
                 gs.fuelRangeKm * 1000.0f < logi.nearestFuelDist * 1.3f) ||
                (frac < 0.25f && logi.nearestFuelDist >= 1e29f);
            const ImU32 fuelCol =
                frac < 0.16f ? ScaleAlpha(kColDanger, pulse)
                             : (lowFuel || frac < 0.30f ? ScaleAlpha(kColAmber, pulse)
                                                        : kColFuelYellow);
            const float fStart = 0.56f;
            const float fEnd = -0.56f;
            DrawArcStroke(dl, center, arcR, fEnd, fStart, IM_COL32(255, 255, 255, 28),
                          3.2f * uiScale, 20);
            for (float q : {0.25f, 0.50f, 0.75f}) {
                const float qa = fStart - 1.12f * q;
                dl->AddLine(ImVec2(center.x + std::cos(qa) * (arcR - 2.5f * uiScale),
                                   center.y + std::sin(qa) * (arcR - 2.5f * uiScale)),
                            ImVec2(center.x + std::cos(qa) * (arcR + 2.5f * uiScale),
                                   center.y + std::sin(qa) * (arcR + 2.5f * uiScale)),
                            IM_COL32(255, 255, 255, 42), 1.0f);
            }
            const float fTop = fStart - 1.12f * std::max(0.04f, frac);
            DrawArcStroke(dl, center, arcR, fTop, fStart,
                          ScaleAlpha(fuelCol, (lowFuel || frac < 0.25f) ? 1.0f : 0.76f),
                          3.6f * uiScale, 18);

            char fBuf[24];
            if (metric) {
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
            const float fxPos = center.x + (arcR + 5.0f * uiScale) * std::cos(0.68f);
            const float fyPos = center.y + (arcR + 5.0f * uiScale) * std::sin(0.68f);
            const ImVec2 fs = fSmall->CalcTextSizeA(rSz, 80.0f, 0.0f, fBuf);
            const float fPlateW = fs.x + platePadX * 2.0f;
            const float fPlateH = fs.y + platePadY * 2.0f;
            const float clampedFx = std::min(io.DisplaySize.x - fPlateW - 6.0f, fxPos);
            const ImVec2 fMin(clampedFx, fyPos - fPlateH * 0.5f);
            const ImVec2 fMax(clampedFx + fPlateW, fMin.y + fPlateH);
            dl->AddRectFilled(fMin, fMax, IM_COL32(10, 13, 17, 198), 3.0f);
            dl->AddRect(fMin, fMax,
                        (lowFuel || frac < 0.16f) ? ScaleAlpha(fuelCol, 0.76f)
                                                  : ScaleAlpha(kColFuelYellow, 0.36f),
                        3.0f, 0, 1.0f);
            dl->AddText(fSmall, rSz, ImVec2(fMin.x + platePadX, fMin.y + platePadY),
                        (lowFuel || frac < 0.16f) ? fuelCol : kColTextPrimary, fBuf);
            outRect.x1 = std::max(outRect.x1, fMax.x + 2.0f);
        }
    }

    // Integrated Bottom Bezel Speed + Map Chamfered Telemetry Plate (clears HANDBRAKE)
    if (cfg.showMinimapHud || cfg.showInstruments) {
        ImFont* fBold = fonts.bold ? fonts.bold : fSmall;
        const std::string spdStr = FormatSpeed(gs.speedKmh, metric);
        const float dispSpd = metric ? std::max(0.0f, gs.speedKmh)
                                     : std::max(0.0f, gs.speedKmh * 0.621371f);
        mm.speedOdo.Update(spdStr.c_str(), dispSpd, mmDt, 0.20f);
        const std::string mapPart = strings.LevelName(level.id);
        const float notchSz = std::max(15.0f, szSmall - 1.5f);
        const ImVec2 sTs = fBold->CalcTextSizeA(notchSz, 140.0f, 0.0f, spdStr.c_str());
        const float spdW = MeasureOdometerTextWidth(fBold, notchSz, spdStr.c_str());
        const ImVec2 mTs = fSmall->CalcTextSizeA(notchSz, 240.0f, 0.0f, mapPart.c_str());
        const float hudH = std::max(26.0f * uiScale, notchSz + 8.0f);
        const float speedCellW = std::max(spdW, sTs.x) + 18.0f;
        const float pillW = std::min(size + 32.0f, speedCellW + mTs.x + 28.0f);
        const float notchY = useCircle ? (pmax.y - 8.0f * uiScale)
                                       : (onBottom ? (pmin.y - hudH - 6.0f) : (pmax.y + 5.0f));
        const ImVec2 hmin(std::clamp(center.x - pillW * 0.5f, 8.0f,
                                     io.DisplaySize.x - pillW - 8.0f),
                          notchY);
        const ImVec2 hmax(hmin.x + pillW, hmin.y + hudH);

        DrawChamferedPanel(
            dl, hmin, hmax,
            ChamferSpec{8.0f * uiScale, 8.0f * uiScale, 3.0f * uiScale, 3.0f * uiScale},
            PanelMaterial::Carbon, 1.0f, kColAmber, false, blurTex, atlasTex, io.DisplaySize,
            true, true);

        const float midNotchY = hmin.y + hudH * 0.5f;
        const ImVec2 sp0(hmin.x + 6.0f, hmin.y + 3.0f);
        const ImVec2 sp1(hmin.x + 6.0f + speedCellW, hmax.y - 3.0f);
        DrawSkewedRibbon(dl, sp0, sp1, 3.5f * uiScale, IM_COL32(34, 38, 44, 225),
                         IM_COL32(20, 22, 26, 235), IM_COL32(236, 234, 226, 48), atlasTex,
                         IM_COL32(236, 184, 52, 16));
        DrawOdometerText(dl, fBold, notchSz, ImVec2(sp0.x + 9.0f, midNotchY - sTs.y * 0.5f),
                         kColTextPrimary, spdStr.c_str(), mm.speedOdo, false);

        const float mapX = sp1.x + 8.0f;
        const std::string fitMap = FitText(fSmall, notchSz, mapPart, hmax.x - 10.0f - mapX);
        const ImVec2 fms = fSmall->CalcTextSizeA(notchSz, 240.0f, 0.0f, fitMap.c_str());
        dl->AddText(fSmall, notchSz, ImVec2(mapX, midNotchY - fms.y * 0.5f), kColTextSecondary,
                    fitMap.c_str());

        const float coordTop = (onBottom && !useCircle) ? (hmin.y - 16.0f) : (hmax.y + 3.0f);
        outRect.y1 = std::max(outRect.y1, hmax.y + 3.0f);
        if (cfg.showPositionCoords && cfg.showMinimapHud) {
            char coordBuf[48];
            std::snprintf(coordBuf, sizeof(coordBuf), "X %.0f   Z %.0f", gs.position.x,
                          gs.position.z);
            const float csz = std::max(14.5f, szSmall - 3.5f);
            const ImVec2 cs = fSmall->CalcTextSizeA(csz, 200.0f, 0.0f, coordBuf);
            DrawShadowText(dl, fSmall, csz, ImVec2(center.x - cs.x * 0.5f, coordTop), kColTextMuted,
                           coordBuf);
            outRect.y1 = std::max(outRect.y1, coordTop + csz + 3.0f);
        }
    }

    return outRect;
}

ImU32 StopKindColor(RouteStopKind kind) {
    switch (kind) {
        case RouteStopKind::Pickup: return kColEmerald;
        case RouteStopKind::Dropoff: return kColAmber;
        case RouteStopKind::Accept: return kColCyan;
        case RouteStopKind::Visit: return kColSlateBlue;
    }
    return kColAmber;
}

ImU32 StopKindColor(const RouteStop& st) {
    if (st.isGateway) return kColCyan;
    if (st.isCraft) return kColViolet;
    return StopKindColor(st.kind);
}

const char* StopKindVerb(RouteStopKind kind) {
    switch (kind) {
        case RouteStopKind::Pickup: return "PICKUP";
        case RouteStopKind::Dropoff: return "DELIVER";
        case RouteStopKind::Accept: return "ACCEPT";
        case RouteStopKind::Visit: return "VISIT";
    }
    return "GO";
}

const char* StopKindVerb(const RouteStop& st) {
    if (st.isGateway) return "GATEWAY";
    if (st.isPreloadedTrailer) return st.completed ? "LOADED" : "TRAILER";
    if (st.isCraft) return st.completed ? "CRAFTED" : "CRAFT";
    return StopKindVerb(st.kind);
}

// --- Component A: Top-Center Live Scrolling Horizon Compass + Rally Co-Driver Cue ---

float DrawHorizonCompassBar(ImDrawList* dl, const GameState& gs, const SaveState& save,
                            const Config& cfg, const LevelInfo* level, const MapLogistics& logi,
                            const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                            bool showStatus, bool showQuest, HudRuntimeState& state,
                            const DroppedCargoAlert* droppedCargo = nullptr,
                            const RouteSurfaceProfile* activeSurfProf = nullptr) {
    if (!showStatus && !showQuest) return 0.0f;

    auto& csState = state.compass;
    const ImGuiIO& io = ImGui::GetIO();
    const float uiScale = std::clamp(io.DisplaySize.y / 1080.0f, 0.85f, 1.50f);
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float microSz = std::max(16.0f, szSmall - 2.5f);
    const bool metric = save.metricSystem;

    const float cx = io.DisplaySize.x * 0.5f;
    float y = std::max(28.0f * uiScale, cfg.topClearance * uiScale);

    // 1. Live Scrolling Compass Tape (smoothly interpolated at 60-144 FPS)
    if (gs.valid && (showStatus || showQuest)) {
        const float tapeW = std::min(460.0f * uiScale, io.DisplaySize.x * 0.38f);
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

        auto bearingToX = [&](float relRad) -> float {
            return cx + (relRad / kFovHalfRad) * halfW;
        };
        auto edgeFade = [&](float relRad) -> float {
            const float norm = std::fabs(relRad) / kFovHalfRad;
            if (norm <= 0.70f) return 1.0f;
            return std::clamp(1.0f - (norm - 0.70f) / 0.30f, 0.0f, 1.0f);
        };

        const float baseY = y + tapeH;
        dl->AddRectFilledMultiColor(ImVec2(cx - halfW, y), ImVec2(cx, baseY),
                                    IM_COL32(10, 12, 16, 128), IM_COL32(10, 12, 16, 212),
                                    IM_COL32(10, 12, 16, 212), IM_COL32(10, 12, 16, 128));
        dl->AddRectFilledMultiColor(ImVec2(cx, y), ImVec2(cx + halfW, baseY),
                                    IM_COL32(10, 12, 16, 212), IM_COL32(10, 12, 16, 128),
                                    IM_COL32(10, 12, 16, 128), IM_COL32(10, 12, 16, 212));
        dl->AddRectFilledMultiColor(ImVec2(cx - halfW, y), ImVec2(cx, y + 1.0f),
                                    IM_COL32(238, 236, 228, 18), IM_COL32(238, 236, 228, 48),
                                    IM_COL32(238, 236, 228, 48), IM_COL32(238, 236, 228, 18));
        dl->AddRectFilledMultiColor(ImVec2(cx, y), ImVec2(cx + halfW, y + 1.0f),
                                    IM_COL32(238, 236, 228, 48), IM_COL32(238, 236, 228, 18),
                                    IM_COL32(238, 236, 228, 18), IM_COL32(238, 236, 228, 48));
        dl->AddRectFilledMultiColor(ImVec2(cx - halfW, baseY), ImVec2(cx, baseY + 1.0f),
                                    IM_COL32(238, 236, 228, 22), IM_COL32(238, 236, 228, 68),
                                    IM_COL32(238, 236, 228, 68), IM_COL32(238, 236, 228, 22));
        dl->AddRectFilledMultiColor(ImVec2(cx, baseY), ImVec2(cx + halfW, baseY + 1.0f),
                                    IM_COL32(238, 236, 228, 68), IM_COL32(238, 236, 228, 22),
                                    IM_COL32(238, 236, 228, 22), IM_COL32(238, 236, 228, 68));
        // Machined wing-end chamfer brackets framing compass rail
        const ImU32 wingCol = IM_COL32(238, 236, 228, 66);
        dl->AddLine(ImVec2(cx - halfW + 8.0f, y + 3.0f), ImVec2(cx - halfW + 2.0f, y + 9.0f),
                    wingCol, 1.3f);
        dl->AddLine(ImVec2(cx - halfW + 2.0f, y + 9.0f), ImVec2(cx - halfW + 2.0f, baseY - 2.0f),
                    wingCol, 1.3f);
        dl->AddLine(ImVec2(cx + halfW - 8.0f, y + 3.0f), ImVec2(cx + halfW - 2.0f, y + 9.0f),
                    wingCol, 1.3f);
        dl->AddLine(ImVec2(cx + halfW - 2.0f, y + 9.0f), ImVec2(cx + halfW - 2.0f, baseY - 2.0f),
                    wingCol, 1.3f);

        // Precompute primary tape pin X positions so cardinal letters cleanly duck behind active badges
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
            const float dropAng = RelativeBearingRad(
                gs, cfg, droppedCargo->worldX - gs.position.x,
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
                    pinClear = std::min(
                        pinClear,
                        CompassLabelClearanceAlpha(tx, primaryPinX[pi], 14.0f * uiScale,
                                                   28.0f * uiScale));
                }
                const float lblAlpha = fade * pinClear;
                if (lblAlpha >= 0.05f) {
                    ImFont* lblFont = major ? fBold : fSmall;
                    const float lsz = major ? szSmall : microSz;
                    const ImVec2 ls = lblFont->CalcTextSizeA(lsz, 44.0f, 0.0f, kCardinals[idx]);
                    DrawShadowText(dl, lblFont, lsz,
                                   ImVec2(tx - ls.x * 0.5f, y + (major ? 1.0f : 3.0f)),
                                   ScaleAlpha(major ? kColTextPrimary : kColTextMuted, lblAlpha),
                                   kCardinals[idx]);
                }
                dl->AddLine(ImVec2(tx, baseY - (major ? 6.5f : 4.5f)), ImVec2(tx, baseY),
                            ScaleAlpha(kColTextSecondary, fade * 0.72f), major ? 1.4f : 1.0f);
            } else if (k % 3 == 0) {
                dl->AddLine(ImVec2(tx, baseY - 4.5f), ImVec2(tx, baseY),
                            ScaleAlpha(kColTextMuted, fade * 0.50f), 1.0f);
            } else {
                dl->AddLine(ImVec2(tx, baseY - 2.2f), ImVec2(tx, baseY),
                            ScaleAlpha(kColTextMuted, fade * 0.28f), 1.0f);
            }
        }

        // Crisp downward gold reticle triangle at center
        dl->AddTriangleFilled(ImVec2(cx, baseY + 2.0f),
                              ImVec2(cx - 4.5f * uiScale, baseY - 5.5f * uiScale),
                              ImVec2(cx + 4.5f * uiScale, baseY - 5.5f * uiScale), kColAmber);

        if (logi.hasNearestFuel) {
            const float fRel = logi.nearestFuelAngle;
            const float fx = clampTapeX(bearingToX(fRel));
            const bool fuelWarn = logi.route.lowFuelForRoute ||
                                  (gs.fuelValid && gs.fuelMax > 1.0f &&
                                   gs.fuelCur / gs.fuelMax < 0.25f);
            if (fuelWarn || std::fabs(fRel) <= kFovHalfRad * 0.90f) {
                DrawIconFuelDrop(dl, ImVec2(fx, baseY - 5.5f), fuelWarn ? 4.8f : 3.6f,
                                 fuelWarn ? kColDanger : ScaleAlpha(kColFuelYellow, 0.72f));
            }
        }

        if (logi.hasNearbyUpgrade && std::fabs(logi.nearbyUpgradeAngle) <= kFovHalfRad * 0.90f) {
            DrawShape(dl, ImVec2(clampTapeX(bearingToX(logi.nearbyUpgradeAngle)), baseY - 5.5f),
                      4.2f, kColViolet, MarkerShape::Star);
        }
        if (logi.hasNearbyWatchpoint &&
            std::fabs(logi.nearbyWatchpointAngle) <= kFovHalfRad * 0.90f) {
            DrawShape(dl, ImVec2(clampTapeX(bearingToX(logi.nearbyWatchpointAngle)), baseY - 5.5f),
                      4.4f, kColCyan, MarkerShape::TriangleUp);
        }

        if (hasRoute) {
            const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
            if (firstIdx + 1 < logi.route.stops.size()) {
                const RouteStop& st2 = logi.route.stops[firstIdx + 1];
                if (std::fabs(st2.relAngleFromPlayer) <= kFovHalfRad * 0.90f) {
                    const float x2 = clampTapeX(bearingToX(st2.relAngleFromPlayer));
                    DrawShape(dl, ImVec2(x2, baseY - 5.5f), 4.6f, StopKindColor(st2),
                              MarkerShape::Diamond);
                }
            }
            const RouteStop& st1 = logi.route.stops[firstIdx];
            const float x1 = stop1PinX;
            const ImU32 c1 = logi.route.autoSuggested ? kColCyan : StopKindColor(st1);
            const float tagW = 16.0f * uiScale;
            const float tagH = 15.0f * uiScale;
            const ImVec2 tmin(x1 - tagW * 0.5f, baseY - tagH - 1.5f);
            const ImVec2 tmax(x1 + tagW * 0.5f, baseY - 1.5f);
            DrawSkewedRibbon(dl, tmin, tmax, 2.5f * uiScale, IM_COL32(20, 24, 30, 242),
                             IM_COL32(11, 13, 17, 248), c1);
            char nbuf[8];
            std::snprintf(nbuf, sizeof(nbuf), "%d", st1.stepNumber);
            const float nsz = microSz - 1.5f;
            const ImVec2 nts = fBold->CalcTextSizeA(nsz, 30.0f, 0.0f, nbuf);
            dl->AddText(fBold, nsz,
                        ImVec2(x1 - nts.x * 0.5f, (tmin.y + tmax.y) * 0.5f - nts.y * 0.5f), c1,
                        nbuf);
        } else if (logi.tracked.hasTracked && logi.tracked.hasTargetZone) {
            const float xt = clampTapeX(bearingToX(logi.tracked.targetRelAngle));
            DrawShape(dl, ImVec2(xt, baseY - 5.5f), 5.2f, kColAmber, MarkerShape::Diamond);
        }
        if (hasDroppedPin) {
            DrawShape(dl, ImVec2(droppedPinX, baseY - 6.0f), 5.4f, kColDanger,
                      MarkerShape::Diamond);
        }

        y = baseY + 6.0f * uiScale;
    }

    // 2. Calm Single-Glance Co-Driver Action Bar (bearing arrow + action + destination + ETA)
    if (showQuest) {
        const bool hasRoute = logi.route.active && logi.route.activeStopIndex >= 0 &&
                              logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
        bool drawPill = false;
        ImU32 accentCol = kColAmber;
        std::string verbStr;
        std::string zoneStr;
        std::string cargoCountStr;
        std::string distStr;
        std::string etaStr;
        std::string activeStopKey;
        CargoVisualKind spriteKind = CargoVisualKind::Generic;
        bool hasSprite = false;
        bool isArriving = false;
        float fallbackAngle = 0.0f;
        float activeStopDist = -1.0f;
        bool isOffMap = false;

        auto& s_eta = csState.eta;
        const std::string curLvlForEta = (level && level->loaded) ? level->id : std::string{};
        if (gs.valid) {
            s_eta.Update(curLvlForEta, gs.speedKmh, dt);
        }

        if (hasRoute && gs.valid) {
            drawPill = true;
            const RouteStop& st = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
            accentCol = logi.route.autoSuggested ? kColCyan : StopKindColor(st);
            verbStr = logi.route.autoSuggested
                          ? (std::string("NEXT · ") + StopKindVerb(st))
                          : std::string(StopKindVerb(st));
            zoneStr = st.zoneName;
            activeStopDist = st.distFromPlayer;
            distStr = FormatDistCompact(st.distFromPlayer, metric);
            fallbackAngle = st.relAngleFromPlayer;
            activeStopKey = std::to_string(st.stepNumber) + ":" + st.zoneId;
            isArriving = (activeStopDist >= 0.0f && activeStopDist <= 55.0f);
            if (isArriving) {
                etaStr = "ARRIVE";
            } else {
                float etaSec = 0.0f;
                if (activeSurfProf && activeSurfProf->totalMeters >= 15.0f) {
                    etaSec = s_eta.EstimateSurfaceSeconds(activeSurfProf->tarmacMeters,
                                                          activeSurfProf->dirtMeters,
                                                          activeSurfProf->mudMeters);
                } else if (level && level->loaded && level->roadGrid && level->roadGrid->loaded() &&
                           st.legPoints.size() >= 2) {
                    const RouteSurfaceProfile prof = ComputeRouteSurfaceProfile(
                        st.legPoints, gs.position.x, gs.position.z, true, *level->roadGrid,
                        logi.activeBlockerMask, logi.builtBlockerMask);
                    if (prof.totalMeters >= 15.0f) {
                        etaSec = s_eta.EstimateSurfaceSeconds(prof.tarmacMeters, prof.dirtMeters,
                                                              prof.mudMeters);
                    }
                }
                if (etaSec <= 0.0f) {
                    etaSec = s_eta.EstimateSeconds(st.distFromPlayer);
                }
                if (etaSec > 0.0f) etaStr = "~" + RouteEtaEstimator::FormatCompact(etaSec);
            }
            if (!st.items.empty()) {
                const RouteStopItem& it = st.items[0];
                if (!it.cargoId.empty()) {
                    hasSprite = true;
                    spriteKind = ClassifyCargoVisual(it.cargoId, it.cargoName);
                    if (logi.tracked.hasTracked) {
                        for (const TrackedCargoRow& r : logi.tracked.cargoRows) {
                            if (r.cargoId == it.cargoId && r.aim > 0) {
                                const int have =
                                    std::min(r.aim, r.cur + r.onTruckPacked + r.onTruckLoose);
                                cargoCountStr =
                                    std::to_string(have) + "/" + std::to_string(r.aim);
                                break;
                            }
                        }
                    }
                    if (cargoCountStr.empty() && it.count > 0) {
                        cargoCountStr = "x" + std::to_string(it.count);
                    }
                } else if (!it.note.empty()) {
                    cargoCountStr = it.note;
                }
            }
            if (cargoCountStr.empty() && logi.route.autoSuggested &&
                !logi.route.autoSuggestedTitle.empty()) {
                cargoCountStr = Shorten(logi.route.autoSuggestedTitle, 24);
            }
        } else if (logi.tracked.hasTracked) {
            drawPill = true;
            if (!logi.tracked.onCurrentMap && !logi.tracked.mapName.empty()) {
                isOffMap = true;
                accentCol = kColWarn;
                verbStr = "SWITCH MAP";
                zoneStr = logi.tracked.mapName;
                cargoCountStr = logi.tracked.title;
            } else {
                accentCol = kColAmber;
                verbStr = logi.tracked.readyNow ? "DELIVER" : "TRACKED";
                zoneStr = logi.tracked.hasTargetZone ? logi.tracked.targetZoneName
                                                     : logi.tracked.title;
                if (logi.tracked.hasTargetZone) {
                    activeStopDist = logi.tracked.targetDist;
                    distStr = FormatDistCompact(logi.tracked.targetDist, metric);
                    fallbackAngle = logi.tracked.targetRelAngle;
                    isArriving = (activeStopDist >= 0.0f && activeStopDist <= 55.0f);
                    if (isArriving) {
                        etaStr = "ARRIVE";
                    } else {
                        const float etaSec = s_eta.EstimateSeconds(activeStopDist);
                        if (etaSec > 0.0f) {
                            etaStr = "~" + RouteEtaEstimator::FormatCompact(etaSec);
                        }
                    }
                }
                if (!logi.tracked.cargoRows.empty()) {
                    const TrackedCargoRow& r = logi.tracked.cargoRows.front();
                    if (r.kind == TrackedRowKind::Cargo) {
                        hasSprite = true;
                        spriteKind = ClassifyCargoVisual(r.cargoId, r.cargoName);
                        cargoCountStr = std::to_string(r.cur) + "/" + std::to_string(r.aim);
                    }
                }
            }
        } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
            drawPill = true;
            accentCol = kColEmerald;
            verbStr = "ONBOARD";
            zoneStr = logi.onboardSummary;
        } else if (!gs.valid) {
            drawPill = true;
            accentCol = kColWarn;
            verbStr = "STATUS";
            zoneStr = gs.error.empty() ? "Waiting for vehicle..." : gs.error;
        }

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
        if (!activeStopKey.empty() && activeStopKey != csState.lastStopKey) {
            if (!csState.lastStopKey.empty() && !csState.curZoneStr.empty() && dt > 0.001f) {
                csState.stopPulse = 0.65f;
                csState.prevVerbStr = csState.curVerbStr;
                csState.prevZoneStr = csState.curZoneStr;
                csState.stopSwapSec = dt;
            } else {
                csState.stopSwapSec = 1.0f;
            }
            csState.lastStopKey = activeStopKey;
        } else if (csState.stopSwapSec < 1.0f) {
            csState.stopSwapSec = (dt <= 0.001f) ? 1.0f : std::min(1.0f, csState.stopSwapSec + dt);
        }
        if (drawPill) {
            csState.curVerbStr = verbStr;
            csState.curZoneStr = zoneStr;
        }
        if (csState.stopPulse > 0.0f) csState.stopPulse = std::max(0.0f, csState.stopPulse - dt);

        if (drawPill) {
            if (!distStr.empty()) {
                csState.distOdo.Update(distStr.c_str(),
                                       activeStopDist >= 0.0f ? activeStopDist : 0.0f, dt, 0.24f);
            }
            const bool showMultiPips = hasRoute && logi.route.stops.size() >= 2;
            const float pillH = std::max(43.0f * uiScale, szReg + 17.0f);
            const float maxPillW = std::min(760.0f * uiScale, io.DisplaySize.x * 0.60f);
            const float padX = 14.0f * uiScale;
            const float leftW = 34.0f * uiScale;
            const float spriteW = hasSprite ? (38.0f * uiScale) : 0.0f;
            const float verbTextW = fBold->CalcTextSizeA(microSz, 160.0f, 0.0f, verbStr.c_str()).x;
            const float verbBoxW = verbTextW + 18.0f * uiScale;
            const float zoneW = fBold->CalcTextSizeA(szReg, 360.0f, 0.0f, zoneStr.c_str()).x;
            const float cntW =
                cargoCountStr.empty()
                    ? 0.0f
                    : fBold->CalcTextSizeA(szSmall, 180.0f, 0.0f, cargoCountStr.c_str()).x +
                          12.0f + (!hasSprite ? 12.0f : 0.0f);
            const float lockW = logi.route.locked ? (22.0f * uiScale) : 0.0f;
            const float etaW =
                etaStr.empty()
                    ? 0.0f
                    : fSmall->CalcTextSizeA(microSz, 90.0f, 0.0f, etaStr.c_str()).x + 8.0f;
            const float distTextW =
                distStr.empty() ? 0.0f : MeasureOdometerTextWidth(fBold, szReg, distStr.c_str());
            const float distW = distStr.empty() ? 0.0f : (distTextW + etaW + 22.0f);

            const float desiredW = padX * 2.0f + leftW + verbBoxW + 10.0f + zoneW + spriteW + cntW +
                                   distW + lockW + 16.0f;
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
            const ImU32 effAccent = ScaleAlpha(accentCol, accentBoost);

            DrawChamferedPanel(
                dl, pmin, pmax,
                ChamferSpec{4.0f * uiScale, 14.0f * uiScale, 4.0f * uiScale, 14.0f * uiScale},
                PanelMaterial::Carbon, 1.0f, effAccent, true, blurTex, atlasTex, io.DisplaySize,
                true, true);

            const bool swapping = (csState.stopSwapSec < 0.30f && !csState.prevZoneStr.empty());
            if (swapping) {
                DrawShimmerSweep(dl, pmin, pmax, csState.stopSwapSec / 0.30f, effAccent, 0.22f);
            }

            float cursorX = pmin.x + padX;
            const float midY = pmin.y + pillH * 0.5f - (showMultiPips ? 1.0f : 0.0f);

            // Calm Directional Cell (bearing arrow toward active stop, or portal when off-map)
            if (isOffMap) {
                DrawIconPortal(dl, ImVec2(cursorX + 10.0f, midY), 8.0f, accentCol, atlasTex);
                cursorX += 26.0f * uiScale;
            } else {
                const ImVec2 b0(cursorX, pmin.y + 6.0f * uiScale);
                const ImVec2 b1(cursorX + 26.0f * uiScale, pmax.y - 6.0f * uiScale);
                DrawSkewedRibbon(dl, b0, b1, 4.5f * uiScale, IM_COL32(22, 25, 30, 225),
                                 IM_COL32(11, 13, 16, 238), ScaleAlpha(accentCol, 0.48f), atlasTex,
                                 ScaleAlpha(accentCol, 0.15f));
                if (activeStopKey != csState.arrowStopKey || dt <= 0.001f) {
                    csState.smoothArrowRad = fallbackAngle;
                    csState.arrowStopKey = activeStopKey;
                } else {
                    const float aDiff = std::remainder(fallbackAngle - csState.smoothArrowRad, kTwoPi);
                    csState.smoothArrowRad = std::remainder(
                        csState.smoothArrowRad + aDiff * ExpSmoothAlpha(dt, 14.0f), kTwoPi);
                }
                const float waitPulse =
                    !gs.valid ? (0.48f + 0.52f * std::sin(static_cast<float>(ImGui::GetTime()) * 3.8f))
                              : 1.0f;
                DrawBearingArrow(dl, ImVec2((b0.x + b1.x) * 0.5f, midY), 6.5f,
                                 csState.smoothArrowRad,
                                 ScaleAlpha(isArriving ? kColEmerald : accentCol, waitPulse));
                cursorX = b1.x + 10.0f * uiScale;
            }

            // Right reserved space (Distance + Live Smoothed ETA + Machined Padlock sprite)
            float rightX = pmax.x - padX;
            if (logi.route.locked) {
                rightX -= 17.0f * uiScale;
                DrawIconLock(dl, ImVec2(rightX + 7.5f * uiScale, midY), 7.2f * uiScale, kColWarn,
                             atlasTex);
                rightX -= 8.0f * uiScale;
            }
            if (!etaStr.empty()) {
                const ImVec2 es = fSmall->CalcTextSizeA(microSz, 90.0f, 0.0f, etaStr.c_str());
                rightX -= es.x;
                dl->AddText(fBold, microSz, ImVec2(rightX, midY - es.y * 0.5f),
                            isArriving ? kColEmerald : kColTextMuted, etaStr.c_str());
                rightX -= 7.0f;
            }
            if (!distStr.empty()) {
                const ImVec2 ds = fBold->CalcTextSizeA(szReg, 100.0f, 0.0f, distStr.c_str());
                const float dw = std::max(ds.x, distTextW);
                rightX -= dw;
                DrawOdometerText(dl, fBold, szReg, ImVec2(rightX, midY - ds.y * 0.5f),
                                 isArriving ? kColEmerald : kColTextPrimary, distStr.c_str(),
                                 csState.distOdo, true);
                rightX -= 11.0f;
                dl->AddLine(ImVec2(rightX, pmin.y + 8.0f), ImVec2(rightX, pmax.y - 8.0f),
                            kColDivider, 1.0f);
                rightX -= 10.0f;
            }

            // Center Slanted Action Verb Ribbon + Bold Target + 3D Isometric Cargo + Count
            const ImVec2 vs = fBold->CalcTextSizeA(microSz, 160.0f, 0.0f, verbStr.c_str());
            const ImVec2 v0(cursorX, midY - (microSz + 7.0f) * 0.5f);
            const ImVec2 v1(cursorX + verbBoxW, midY + (microSz + 7.0f) * 0.5f);
            DrawSkewedRibbon(dl, v0, v1, 4.5f * uiScale, ScaleAlpha(accentCol, 0.28f),
                             ScaleAlpha(accentCol, 0.16f), ScaleAlpha(accentCol, 0.58f), atlasTex,
                             ScaleAlpha(accentCol, 0.14f));
            dl->AddText(fBold, microSz,
                        ImVec2(v0.x + (verbBoxW - vs.x) * 0.5f, midY - vs.y * 0.5f),
                        accentCol, verbStr.c_str());
            cursorX = v1.x + 10.0f * uiScale;

            const float availCenter = std::max(30.0f, rightX - cursorX - spriteW - cntW);
            const std::string fitZone = FitText(fBold, szReg, zoneStr, availCenter);
            const ImVec2 fzs = fBold->CalcTextSizeA(szReg, 400.0f, 0.0f, fitZone.c_str());
            if (swapping) {
                const float swapEase = hud_motion::EaseOutCubic(csState.stopSwapSec / 0.30f);
                const float travel = std::min(szReg * 0.85f, 18.0f);
                const std::string fitPrev = FitText(fBold, szReg, csState.prevZoneStr, availCenter);
                const ImVec2 pzs = fBold->CalcTextSizeA(szReg, 400.0f, 0.0f, fitPrev.c_str());
                dl->PushClipRect(ImVec2(cursorX - 2.0f, pmin.y + 4.0f),
                                 ImVec2(cursorX + availCenter + 2.0f, pmax.y - 4.0f), true);
                DrawShadowText(dl, fBold, szReg,
                               ImVec2(cursorX, midY - pzs.y * 0.5f - swapEase * travel),
                               ScaleAlpha(kColTextMuted, 1.0f - swapEase), fitPrev.c_str());
                DrawShadowText(dl, fBold, szReg,
                               ImVec2(cursorX, midY - fzs.y * 0.5f + (1.0f - swapEase) * travel),
                               ScaleAlpha(kColTextPrimary, swapEase), fitZone.c_str());
                dl->PopClipRect();
            } else {
                DrawShadowText(dl, fBold, szReg, ImVec2(cursorX, midY - fzs.y * 0.5f),
                               kColTextPrimary, fitZone.c_str());
            }
            cursorX += fzs.x + 10.0f;

            if (hasSprite && cursorX + 32.0f * uiScale <= rightX) {
                const float spW = 32.0f * uiScale;
                const float spH = 28.0f * uiScale;
                if (atlasTex) {
                    DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                                    ImVec2(cursorX - 4.0f, midY - spH * 0.65f),
                                    ImVec2(cursorX + spW + 4.0f, midY + spH * 0.65f),
                                    ScaleAlpha(accentCol, 0.22f));
                }
                DrawCargoSprite(dl, spriteKind,
                                ImVec2(cursorX, midY - spH * 0.5f),
                                ImVec2(cursorX + spW, midY + spH * 0.5f), 1.0f, atlasTex);
                cursorX += spW + 6.0f * uiScale;
            }
            if (!cargoCountStr.empty() && cursorX + 18.0f <= rightX) {
                if (!hasSprite) {
                    dl->AddLine(ImVec2(cursorX - 2.0f, midY - 6.0f * uiScale),
                                ImVec2(cursorX - 2.0f, midY + 6.0f * uiScale),
                                ScaleAlpha(kColBorderStrong, 0.75f), 1.0f);
                    cursorX += 8.0f;
                }
                const std::string fitCnt =
                    FitText(fBold, szSmall, cargoCountStr, rightX - cursorX);
                const ImVec2 fcs = fBold->CalcTextSizeA(szSmall, 180.0f, 0.0f, fitCnt.c_str());
                dl->AddText(fBold, szSmall, ImVec2(cursorX, midY - fcs.y * 0.5f),
                            kColTextSecondary, fitCnt.c_str());
            }

            // Compact Multi-Stop Step Progress Pips (only when >= 2 stops)
            if (showMultiPips) {
                const float pipPulse =
                    1.0f + 0.14f * std::sin(static_cast<float>(ImGui::GetTime()) * 4.5f) +
                    0.12f * (csState.stopPulse / 0.65f);
                DrawMultiStopPips(dl, ImVec2(pmax.x - 16.0f * uiScale, pmax.y - 3.6f),
                                  static_cast<int>(logi.route.stops.size()),
                                  logi.route.activeStopIndex, kColEmerald, accentCol, pipPulse);
            }

            y = pmax.y + 6.0f;
        }

        // 3. Crisp Actionable Alert Strips (priority-capped at max 2 so windshield stays clean)
        int drawnAlertCount = 0;
        constexpr int kMaxAlerts = 2;
        auto drawAlertPill = [&](const std::string& msg, ImU32 col, bool withArrow, float ang) {
            if (drawnAlertCount >= kMaxAlerts) return;
            ++drawnAlertCount;
            const float asz = microSz;
            const ImVec2 ts = fBold->CalcTextSizeA(asz, 460.0f, 0.0f, msg.c_str());
            const float aw = ts.x + (withArrow ? 42.0f : 26.0f);
            const float ah = asz + 9.0f;
            const ImVec2 amin(cx - aw * 0.5f, y);
            const ImVec2 amax(cx + aw * 0.5f, y + ah);
            DrawChamferedPanel(dl, amin, amax,
                               ChamferSpec{3.0f * uiScale, 10.0f * uiScale, 3.0f * uiScale,
                                           10.0f * uiScale},
                               PanelMaterial::Carbon, 1.0f, col, true, blurTex, atlasTex,
                               io.DisplaySize, false, true);
            float tx = amin.x + 14.0f;
            if (withArrow) {
                DrawBearingArrow(dl, ImVec2(amin.x + 18.0f, amin.y + ah * 0.5f), 5.4f, ang, col);
                tx += 17.0f;
            }
            // Lift luminance on danger-red text for crisp readability on dark carbon panels
            const ImU32 textCol = (col == kColDanger) ? IM_COL32(252, 148, 140, 255) : col;
            dl->AddText(fBold, asz, ImVec2(tx, amin.y + (ah - ts.y) * 0.5f), textCol, msg.c_str());
            y = amax.y + 4.0f;
        };

        if (droppedCargo && droppedCargo->active && gs.valid) {
            const float dropAng = RelativeBearingRad(
                gs, cfg, droppedCargo->worldX - gs.position.x,
                droppedCargo->worldZ - gs.position.z);
            std::string dmsg = "CARGO DROPPED · " + Shorten(droppedCargo->cargoName, 20);
            if (droppedCargo->lostCount > 1) {
                dmsg += " x" + std::to_string(droppedCargo->lostCount);
            }
            dmsg += " · " + FormatDistCompact(droppedCargo->distMeters, metric);
            drawAlertPill(dmsg, kColDanger, true, dropAng);
        }
        if (logi.route.isOffRoute && gs.valid) {
            const float backAng = RelativeBearingRad(
                gs, cfg, logi.route.backToRouteX - gs.position.x,
                logi.route.backToRouteZ - gs.position.z);
            drawAlertPill("OFF ROUTE · " + FormatDistCompact(logi.route.offRouteMeters, metric) +
                              " back to road",
                          kColWarn, true, backAng);
        }
        if (logi.tracked.lockedContractMismatch && !logi.tracked.lockedContractTitle.empty()) {
            drawAlertPill("LOCKED ON: " + Shorten(logi.tracked.lockedContractTitle, 26) +
                              " · Alt+L unlock",
                          kColWarn, false, 0.0f);
        }
        if (logi.route.lowFuelForRoute) {
            std::string fmsg = "LOW FUEL FOR ROUTE";
            if (logi.hasNearestFuel) {
                const std::string src = logi.nearestFuelLabel.empty()
                                            ? std::string("Fuel")
                                            : Shorten(logi.nearestFuelLabel, 18);
                fmsg += " · " + src + " " + FormatDistCompact(logi.nearestFuelDist, metric);
            }
            drawAlertPill(fmsg, kColDanger, logi.hasNearestFuel, logi.nearestFuelAngle);
        }
        const bool showAfterDrop =
            gs.valid && logi.afterDrop.valid && logi.afterDrop.dropDistMeters <= 95.0f &&
            !logi.afterDrop.summary.empty();
        if (showAfterDrop) {
            std::string adMsg = "AFTER DROP · " + logi.afterDrop.summary;
            if (logi.afterDrop.hasNextPos && logi.afterDrop.distFromDropMeters > 15.0f) {
                adMsg += " · " + FormatDistCompact(logi.afterDrop.distFromDropMeters, metric);
            }
            drawAlertPill(adMsg, logi.afterDrop.isNextStage ? kColAmber : kColCyan,
                          logi.afterDrop.hasNextPos, logi.afterDrop.nextRelAngle);
        }
        // Suppress redundant READY TO DELIVER when already <=95m at the dropoff showing AFTER DROP
        if (logi.tracked.readyNow && !showAfterDrop) {
            const std::string dest = logi.tracked.readyZoneName.empty()
                                         ? logi.tracked.targetZoneName
                                         : logi.tracked.readyZoneName;
            std::string rmsg = "READY TO DELIVER";
            if (!dest.empty()) rmsg += " -> " + dest;
            drawAlertPill(rmsg, kColEmerald, false, 0.0f);
        }
        // Single zero-clutter Drive-By Discovery nudge ONLY when passing right beside (<=180m)
        // an uncollected Upgrade or undiscovered Watchtower!
        if (gs.valid) {
            const bool closeUpg = logi.hasNearbyUpgrade && logi.nearbyUpgradeDist <= 180.0f;
            const bool closeWp = logi.hasNearbyWatchpoint && logi.nearbyWatchpointDist <= 180.0f;
            if (closeUpg && (!closeWp || logi.nearbyUpgradeDist <= logi.nearbyWatchpointDist)) {
                drawAlertPill("UPGRADE NEARBY · " +
                                  FormatDistCompact(logi.nearbyUpgradeDist, metric),
                              kColViolet, true, logi.nearbyUpgradeAngle);
            } else if (closeWp) {
                drawAlertPill("WATCHTOWER NEARBY · " +
                                  FormatDistCompact(logi.nearbyWatchpointDist, metric),
                              kColCyan, true, logi.nearbyWatchpointAngle);
            }
        }
    }
    return y;
}

// --- Component B: Dynamic-Width Bottom-Center Visual Rig & Cargo Bay Schematic ---

void DrawRigCargoBay(ImDrawList* dl, const SaveState& save, const Config& cfg,
                     const StringTable& strings, const MapLogistics& logi, const UiFonts& fonts,
                     ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                     HudRuntimeState& state) {
    const TrackedJobSummary& tj = logi.tracked;
    const bool hasContent =
        tj.hasTracked || save.totalCarriedUnits > 0 || tj.capacityKnown || logi.onboardHold;

    auto& bayState = state.cargoBay;
    const ImGuiIO& io = ImGui::GetIO();
    const float uiScale = std::clamp(io.DisplaySize.y / 1080.0f, 0.85f, 1.50f);
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const float targetAlpha = hasContent ? 1.0f : 0.0f;
    if (dt <= 0.001f) bayState.bayAlpha = targetAlpha;
    else bayState.bayAlpha += (targetAlpha - bayState.bayAlpha) * ExpSmoothAlpha(dt, 11.0f);
    const float s_bayAlpha = bayState.bayAlpha;
    if (s_bayAlpha <= 0.02f || !hasContent) return;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float cntSz = std::max(17.5f, szSmall - 1.0f);
    const float subSz = std::max(15.5f, szSmall - 2.5f);
    const bool metric = save.metricSystem;

    // Respect SnowRunner's native bottom-left (Fuel/Damage) and bottom-right (Gearbox) HUDs
    float leftBound = 216.0f * uiScale;
    float rightBound = io.DisplaySize.x - 258.0f * uiScale;
    if (mapRect.drawn && mapRect.y1 > io.DisplaySize.y - 170.0f * uiScale) {
        if (cfg.minimapCorner == 3) {
            leftBound = std::max(leftBound, mapRect.x1 + 14.0f * uiScale);
        } else if (cfg.minimapCorner == 2) {
            rightBound = std::min(rightBound, mapRect.x0 - 14.0f * uiScale);
        }
    }
    const float availW = rightBound - leftBound;
    if (availW < 180.0f * uiScale) return;

    // Build visual carried cargo spans (packed crates first, then loose/unpacked crates
    // rendered with an amber unstrapped accent so drivers immediately see unpacked cargo)
    struct CarriedSpan {
        CargoVisualKind sprite;
        int slots;
        bool loose = false;
    };
    std::vector<CarriedSpan> packedSpans;
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.packedCount <= 0) continue;
        const int perUnit = std::max(1, strings.CargoSlots(cid));
        const CargoVisualKind sp = ClassifyCargoVisual(cid, strings.CargoName(cid));
        for (int u = 0; u < cc.packedCount; ++u) {
            packedSpans.push_back(CarriedSpan{sp, perUnit, false});
        }
    }
    for (const auto& [cid, cc] : save.carriedCargos) {
        if (cc.looseCount <= 0) continue;
        const int perUnit = std::max(1, strings.CargoSlots(cid));
        const CargoVisualKind sp = ClassifyCargoVisual(cid, strings.CargoName(cid));
        for (int u = 0; u < cc.looseCount; ++u) {
            packedSpans.push_back(CarriedSpan{sp, perUnit, true});
        }
    }

    const int bedCap = tj.truckCapacitySlots > 0
                           ? tj.truckCapacitySlots
                           : (save.truckCargoCapacity > 0
                                  ? save.truckCargoCapacity
                                  : (tj.capacitySlots > 0 && !tj.trailerAttached ? tj.capacitySlots
                                                                                 : 2));
    const int trlCap = tj.trailerCapacitySlots > 0 ? tj.trailerCapacitySlots
                                                   : save.trailerCargoCapacity;
    const int shownBed = std::clamp(bedCap, 1, 4);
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
    const ImVec2 capSz = fBold->CalcTextSizeA(cntSz, 60.0f, 0.0f, capBuf);

    // Exact measured rig width (38x28 truck cab + beveled bed slots + cap)
    float rigW = 14.0f * uiScale + 40.0f * uiScale;  // pad + cab
    rigW += static_cast<float>(shownBed) * (slotW + slotGap);
    if (shownTrl > 0) {
        rigW += 9.0f * uiScale + static_cast<float>(shownTrl) * (slotW + slotGap);
    }
    rigW += 6.0f + capSz.x + 12.0f * uiScale;

    // Gather active mission chips & measure exact content widths (zero-alloc scratch reuse)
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
    struct ChipSpec {
        const TrackedCargoRow* row;
        std::string cnt;
        std::string sub;
        float width;
    };
    std::vector<ChipSpec> chips;
    chips.reserve(3);
    auto buildSub = [&](const TrackedCargoRow& row) -> std::string {
        if (row.kind != TrackedRowKind::Cargo) return row.cargoName;
        if (row.hasLocalSource) {
            const std::string withDist =
                row.sourceZoneName + " · " + FormatDistCompact(row.sourceDist, metric);
            const float availTxt = maxChipW - iconBoxW - 18.0f * uiScale;
            if (fSmall->CalcTextSizeA(subSz, 300.0f, 0.0f, withDist.c_str()).x <= availTxt) {
                return withDist;
            }
            return row.sourceZoneName;
        }
        if (!row.remoteMapName.empty()) return "-> " + row.remoteMapName;
        if (!row.unlockQuestTitle.empty()) return "Unlock: " + row.unlockQuestTitle;
        return row.cargoName;
    };

    float chipsTotalW = 0.0f;
    for (size_t i = 0; i < activeRowIdx.size() && i < 3; ++i) {
        const TrackedCargoRow& row = tj.cargoRows[activeRowIdx[i]];
        ChipSpec cs;
        cs.row = &row;
        if (row.kind == TrackedRowKind::Cargo) {
            const int onT = row.onTruckPacked + row.onTruckLoose;
            char buf[32];
            if (onT > 0) std::snprintf(buf, sizeof(buf), "%d/%d +%d", row.cur, row.aim, onT);
            else std::snprintf(buf, sizeof(buf), "%d/%d", row.cur, row.aim);
            cs.cnt = buf;
            cs.sub = buildSub(row);
        } else {
            const bool hitched = (row.kind == TrackedRowKind::Trailer && row.onTruckPacked > 0);
            cs.cnt = hitched ? "HITCHED" : (row.kind == TrackedRowKind::Trailer ? "TOW" : "REPAIR");
            cs.sub = row.cargoName;
        }
        const float wCnt = fBold->CalcTextSizeA(cntSz, 140.0f, 0.0f, cs.cnt.c_str()).x;
        const float wSub = fSmall->CalcTextSizeA(subSz, 240.0f, 0.0f, cs.sub.c_str()).x;
        cs.width = std::min(maxChipW, iconBoxW + 8.0f * uiScale + std::max(wCnt, wSub) + 16.0f * uiScale);
        if (chips.size() >= 2 && rigW + chipsTotalW + cs.width + 48.0f > availW) break;
        chipsTotalW += cs.width;
        chips.push_back(std::move(cs));
    }

    float rightSectionW = 0.0f;
    if (!chips.empty()) {
        rightSectionW = 12.0f * uiScale + chipsTotalW +
                        (doneCount > 0 ? 38.0f * uiScale : 6.0f * uiScale);
    } else if (doneCount > 0) {
        rightSectionW = 54.0f * uiScale;
    } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
        const std::string line = "CARGO: " + logi.onboardSummary;
        rightSectionW = 16.0f * uiScale +
                        std::min(250.0f * uiScale, fSmall->CalcTextSizeA(subSz, 250.0f, 0.0f, line.c_str()).x) +
                        12.0f * uiScale;
    } else if (!tj.fallbackSummary.empty()) {
        rightSectionW = 16.0f * uiScale +
                        std::min(240.0f * uiScale, fSmall->CalcTextSizeA(subSz, 240.0f, 0.0f, tj.fallbackSummary.c_str()).x) +
                        12.0f * uiScale;
    }

    const bool hasEyebrow =
        tj.hasTracked ||
        (!tj.hasTracked && logi.route.active && logi.route.autoSuggested &&
         !logi.route.autoSuggestedTitle.empty());
    const float minBayW = hasEyebrow ? (230.0f * uiScale) : (130.0f * uiScale);
    const float targetW =
        std::clamp(rigW + rightSectionW, minBayW, std::min(760.0f * uiScale, availW));
    auto& s_ringAnim = bayState.ringAnim;
    if (save.lastLevel != bayState.bayLevel) {
        bayState.bayW = 0.0f;
        bayState.bayWidthOla.Reset();
        bayState.lastCarriedUnits = -1;
        bayState.loadPulseSec = 1.0f;
        s_ringAnim.clear();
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
    const float bayY = io.DisplaySize.y - bayH - 14.0f * uiScale;

    // Docked Chamfered Header Eyebrow & Skewed Hazard Overload / Unpacked Tag
    const bool isTrueOverload = tj.overpackSlots > 0;
    const int looseUnits = isTrueOverload ? tj.overpackSlots : save.totalLooseUnits;
    float rightTabW = 0.0f;
    if (looseUnits > 0) {
        char obuf[32];
        if (isTrueOverload) {
            std::snprintf(obuf, sizeof(obuf), "+%d OVERLOAD", looseUnits);
        } else {
            std::snprintf(obuf, sizeof(obuf), "+%d UNPACKED", looseUnits);
        }
        const ImVec2 ots = fBold->CalcTextSizeA(subSz, 150.0f, 0.0f, obuf);
        const float ow = ots.x + 16.0f;
        const float oh = subSz + 6.0f;
        rightTabW = ow + 10.0f;
        const ImVec2 omin(bayX + bayW - ow - 4.0f, bayY - oh - 2.0f);
        const ImVec2 omax(bayX + bayW - 4.0f, bayY - 2.0f);
        const ImU32 tagTop = isTrueOverload ? ScaleAlpha(kColWarn, 0.96f * s_bayAlpha)
                                            : ScaleAlpha(kColAmber, 0.94f * s_bayAlpha);
        const ImU32 tagBot = isTrueOverload ? ScaleAlpha(IM_COL32(198, 92, 28, 245), s_bayAlpha)
                                            : ScaleAlpha(IM_COL32(176, 122, 24, 242), s_bayAlpha);
        DrawSkewedRibbon(dl, omin, omax, 4.0f * uiScale, tagTop, tagBot,
                         ScaleAlpha(IM_COL32(255, 224, 178, 120), s_bayAlpha), atlasTex,
                         ScaleAlpha(IM_COL32(20, 12, 6, 70), s_bayAlpha));
        dl->AddText(fBold, subSz, ImVec2(omin.x + 8.0f, omin.y + (oh - ots.y) * 0.5f),
                    ScaleAlpha(kColBgRecessed, s_bayAlpha), obuf);
    }
    const bool showAutoEye = !tj.hasTracked && logi.route.active && logi.route.autoSuggested &&
                             !logi.route.autoSuggestedTitle.empty();
    if (tj.hasTracked || showAutoEye) {
        std::string eye;
        ImU32 eyeAccent = kColAmber;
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
            eyeAccent = kColCyan;
        }
        const float maxEyeW = std::max(60.0f, bayW - rightTabW - 6.0f);
        const std::string fitEye = FitText(fSmall, subSz, eye, maxEyeW - 30.0f);
        const ImVec2 ets = fSmall->CalcTextSizeA(subSz, maxEyeW, 0.0f, fitEye.c_str());
        const float ew = std::min(maxEyeW, ets.x + 32.0f);
        const float eh = subSz + 6.0f;
        const ImVec2 emin(bayX + 6.0f, bayY - eh - 2.0f);
        const ImVec2 emax(bayX + 6.0f + ew, bayY - 2.0f);
        DrawChamferedPanel(dl, emin, emax,
                           ChamferSpec{5.0f * uiScale, 10.0f * uiScale, 0.0f, 0.0f},
                           PanelMaterial::Carbon, s_bayAlpha, eyeAccent, true, blurTex, atlasTex,
                           io.DisplaySize, false, true);
        dl->AddCircleFilled(ImVec2(emin.x + 10.0f, emin.y + eh * 0.5f), 2.5f * uiScale,
                            ScaleAlpha(eyeAccent, s_bayAlpha), 10);
        dl->AddText(fSmall, subSz, ImVec2(emin.x + 19.0f, emin.y + (eh - ets.y) * 0.5f),
                    ScaleAlpha(kColTextPrimary, s_bayAlpha), fitEye.c_str());
    }

    const ImVec2 pmin(bayX, bayY);
    const ImVec2 pmax(bayX + bayW, bayY + bayH);
    DrawChamferedPanel(
        dl, pmin, pmax,
        ChamferSpec{12.0f * uiScale, 12.0f * uiScale, 3.0f * uiScale, 3.0f * uiScale},
        PanelMaterial::Carbon, s_bayAlpha, kColAmber, false, blurTex, atlasTex, io.DisplaySize,
        true, true);
    if (atlasTex) {
        const float tw = std::min(bayW * 0.45f, 160.0f * uiScale);
        DrawAtlasSprite(dl, atlasTex, HudSprite::TopoHeaderAccent,
                        ImVec2(pmax.x - tw, pmin.y + 1.0f), ImVec2(pmax.x - 1.0f, pmax.y - 1.0f),
                        ScaleAlpha(IM_COL32(255, 255, 255, 28), s_bayAlpha));
    }
    if (loadPulseActive) {
        DrawShimmerSweep(dl, pmin, pmax, loadPulseT, kColEmerald, 0.20f * s_bayAlpha);
    }

    const float midY = bayY + bayH * 0.5f;
    float lx = bayX + (rightSectionW <= 1.0f
                           ? std::max(12.0f * uiScale, (bayW - (rigW - 26.0f * uiScale)) * 0.5f)
                           : 12.0f * uiScale);
    DrawMiniTruckCab(dl, ImVec2(lx, midY - 14.0f * uiScale),
                     ImVec2(lx + 38.0f * uiScale, midY + 14.0f * uiScale), s_bayAlpha, atlasTex);
    lx += 40.0f * uiScale;

    std::vector<int> spanSlots;
    spanSlots.reserve(packedSpans.size());
    for (const CarriedSpan& sp : packedSpans) spanSlots.push_back(sp.slots);
    const RackAssignment rackAssign = AssignCargoSpansToRacks(spanSlots, shownBed, shownTrl);

    auto drawSlotRack = [&](int count, float startX, const std::vector<size_t>& indices) -> float {
        float x = startX;
        int rem = count;
        for (size_t idx : indices) {
            const CarriedSpan& sp = packedSpans[idx];
            if (sp.slots > rem) continue;
            const float bw = sp.slots * slotW + (sp.slots - 1) * slotGap;
            const ImVec2 s0(x, midY - slotH * 0.5f);
            const ImVec2 s1(x + bw, midY + slotH * 0.5f);
            const ImU32 slotAccent = sp.loose ? kColWarn : kColSlateBlue;
            DrawChamferedPanel(dl, s0, s1, ChamferSpec{3.0f, 3.0f, 3.0f, 3.0f},
                               PanelMaterial::Carbon, s_bayAlpha, slotAccent, false, 0, atlasTex,
                               io.DisplaySize, false, true);
            if (sp.loose) {
                // Distinct warm amber tint + crisp unstrapped corner pip for loose cargo
                dl->AddRectFilled(s0, s1, ScaleAlpha(IM_COL32(240, 154, 42, 34), s_bayAlpha), 2.0f);
                dl->AddRect(s0, s1, ScaleAlpha(kColWarn, 0.92f * s_bayAlpha), 2.0f, 0, 1.4f);
            } else {
                dl->AddRect(s0, s1, ScaleAlpha(kColSlateBlue, 0.72f * s_bayAlpha), 2.0f, 0, 1.1f);
            }
            if (loadPulseActive) {
                const float slotGlowA = std::sin(loadPulseT * kPi) * 0.65f * s_bayAlpha;
                dl->AddRect(s0, s1, ScaleAlpha(kColEmerald, slotGlowA), 2.5f, 0, 1.8f);
            }
            DrawCargoSprite(dl, sp.sprite, ImVec2(s0.x + 2.0f, s0.y + 1.5f),
                            ImVec2(s1.x - 2.0f, s1.y - 1.5f), s_bayAlpha, atlasTex);
            if (sp.loose) {
                dl->AddCircleFilled(ImVec2(s1.x - 4.0f, s0.y + 4.0f), 2.3f * uiScale,
                                    ScaleAlpha(kColWarn, s_bayAlpha), 8);
            }
            x += bw + slotGap;
            rem -= sp.slots;
        }
        while (rem > 0) {
            const ImVec2 s0(x, midY - slotH * 0.5f);
            const ImVec2 s1(x + slotW, midY + slotH * 0.5f);
            dl->AddRectFilled(s0, s1, ScaleAlpha(IM_COL32(8, 10, 13, 232), s_bayAlpha), 2.5f);
            dl->AddLine(ImVec2(s0.x + 2.0f, s0.y + 1.5f), ImVec2(s1.x - 2.0f, s0.y + 1.5f),
                        ScaleAlpha(IM_COL32(0, 0, 0, 180), s_bayAlpha), 1.5f);
            dl->AddRect(s0, s1, ScaleAlpha(kColBorderStrong, 0.65f * s_bayAlpha), 2.5f, 0, 1.0f);
            x += slotW + slotGap;
            --rem;
        }
        return x;
    };

    lx = drawSlotRack(shownBed, lx, rackAssign.bedIndices);
    if (shownTrl > 0) {
        dl->AddLine(ImVec2(lx, midY), ImVec2(lx + 7.0f * uiScale, midY),
                    ScaleAlpha(kColTextMuted, s_bayAlpha), 2.0f);
        lx += 9.0f * uiScale;
        lx = drawSlotRack(shownTrl, lx, rackAssign.trailerIndices);
    }

    const int shownCap =
        (tj.capacityKnown && tj.capacitySlots > 0) ? tj.capacitySlots : (shownBed + shownTrl);
    const int shownOcc =
        (tj.capacityKnown && tj.capacitySlots > 0) ? tj.occupiedSlots : save.totalCarriedUnits;
    const bool overBedCap = (shownCap > 0 && shownOcc > shownCap);
    const ImU32 capCol = (tj.overpackSlots > 0 || tj.cargoUnknown)
                             ? kColWarn
                             : ((save.totalLooseUnits > 0 || overBedCap) ? kColAmber
                                                                        : kColTextPrimary);
    dl->AddText(fBold, cntSz, ImVec2(lx + 5.0f, midY - capSz.y * 0.5f),
                ScaleAlpha(capCol, s_bayAlpha), capBuf);
    lx += capSz.x + 12.0f * uiScale;

    if (rightSectionW <= 1.0f) return;

    const float rightAreaStart = lx;
    const float rightAreaEnd = pmax.x - 10.0f * uiScale;
    if (rightAreaEnd - rightAreaStart < 36.0f * uiScale) return;

    dl->AddLine(ImVec2(rightAreaStart, pmin.y + 8.0f), ImVec2(rightAreaStart, pmax.y - 8.0f),
                ScaleAlpha(kColDivider, s_bayAlpha), 1.0f);
    float rx = rightAreaStart + 12.0f * uiScale;

    if (!chips.empty()) {
        for (size_t i = 0; i < chips.size(); ++i) {
            const ChipSpec& cs = chips[i];
            const TrackedCargoRow& row = *cs.row;

            if (row.kind == TrackedRowKind::Cargo) {
                const float dFrac = row.aim > 0 ? static_cast<float>(row.cur) / row.aim : 0.0f;
                const int onT = row.onTruckPacked + row.onTruckLoose;
                const float oFrac =
                    row.aim > 0 ? static_cast<float>(std::min(onT, std::max(0, row.aim - row.cur))) /
                                      row.aim
                                : 0.0f;
                const float targetTotalFrac = std::clamp(dFrac + oFrac, 0.0f, 1.0f);
                const std::string ringKey = row.cargoId + "#" + std::to_string(i);
                float& curAnim = s_ringAnim[ringKey];
                if (dt <= 0.001f) curAnim = targetTotalFrac;
                else curAnim += (targetTotalFrac - curAnim) * ExpSmoothAlpha(dt, 9.0f);
                const float animOnboard = std::max(0.0f, curAnim - dFrac);
                const bool readyFull = (row.aim > 0 && row.cur + onT >= row.aim);

                // Clean stacked 3D isometric sprite + slanted segmented progress bar
                if (atlasTex) {
                    DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft,
                                    ImVec2(rx - 2.0f, midY - 18.0f * uiScale),
                                    ImVec2(rx + iconBoxW, midY + 12.0f * uiScale),
                                    ScaleAlpha(readyFull ? kColEmerald : kColAmber,
                                               0.20f * s_bayAlpha));
                }
                DrawCargoSprite(dl, ClassifyCargoVisual(row.cargoId, row.cargoName),
                                ImVec2(rx, midY - 17.0f * uiScale),
                                ImVec2(rx + iconBoxW - 2.0f * uiScale, midY + 9.0f * uiScale),
                                s_bayAlpha, atlasTex);
                DrawSegmentedProgressBar(
                    dl, ImVec2(rx, midY + 11.5f * uiScale),
                    ImVec2(rx + iconBoxW - 3.0f * uiScale, midY + 15.5f * uiScale),
                    std::min(dFrac, curAnim), animOnboard, std::clamp(row.aim, 1, 6),
                    ScaleAlpha(IM_COL32(236, 234, 226, 62), s_bayAlpha),
                    ScaleAlpha(kColEmerald, s_bayAlpha),
                    ScaleAlpha(readyFull ? kColEmerald : kColSlateBlue, s_bayAlpha),
                    1.5f * uiScale);

                const float tx = rx + iconBoxW + 8.0f * uiScale;
                const float tw = std::max(28.0f, rx + cs.width - tx - 8.0f);
                const std::string fitCnt = FitText(fBold, cntSz, cs.cnt, tw);
                dl->AddText(fBold, cntSz, ImVec2(tx, midY - cntSz + 1.0f),
                            ScaleAlpha(readyFull ? kColEmerald
                                                 : (onT > 0 ? kColSlateBlue : kColTextPrimary),
                                       s_bayAlpha),
                            fitCnt.c_str());
                dl->AddText(fSmall, subSz, ImVec2(tx, midY + 1.5f),
                            ScaleAlpha(kColTextSecondary, s_bayAlpha),
                            FitText(fSmall, subSz, cs.sub, tw).c_str());
            } else {
                const bool hitched = (row.kind == TrackedRowKind::Trailer && row.onTruckPacked > 0);
                const ImU32 ic = ScaleAlpha(hitched ? kColEmerald : kColAmber, s_bayAlpha);
                DrawIconTowTruck(dl, ImVec2(rx + iconBoxW * 0.5f, midY), 10.5f * uiScale, ic,
                                 atlasTex);
                const float tx = rx + iconBoxW + 8.0f * uiScale;
                const float tw = std::max(28.0f, rx + cs.width - tx - 4.0f);
                dl->AddText(fBold, cntSz, ImVec2(tx, midY - cntSz + 0.5f), ic, cs.cnt.c_str());
                dl->AddText(fSmall, subSz, ImVec2(tx, midY + 1.5f),
                            ScaleAlpha(kColTextSecondary, s_bayAlpha),
                            FitText(fSmall, subSz, cs.sub, tw).c_str());
            }
            rx += cs.width;
        }
        if (doneCount > 0 && rightAreaEnd - rx >= 28.0f * uiScale) {
            DrawIconCheck(dl, ImVec2(rx + 8.0f, midY), 7.5f, ScaleAlpha(kColEmerald, s_bayAlpha),
                          atlasTex);
            char dbuf[12];
            std::snprintf(dbuf, sizeof(dbuf), "%d", doneCount);
            dl->AddText(fBold, cntSz, ImVec2(rx + 20.0f, midY - cntSz * 0.5f),
                        ScaleAlpha(kColEmerald, s_bayAlpha), dbuf);
        }
    } else if (doneCount > 0) {
        DrawIconCheck(dl, ImVec2(rx + 8.0f, midY), 7.5f, ScaleAlpha(kColEmerald, s_bayAlpha),
                      atlasTex);
        char dbuf[16];
        std::snprintf(dbuf, sizeof(dbuf), "%d done", doneCount);
        dl->AddText(fBold, subSz, ImVec2(rx + 20.0f, midY - subSz * 0.5f),
                    ScaleAlpha(kColEmerald, s_bayAlpha), dbuf);
    } else if (logi.onboardHold && !logi.onboardSummary.empty()) {
        const std::string line = "CARGO: " + logi.onboardSummary;
        dl->AddText(fSmall, subSz, ImVec2(rx, midY - subSz * 0.5f),
                    ScaleAlpha(kColEmerald, s_bayAlpha),
                    FitText(fSmall, subSz, line, rightAreaEnd - rx).c_str());
    } else if (!tj.fallbackSummary.empty()) {
        dl->AddText(fSmall, subSz, ImVec2(rx, midY - subSz * 0.5f),
                    ScaleAlpha(kColTextSecondary, s_bayAlpha),
                    FitText(fSmall, subSz, tj.fallbackSummary, rightAreaEnd - rx).c_str());
    }
}

// --- Component C: Top-Left Minimalist Dispatch Sheet (only visible when stopped) ---

void DrawStoppedDrawer(ImDrawList* dl, float anim, float openTimeSec, const SaveState& save,
                       const Config& cfg, const MapLogistics& logi, const UiFonts& fonts,
                       ImTextureID blurTex, ImTextureID atlasTex, const MinimapRect& mapRect,
                       HudRuntimeState& state, const RoutePlannerState* planner = nullptr) {
    if (anim <= 0.02f) return;
    const bool haveWh = logi.warehouseAlert.active;
    const bool haveGw = logi.gatewayAlert.active;
    const bool haveNearby = !logi.nearbyItems.empty();
    const bool haveStops = logi.route.active && logi.route.stops.size() > 1;
    if (!haveWh && !haveGw && !haveNearby && logi.quickWins.empty() && !haveStops &&
        !logi.hasNearbyUpgrade) {
        return;
    }

    const ImGuiIO& io = ImGui::GetIO();
    const float uiScale = std::clamp(io.DisplaySize.y / 1080.0f, 0.85f, 1.50f);
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float titleSz = std::max(17.5f, szSmall - 1.0f);
    const float subSz = std::max(15.5f, szSmall - 2.5f);
    const bool metric = save.metricSystem;

    // Cubic ease-out slide from top-left
    const float inv = 1.0f - std::clamp(anim, 0.0f, 1.0f);
    const float ease = 1.0f - inv * inv * inv;

    const bool minimapOnLeft = mapRect.drawn && (cfg.minimapCorner == 1 || cfg.minimapCorner == 3);
    const float baseX = 18.0f * uiScale;
    const float baseTopY = (minimapOnLeft && cfg.minimapCorner == 1)
                               ? (mapRect.y1 + 12.0f * uiScale)
                               : std::max(28.0f * uiScale, cfg.topClearance * uiScale);
    const float x = baseX - (1.0f - ease) * 10.0f * uiScale;
    const float topY = baseTopY - (1.0f - ease) * 12.0f * uiScale;
    const float width = 382.0f * uiScale;
    float maxY = io.DisplaySize.y - 246.0f * uiScale;
    if (minimapOnLeft && cfg.minimapCorner == 3) {
        maxY = std::min(maxY, mapRect.y0 - 12.0f * uiScale);
    }
    if (maxY - topY < 140.0f * uiScale) return;

    auto rowProg = [&](size_t idx) -> float {
        if (openTimeSec <= 0.001f) return 1.0f;
        return hud_motion::StaggerProgress(openTimeSec, idx, 0.055f, 0.18f);
    };

    ImDrawListSplitter splitter;
    splitter.Split(dl, 2);
    splitter.SetCurrentChannel(dl, 1);

    const float pad = 12.0f * uiScale;
    const float lx = x + pad;
    const float rx = x + width - pad;
    float cy = topY + pad + 2.0f;

    // 1. Tactical Dispatch Rows with Slanted Rank Ribbons & 3D Cargo Sprites
    if (!logi.quickWins.empty() || haveNearby) {
        const bool useQW = !logi.quickWins.empty();
        const char* hdr = logi.onboardHold
                              ? "ONBOARD DELIVERIES"
                              : (useQW ? "EN-ROUTE DISPATCH" : "OPEN NEARBY");
        // Slanted gold header pip
        DrawSkewedRibbon(dl, ImVec2(lx, cy + 3.0f), ImVec2(lx + 9.0f, cy + subSz - 2.0f),
                         2.5f * uiScale, ScaleAlpha(kColAmber, ease),
                         ScaleAlpha(IM_COL32(190, 140, 32, 235), ease), 0);
        dl->AddText(fBold, subSz, ImVec2(lx + 14.0f, cy), ScaleAlpha(kColAmber, ease), hdr);
        const ImVec2 hsz = fBold->CalcTextSizeA(subSz, 200.0f, 0.0f, hdr);
        const ImVec2 hks = fSmall->CalcTextSizeA(subSz, 100.0f, 0.0f, "ALT+1-4");
        dl->AddText(fSmall, subSz, ImVec2(rx - hks.x - 10.0f, cy + (hsz.y - hks.y) * 0.5f),
                    ScaleAlpha(kColTextMuted, ease), "ALT+1-4");
        cy += subSz + 7.0f;

        if (save.cargoTelemetryRead && !save.cargoTelemetryValid && useQW &&
            cy + subSz + 6.0f < maxY - 28.0f) {
            dl->AddText(fSmall, subSz, ImVec2(lx, cy), ScaleAlpha(kColWarn, ease),
                        "Cargo telemetry N/A · F6 probe");
            cy += subSz + 5.0f;
        }

        if (useQW) {
            const size_t n = std::min<size_t>(logi.quickWins.size(), 3);
            for (size_t i = 0; i < n; ++i) {
                const float rowH = titleSz + subSz + 13.0f;
                if (cy + rowH > maxY - 32.0f) break;
                const float rProg = rowProg(i);
                const float rA = ease * rProg;
                const float rowOffX = -(1.0f - rProg) * 8.0f * uiScale;
                const TripSuggestion& qw = logi.quickWins[i];
                const ImU32 bcol = ScaleAlpha(qw.selected ? kColEmerald : TripBadgeColor(qw.badge), rA);

                DrawHairline(dl, lx, rx, cy, rA);
                if (qw.selected || i == 0) {
                    const ImU32 glowCol = qw.selected ? bcol : ScaleAlpha(bcol, 0.45f);
                    if (atlasTex) {
                        DrawAtlasSprite(dl, atlasTex, HudSprite::LeftAccentGlow,
                                        ImVec2(x + 1.0f, cy + 1.0f),
                                        ImVec2(x + width * 0.65f, cy + rowH),
                                        ScaleAlpha(glowCol, (qw.selected ? 0.34f : 0.20f) * rA));
                    } else {
                        dl->AddRectFilled(ImVec2(x + 1.0f, cy + 1.0f),
                                          ImVec2(x + width - 1.0f, cy + rowH),
                                          ScaleAlpha(glowCol, 0.10f * rA));
                    }
                    dl->AddRectFilled(ImVec2(x + 1.0f, cy + 2.0f),
                                      ImVec2(x + 4.0f, cy + rowH - 2.0f), glowCol, 0.5f);
                }

                const float inY = cy + 5.0f;
                char kbuf[8];
                std::snprintf(kbuf, sizeof(kbuf), "%d", qw.rank);
                const ImVec2 rb0(lx + 2.0f + rowOffX, inY + 1.0f);
                const ImVec2 rb1(lx + 19.0f * uiScale + rowOffX, inY + titleSz);
                DrawSkewedRibbon(dl, rb0, rb1, 2.5f * uiScale,
                                 qw.selected ? ScaleAlpha(bcol, 0.32f * rA)
                                             : ScaleAlpha(IM_COL32(34, 38, 44, 210), rA),
                                 qw.selected ? ScaleAlpha(bcol, 0.18f * rA)
                                             : ScaleAlpha(IM_COL32(18, 20, 24, 220), rA),
                                 qw.selected ? ScaleAlpha(bcol, 0.68f * rA)
                                             : ScaleAlpha(kColBorder, rA));
                const ImVec2 kts = fBold->CalcTextSizeA(subSz, 24.0f, 0.0f, kbuf);
                dl->AddText(fBold, subSz,
                            ImVec2((rb0.x + rb1.x - kts.x) * 0.5f,
                                   (rb0.y + rb1.y - kts.y) * 0.5f),
                            qw.selected ? bcol : ScaleAlpha(kColTextSecondary, rA), kbuf);

                float tx = rb1.x + 8.0f * uiScale;
                const float titleMidY = inY + titleSz * 0.5f;
                if (qw.isVehicleRecovery) {
                    DrawIconTowTruck(dl, ImVec2(tx + 10.0f * uiScale, titleMidY + 1.0f),
                                     9.0f * uiScale, bcol, atlasTex);
                    tx += 26.0f * uiScale;
                } else if (qw.hasPickup && !qw.cargoId.empty()) {
                    DrawCargoSprite(dl, ClassifyCargoVisual(qw.cargoId, qw.cargoName),
                                    ImVec2(tx, inY - 2.0f),
                                    ImVec2(tx + 28.0f * uiScale, inY + titleSz + 4.0f), rA,
                                    atlasTex);
                    tx += 32.0f * uiScale;
                }

                const float dispM = qw.totalTripMeters > 0.0f ? qw.totalTripMeters : qw.dropoffDist;
                const std::string dstr = FormatDistCompact(dispM, metric);
                const ImVec2 ds = fBold->CalcTextSizeA(subSz, 80.0f, 0.0f, dstr.c_str());
                dl->AddText(fBold, subSz, ImVec2(rx - ds.x, titleMidY - ds.y * 0.5f),
                            ScaleAlpha(kColTextSecondary, rA), dstr.c_str());

                dl->AddText(fBold, titleSz, ImVec2(tx, inY), ScaleAlpha(kColTextPrimary, rA),
                            FitText(fBold, titleSz, qw.questTitle,
                                    std::max(24.0f, rx - 8.0f - ds.x - tx))
                                .c_str());

                // Single FitText call without pre-Shorten so there are never double ellipses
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

                const float subY = inY + titleSz + 3.0f;
                const float dotW = DrawSlotDots(
                    dl, ImVec2(rx - std::max(1, qw.slots) * 8.0f, subY + 4.5f),
                    qw.hasLogs ? 0 : qw.slots, ScaleAlpha(kColTextMuted, rA));
                const float subX = rb1.x + 8.0f * uiScale;
                dl->AddText(fSmall, subSz, ImVec2(subX, subY),
                            ScaleAlpha(kColTextSecondary, 0.88f * rA),
                            FitText(fSmall, subSz, sub,
                                    std::max(24.0f, rx - 8.0f - dotW - subX))
                                .c_str());

                cy += rowH;
            }
        } else {
            const size_t n = std::min<size_t>(logi.nearbyItems.size(), 3);
            for (size_t i = 0; i < n; ++i) {
                const float rowH = titleSz + subSz + 10.0f;
                if (cy + rowH > maxY - 32.0f) break;
                const float rProg = rowProg(i);
                const float rA = ease * rProg;
                const float rowOffX = -(1.0f - rProg) * 8.0f * uiScale;
                const OpenPin& p = logi.nearbyItems[i];
                const ImU32 bcol = ScaleAlpha(
                    p.sharesTrackedCargo ? kColEmerald : (p.onRoute ? kColCyan : kColTextSecondary),
                    rA);
                DrawHairline(dl, lx, rx, cy, rA);
                dl->AddRectFilled(ImVec2(x + 1.0f, cy + 4.0f),
                                  ImVec2(x + 3.0f, cy + rowH - 4.0f), bcol, 0.5f);

                const std::string dstr = FormatDistCompact(p.dist, metric);
                const ImVec2 ds = fBold->CalcTextSizeA(subSz, 80.0f, 0.0f, dstr.c_str());
                dl->AddText(fBold, subSz, ImVec2(rx - ds.x, cy + 5.0f),
                            ScaleAlpha(kColTextSecondary, rA), dstr.c_str());
                const float nx = lx + 4.0f + rowOffX;
                dl->AddText(fBold, titleSz, ImVec2(nx, cy + 4.0f),
                            ScaleAlpha(kColTextPrimary, rA),
                            FitText(fBold, titleSz, p.questTitle,
                                    std::max(24.0f, rx - 6.0f - ds.x - nx))
                                .c_str());
                const std::string sub = p.cargos.empty()
                                            ? p.nonCargoSummary
                                            : (p.cargos[0].cargoName + " x" +
                                               std::to_string(p.cargos[0].remaining));
                dl->AddText(fSmall, subSz, ImVec2(nx, cy + 5.0f + titleSz),
                            ScaleAlpha(kColTextMuted, rA),
                            FitText(fSmall, subSz, sub, std::max(24.0f, rx - nx - 6.0f)).c_str());
                cy += rowH;
            }
        }
        cy += 4.0f;
    }

    // 2. Queued Route Stops #2+ (Collapse consecutive identical stops into one group line)
    if (haveStops && logi.route.activeStopIndex >= 0 && cy + subSz * 2.0f + 18.0f < maxY - 30.0f) {
        DrawHairline(dl, lx, rx, cy, ease);
        cy += 6.0f;
        std::string hdr = "NEXT STOPS";
        if (logi.route.hasBundled && logi.route.savedMeters >= 50.0f) {
            hdr += " · SAVED " + FormatDistCompact(logi.route.savedMeters, metric);
        }
        dl->AddText(fBold, subSz, ImVec2(lx, cy), ScaleAlpha(kColEmerald, ease), hdr.c_str());
        cy += subSz + 4.0f;

        auto& pendingIdx = state.scratch.pendingStopIdx;
        pendingIdx.clear();
        for (size_t i = static_cast<size_t>(logi.route.activeStopIndex + 1);
             i < logi.route.stops.size(); ++i) {
            if (!logi.route.stops[i].completed) pendingIdx.push_back(i);
        }

        int shown = 0;
        const float spineX = lx + 7.0f;
        const float firstNodeY = cy + subSz * 0.5f;
        float lastNodeY = firstNodeY;
        for (size_t i = 0; i < pendingIdx.size() && shown < 3;) {
            if (cy + subSz + 6.0f > maxY - 30.0f) break;
            const RouteStop& st = logi.route.stops[pendingIdx[i]];
            size_t j = i + 1;
            while (j < pendingIdx.size() && logi.route.stops[pendingIdx[j]].kind == st.kind &&
                   logi.route.stops[pendingIdx[j]].zoneName == st.zoneName) {
                ++j;
            }
            const size_t groupCount = j - i;
            const ImU32 sc = ScaleAlpha(StopKindColor(st), ease);
            const std::string dstr = FormatDistCompact(st.distFromPlayer, metric);
            const ImVec2 ds = fBold->CalcTextSizeA(subSz, 70.0f, 0.0f, dstr.c_str());
            dl->AddText(fBold, subSz, ImVec2(rx - ds.x, cy), ScaleAlpha(kColTextMuted, ease),
                        dstr.c_str());

            const float ny = cy + subSz * 0.5f;
            if (shown > 0) {
                dl->AddLine(ImVec2(spineX, lastNodeY + 4.0f), ImVec2(spineX, ny - 4.0f),
                            ScaleAlpha(kColBorderStrong, 0.7f * ease), 1.3f);
            }
            dl->AddCircleFilled(ImVec2(spineX, ny), 3.6f, sc, 10);
            lastNodeY = ny;

            std::string numTxt =
                (groupCount > 1)
                    ? (std::to_string(st.stepNumber) + "-" +
                       std::to_string(logi.route.stops[pendingIdx[j - 1]].stepNumber))
                    : std::to_string(st.stepNumber);
            dl->AddText(fBold, subSz, ImVec2(lx + 15.0f, cy), sc, numTxt.c_str());
            const float numW = fBold->CalcTextSizeA(subSz, 50.0f, 0.0f, numTxt.c_str()).x;
            std::string line = std::string(StopKindVerb(st)) + "  " + st.zoneName;
            if (groupCount > 1) line += " (" + std::to_string(groupCount) + "x)";
            const float lineX = lx + 15.0f + numW + 8.0f;
            dl->AddText(fSmall, subSz, ImVec2(lineX, cy), ScaleAlpha(kColTextSecondary, ease),
                        FitText(fSmall, subSz, line, rx - ds.x - lineX - 8.0f).c_str());
            cy += subSz + 4.0f;
            ++shown;
            i = j;
        }
        if (shown >= 2 && lastNodeY > firstNodeY + 6.0f) {
            const float pulseFrac =
                std::fmod(static_cast<float>(ImGui::GetTime()) * 0.65f, 1.0f);
            const float py = firstNodeY + (lastNodeY - firstNodeY) * pulseFrac;
            dl->AddCircleFilled(ImVec2(spineX, py), 5.2f, ScaleAlpha(kColEmerald, 0.24f * ease), 10);
            dl->AddCircleFilled(ImVec2(spineX, py), 2.6f, ScaleAlpha(kColEmerald, 0.88f * ease), 10);
        }
    }

    // 3. Warehouse or Gateway Proximity Sub-Card
    if (haveWh && cy + subSz * 2.2f + 16.0f < maxY - 30.0f) {
        DrawHairline(dl, lx, rx, cy, ease);
        cy += 6.0f;
        const WarehouseAlert& wa = logi.warehouseAlert;
        DrawIconWarehouse(dl, ImVec2(lx + 9.5f, cy + subSz * 0.75f), 8.2f,
                          ScaleAlpha(kColEmerald, ease), atlasTex);
        const std::string whHdr =
            wa.zoneName + " (" + FormatDistCompact(wa.dist, metric) + ")";
        dl->AddText(fBold, subSz, ImVec2(lx + 24.0f, cy), ScaleAlpha(kColEmerald, ease),
                    FitText(fBold, subSz, whHdr, rx - (lx + 24.0f)).c_str());
        cy += subSz + 3.0f;
        std::string stocks;
        for (size_t i = 0; i < wa.suppliedCargoNames.size(); ++i) {
            if (i > 0) stocks += ", ";
            stocks += wa.suppliedCargoNames[i];
        }
        dl->AddText(fSmall, subSz, ImVec2(lx + 24.0f, cy), ScaleAlpha(kColTextSecondary, ease),
                    FitText(fSmall, subSz, stocks, rx - (lx + 24.0f)).c_str());
        cy += subSz + 5.0f;
    } else if (haveGw && cy + subSz * 2.2f + 16.0f < maxY - 30.0f) {
        DrawHairline(dl, lx, rx, cy, ease);
        cy += 6.0f;
        const GatewayAlert& ga = logi.gatewayAlert;
        DrawIconPortal(dl, ImVec2(lx + 9.5f, cy + subSz * 0.75f), 8.2f,
                       ScaleAlpha(kColSlateBlue, ease), atlasTex);
        const std::string gwHdr =
            "Gateway -> " + ga.destMapName + " (" + FormatDistCompact(ga.dist, metric) + ")";
        dl->AddText(fBold, subSz, ImVec2(lx + 24.0f, cy), ScaleAlpha(kColSlateBlue, ease),
                    FitText(fBold, subSz, gwHdr, rx - (lx + 24.0f)).c_str());
        cy += subSz + 3.0f;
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
        dl->AddText(fSmall, subSz, ImVec2(lx + 24.0f, cy), ScaleAlpha(kColTextSecondary, ease),
                    FitText(fSmall, subSz, needs, rx - (lx + 24.0f)).c_str());
        cy += subSz + 5.0f;
    }

    // 4. Tactile Recessed Keycap Footer (lights up active modes sharply)
    DrawHairline(dl, lx, rx, cy + 2.0f, ease);
    cy += 8.0f;
    const bool autoOn = (planner != nullptr && planner->autoBundle);
    const bool lockOn = (planner != nullptr && planner->locked) || logi.route.locked;
    const bool overOn = (planner != nullptr && planner->allowOverpack);
    struct KeyHint {
        const char* cap;
        const char* act;
        ImU32 activeCol;
    };
    const KeyHint kHints[4] = {
        {"ALT+A", "Auto", autoOn ? kColEmerald : 0},
        {"ALT+L", "Lock", lockOn ? kColAmber : 0},
        {"ALT+O", "Overload", overOn ? kColWarn : 0},
        {"F12", "Board", 0},
    };
    float kx = lx;
    const float keySz = std::max(14.0f, subSz - 2.0f);
    const float capH = keySz + 5.0f;
    const float footMidY = cy + capH * 0.5f;
    for (int hi = 0; hi < 4; ++hi) {
        const KeyHint& kh = kHints[hi];
        const ImU32 keyCol = kh.activeCol ? ScaleAlpha(kh.activeCol, ease)
                                          : ScaleAlpha(kColTextPrimary, ease);
        const ImU32 actCol = kh.activeCol ? ScaleAlpha(kh.activeCol, ease)
                                          : ScaleAlpha(kColTextMuted, ease);
        const ImVec2 kSz = fBold->CalcTextSizeA(keySz, 80.0f, 0.0f, kh.cap);
        const ImVec2 aSz = fSmall->CalcTextSizeA(keySz, 90.0f, 0.0f, kh.act);
        const float capW = kSz.x + 8.0f;
        if (kx + capW + aSz.x + 6.0f > rx) break;
        const ImVec2 c0(kx, cy);
        const ImVec2 c1(kx + capW, cy + capH);
        dl->AddRectFilled(c0, c1,
                          kh.activeCol ? ScaleAlpha(kh.activeCol, 0.16f * ease)
                                       : ScaleAlpha(IM_COL32(8, 10, 13, 210), ease),
                          2.0f);
        dl->AddRect(c0, c1,
                    kh.activeCol ? ScaleAlpha(kh.activeCol, 0.65f * ease)
                                 : ScaleAlpha(kColBorder, ease),
                    2.0f, 0, 1.0f);
        dl->AddText(fBold, keySz, ImVec2(c0.x + 4.0f, footMidY - kSz.y * 0.5f), keyCol, kh.cap);
        kx += capW + 4.0f;
        dl->AddText(fSmall, keySz, ImVec2(kx, footMidY - aSz.y * 0.5f), actCol, kh.act);
        kx += aSz.x + 8.0f;
    }
    cy += capH + pad;

    splitter.SetCurrentChannel(dl, 0);
    DrawChamferedPanel(dl, ImVec2(x, topY), ImVec2(x + width, cy),
                       ChamferSpec{4.0f * uiScale, 16.0f * uiScale, 4.0f * uiScale,
                                   16.0f * uiScale},
                       PanelMaterial::Topo, ease, kColAmber, false, blurTex, atlasTex,
                       io.DisplaySize, true, false);
    if (atlasTex) {
        DrawAtlasSprite(dl, atlasTex, HudSprite::TopoHeaderAccent,
                        ImVec2(x + width - 190.0f * uiScale, topY + 2.0f),
                        ImVec2(x + width - 14.0f * uiScale, topY + 42.0f * uiScale),
                        ScaleAlpha(IM_COL32(255, 255, 255, 42), ease));
    }
    // Top gold rule cleanly respecting right 45-deg chamfer
    dl->AddLine(ImVec2(x + 4.0f * uiScale, topY + 1.5f),
                ImVec2(x + width - 16.0f * uiScale, topY + 1.5f),
                ScaleAlpha(kColAmber, 0.88f * ease), 2.2f);
    splitter.Merge(dl);
}

// --- Component D: Visual F12 Dispatch Board ---

ImU32 LifecycleColor(MissionLifecycle lc) {
    switch (lc) {
        case MissionLifecycle::Tracked: return kColAmber;
        case MissionLifecycle::PickedUp: return kColEmerald;
        case MissionLifecycle::ContractReady: return kColCyan;
        case MissionLifecycle::AvailableAtGiver: return kColSlateBlue;
        case MissionLifecycle::Locked: return kColWarn;
        case MissionLifecycle::Completed: return kColTextMuted;
    }
    return kColTextMuted;
}

int LifecycleSectionId(MissionLifecycle lc) {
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

const char* LifecycleSectionTitle(MissionLifecycle lc) {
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

ImU32 StatusBadgeColor(QuestStatus st, bool sharesCargo, bool onRoute) {
    if (st == QuestStatus::Tracked) return kColAmber;
    if (sharesCargo) return kColEmerald;
    if (onRoute) return kColCyan;
    if (st == QuestStatus::Active) return kColAmber;
    if (st == QuestStatus::Contract) return kColSlateBlue;
    return kColTextMuted;
}

ImU32 InfraColor(const std::string& infra) {
    if (infra == "BRIDGE" || infra == "ROADBLOCK") return kColWarn;
    if (infra.rfind("UNLOCKS", 0) == 0) return kColViolet;
    return kColTextSecondary;
}

const char* VehicleKindBadge(const WorldVehicleEntry& v) {
    if (IsWaterTankVehicle(v)) return "WATER TANKER";
    if (v.kind == "fuel_trailer") return "FUEL TRAILER";
    if (v.kind == "service_trailer") return "SERVICE TRAILER";
    if (v.kind == "truck") return "WORLD TRUCK";
    if (v.kind == "trailer") return "TRAILER";
    return "VEHICLE";
}

ImU32 VehicleKindColor(const WorldVehicleEntry& v) {
    if (IsWaterTankVehicle(v)) return kColCyan;
    if (v.kind == "fuel_trailer") return kColFuelYellow;
    if (v.kind == "service_trailer") return kColEmerald;
    if (v.kind == "truck") return kColCyan;
    return kColTextSecondary;
}

void DrawMissionColumn(ImDrawList* dl, const std::vector<const MissionBoardEntry*>& items,
                       size_t begin, size_t end, float x0, float x1, float yTop, float yMax,
                       const SaveState& save, ImFont* fReg, ImFont* fSmall, float szReg,
                       float szSmall, float bsz) {
    float ry = yTop;
    bool haveSection = false;
    int section = -1;
    for (size_t i = begin; i < end; ++i) {
        const MissionBoardEntry& e = *items[i];
        const int sec = LifecycleSectionId(e.lifecycle);
        if (!haveSection || sec != section) {
            if (ry + szSmall + 12.0f > yMax) break;
            section = sec;
            haveSection = true;
            ry += 4.0f;
            dl->AddText(fSmall, szSmall, ImVec2(x0, ry), LifecycleColor(e.lifecycle),
                        LifecycleSectionTitle(e.lifecycle));
            ry += szSmall + 4.0f;
        }
        if (ry + szReg + szSmall + 14.0f > yMax) break;

        const ImU32 lc = LifecycleColor(e.lifecycle);
        float tx = x0;
        dl->AddCircleFilled(ImVec2(tx + 4.0f, ry + szReg * 0.5f), 3.5f, lc, 10);
        tx += 14.0f;
        float rowTopH = szReg;
        if (!e.infraTag.empty()) {
            const ImU32 ic = InfraColor(e.infraTag);
            const ImVec2 is = DrawBadge(dl, fSmall, bsz, ImVec2(tx, ry + 1.0f),
                                        e.infraTag.c_str(), kColBgPill, ic, ScaleAlpha(ic, 0.45f));
            tx += is.x + 6.0f;
            rowTopH = std::max(rowTopH, is.y + 3.0f);
        }

        std::string rightTxt;
        if (e.nearestDistMeters < 1e29f) rightTxt = FormatDist(e.nearestDistMeters, save.metricSystem);
        if (e.rewardMoney > 0) {
            if (!rightTxt.empty()) rightTxt += "  ";
            rightTxt += "$" + std::to_string(e.rewardMoney);
        }
        float rightW = 0.0f;
        if (!rightTxt.empty()) {
            const ImVec2 rs = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, rightTxt.c_str());
            rightW = rs.x + 8.0f;
            dl->AddText(fSmall, szSmall, ImVec2(x1 - rs.x, ry + (szReg - szSmall) * 0.5f),
                        kColTextSecondary, rightTxt.c_str());
        }
        dl->AddText(fReg, szReg, ImVec2(tx, ry), kColTextPrimary,
                    FitText(fReg, szReg, e.title, x1 - rightW - tx).c_str());
        ry += rowTopH + 4.0f;

        std::string detail;
        ImU32 dcol = kColTextMuted;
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
            dcol = kColWarn;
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
                dcol = kColViolet;
            } else if (!e.unlockedFacilityLabels.empty()) {
                if (!detail.empty()) detail += "  ->  ";
                detail += "OPENS " + e.unlockedFacilityLabels.front();
                dcol = kColViolet;
            }
        }
        if (!detail.empty()) {
            dl->AddText(fSmall, szSmall, ImVec2(x0 + 14.0f, ry), dcol,
                        FitText(fSmall, szSmall, detail, x1 - (x0 + 14.0f)).c_str());
            ry += szSmall + 3.0f;
        }
        DrawHairline(dl, x0, x1, ry);
        ry += 5.0f;
    }
}

void DrawVehicleColumn(ImDrawList* dl, const std::vector<WorldVehicleEntry>& vehicles,
                       size_t begin, size_t end, float x0, float x1, float yTop, float yMax,
                       const SaveState& save, const StringTable& strings, ImFont* fReg,
                       ImFont* fSmall, float szReg, float szSmall, float bsz) {
    float ry = yTop;
    for (size_t i = begin; i < end; ++i) {
        const WorldVehicleEntry& v = vehicles[i];
        const bool hasTask = !v.task.empty();
        const bool hasCargo = !v.cargo.empty();
        const float needH = szReg + (hasTask ? (szSmall + 3.0f) : 0.0f) +
                            (hasCargo ? (szSmall + 3.0f) : 0.0f) + 12.0f;
        if (ry + needH > yMax) break;
        const ImU32 vc = VehicleKindColor(v);
        const ImVec2 bs = DrawBadge(dl, fSmall, bsz, ImVec2(x0, ry + 1.0f),
                                    VehicleKindBadge(v), kColBgPill, vc, ScaleAlpha(vc, 0.5f));
        float rightW = 0.0f;
        std::string rightTxt;
        if (v.distMeters < 1e29f) rightTxt = FormatDist(v.distMeters, save.metricSystem);
        if (HasFuelTankDisplay(v)) {
            if (!rightTxt.empty()) rightTxt += "  ";
            const int pct = std::clamp(static_cast<int>(std::lround(v.fuelLitres)), 1, 100);
            rightTxt += std::to_string(pct) + "% fuel";
        }
        if (!rightTxt.empty()) {
            const ImVec2 rs = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, rightTxt.c_str());
            rightW = rs.x + 8.0f;
            dl->AddText(fSmall, szSmall, ImVec2(x1 - rs.x, ry + (szReg - szSmall) * 0.5f),
                        kColTextSecondary, rightTxt.c_str());
        }
        dl->AddText(fReg, szReg, ImVec2(x0 + bs.x + 8.0f, ry), kColTextPrimary,
                    FitText(fReg, szReg, v.displayName, x1 - rightW - (x0 + bs.x + 8.0f)).c_str());
        ry += std::max(szReg + 2.0f, 1.0f + bs.y + 3.0f);
        if (hasCargo) {
            const std::string cargoDetail =
                "Cargo: " + FormatTrailerCargoSummary(v, strings);
            const ImU32 cargoCol = IsFreePreloadedTrailer(v) ? kColEmerald : kColTextSecondary;
            dl->AddText(fSmall, szSmall, ImVec2(x0 + bs.x + 8.0f, ry), cargoCol,
                        FitText(fSmall, szSmall, cargoDetail, x1 - (x0 + bs.x + 8.0f)).c_str());
            ry += szSmall + 3.0f;
        }
        if (hasTask) {
            const std::string detail =
                "Task: " + strings.QuestName(v.task, PrettifyName(v.task));
            dl->AddText(fSmall, szSmall, ImVec2(x0 + bs.x + 8.0f, ry), kColTextMuted,
                        FitText(fSmall, szSmall, detail, x1 - (x0 + bs.x + 8.0f)).c_str());
            ry += szSmall + 3.0f;
        }
        DrawHairline(dl, x0, x1, ry);
        ry += 5.0f;
    }
}

int DrawLogisticsBoard(ImDrawList* dl, const LevelInfo& level, const SaveState& save,
                       const StringTable& strings, const MapLogistics& logi, const Config& cfg,
                       const UiFonts& fonts, int boardPage, ImTextureID blurTex,
                       ImTextureID atlasTex, const SessionHaulStats* session = nullptr,
                       const RoutePlannerState* planner = nullptr,
                       HudRuntimeState::BoardState* boardState = nullptr) {
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szBold = fBold->FontSize > 0 ? fBold->FontSize : 26.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float bsz = std::max(13.5f, szSmall - 3.0f);
    const bool metric = save.metricSystem;

    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const int tab = std::clamp(cfg.boardTab, 0, 3);
    const bool wasOpenPrev = boardState ? boardState->wasOpen : true;
    float openEase = 1.0f;
    float tabElapsed = 1.0f;
    if (boardState) {
        if (!wasOpenPrev) {
            if (!boardState->openSpring.initialized || dt <= 0.001f) {
                boardState->openSpring.Snap(1.0f);
                boardState->tabElapsedSec = 1.0f;
            } else {
                if (boardState->openSpring.value < 0.55f) {
                    boardState->openSpring.Snap(0.55f);
                }
                boardState->openSpring.Step(1.0f, dt, 625.0f, 50.0f, 0.005f, 0.02f);
                boardState->tabElapsedSec = dt;
            }
            boardState->lastTab = tab;
            boardState->wasOpen = true;
        } else {
            boardState->openSpring.Step(1.0f, dt, 625.0f, 50.0f, 0.005f, 0.02f);
            if (tab != boardState->lastTab) {
                boardState->lastTab = tab;
                boardState->tabElapsedSec = (dt <= 0.001f) ? 1.0f : dt;
            } else if (boardState->tabElapsedSec < 1.0f) {
                boardState->tabElapsedSec =
                    (dt <= 0.001f) ? 1.0f : std::min(1.0f, boardState->tabElapsedSec + dt);
            }
        }
        openEase = std::clamp(boardState->openSpring.value, 0.55f, 1.0f);
        tabElapsed = boardState->tabElapsedSec;
    }

    const float bw = std::min(1120.0f, io.DisplaySize.x - 80.0f);
    const float bh = std::min(620.0f, io.DisplaySize.y - 96.0f);
    const float ySlide = (1.0f - openEase) * 8.0f;
    const ImVec2 pmin((io.DisplaySize.x - bw) * 0.5f, (io.DisplaySize.y - bh) * 0.5f + ySlide);
    const ImVec2 pmax(pmin.x + bw, pmin.y + bh);

    dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(6, 7, 9, 162));
    DrawChamferedPanel(dl, pmin, pmax, ChamferSpec{6.0f, 20.0f, 6.0f, 20.0f}, PanelMaterial::Topo,
                       1.0f, kColAmber, true, blurTex, atlasTex, io.DisplaySize, true, true);

    const float pad = 18.0f;
    float y = pmin.y + 14.0f;

    // Header: Map name + 4 sliding indicator tabs + completion stats
    char statsBuf[96];
    std::snprintf(statsBuf, sizeof(statsBuf), "WT %d/%d · UPG %d/%d · TASKS %d/%d",
                  logi.watchpointsDone, logi.watchpointsTotal, logi.upgradesDone,
                  logi.upgradesTotal, logi.tasksDone, logi.tasksTotal);
    const ImVec2 chs = fSmall->CalcTextSizeA(bsz, 380.0f, 0.0f, statsBuf);
    dl->AddText(fSmall, bsz, ImVec2(pmax.x - pad - chs.x, y + (szBold - bsz) * 0.5f),
                kColTextSecondary, statsBuf);

    const std::string mapTitle = FitText(fBold, szBold, strings.LevelName(level.id), 230.0f);
    dl->AddText(fBold, szBold, ImVec2(pmin.x + pad, y), kColTextPrimary, mapTitle.c_str());
    const float titleW = fBold->CalcTextSizeA(szBold, 235.0f, 0.0f, mapTitle.c_str()).x;

    char tabLabels[4][40];
    std::snprintf(tabLabels[0], sizeof(tabLabels[0]), "CARGO GRID");
    std::snprintf(tabLabels[1], sizeof(tabLabels[1]), "MISSIONS %zu",
                  logi.progression.missions.size());
    std::snprintf(tabLabels[2], sizeof(tabLabels[2]), "FLEET %zu",
                  logi.progression.vehicles.size());
    std::snprintf(tabLabels[3], sizeof(tabLabels[3]), "LEGEND & KEYS");
    const float tabSz = std::max(15.5f, szSmall - 1.5f);
    const float maxTabRight = pmax.x - pad - chs.x - 10.0f;
    float tabX[4]{};
    float tabW[4]{};
    bool tabVis[4]{};
    float tx = pmin.x + pad + titleW + 18.0f;
    for (int i = 0; i < 4; ++i) {
        const ImVec2 ts = fBold->CalcTextSizeA(tabSz, 180.0f, 0.0f, tabLabels[i]);
        const float cellW = ts.x + 14.0f;
        if (tx + cellW < maxTabRight) {
            tabX[i] = tx;
            tabW[i] = cellW;
            tabVis[i] = true;
            tx += cellW + 8.0f;
        }
    }
    if (tabVis[tab]) {
        float pillX = tabX[tab];
        float pillW = tabW[tab];
        if (boardState) {
            if (!boardState->tabPillInit || !wasOpenPrev || dt <= 0.001f) {
                boardState->tabPillX.Snap(pillX);
                boardState->tabPillW.Snap(pillW);
                boardState->tabPillInit = true;
            } else {
                boardState->tabPillX.Step(pillX, dt, 780.0f, 55.85f);
                boardState->tabPillW.Step(pillW, dt, 780.0f, 55.85f);
            }
            pillX = std::max(pmin.x + pad, boardState->tabPillX.value);
            pillW = std::max(24.0f, std::min(boardState->tabPillW.value, maxTabRight - pillX));
        }
        const ImVec2 tb0(tabX[tab], y + (szBold - tabSz) * 0.5f - 3.0f);
        const ImVec2 tb1(tabX[tab] + tabW[tab], y + (szBold + tabSz) * 0.5f + 3.0f);
        DrawSkewedRibbon(dl, tb0, tb1, 5.0f, ScaleAlpha(kColAmber, 0.24f),
                         ScaleAlpha(kColAmber, 0.14f), ScaleAlpha(kColAmber, 0.65f), atlasTex,
                         ScaleAlpha(kColAmber, 0.14f));
        dl->AddRectFilled(ImVec2(pillX + 1.0f, y + szBold + 0.5f),
                          ImVec2(pillX + pillW - 1.0f, y + szBold + 4.5f),
                          ScaleAlpha(kColAmber, 0.25f), 1.5f);
        dl->AddRectFilled(ImVec2(pillX + 2.0f, y + szBold + 1.5f),
                          ImVec2(pillX + pillW - 2.0f, y + szBold + 4.0f), kColAmber, 1.0f);
    }
    for (int i = 0; i < 4; ++i) {
        if (!tabVis[i]) continue;
        const bool sel = (i == tab);
        dl->AddText(fBold, tabSz, ImVec2(tabX[i] + 7.0f, y + (szBold - tabSz) * 0.5f),
                    sel ? kColAmber : kColTextMuted, tabLabels[i]);
    }
    y += szBold + 6.0f;
    DrawHairline(dl, pmin.x + pad, pmax.x - pad, y);
    y += 10.0f;

    const float bodyMaxY = pmax.y - 30.0f;
    const float bodyH = std::max(120.0f, bodyMaxY - y);

    int totalPages = 1;
    int curPage = 0;

    if (tab == 0) {
        // Tab 0: Best Bulk visual banner + 2-column Cargo Tile Grid (left 58%) + Open Jobs (right 42%)
        const float bannerH = (logi.loadPlan.valid ? (logi.loadPlan.overCapacity ? 54.0f : 38.0f) : 0.0f);
        const float gridH = std::max(80.0f, bodyH - bannerH - (bannerH > 0.0f ? 10.0f : 0.0f));
        const float tileH = 74.0f;
        const size_t tileRows = std::max<size_t>(2, static_cast<size_t>(gridH / (tileH + 8.0f)));
        const size_t leftPerPage = tileRows * 2;
        const float rightRowH = szReg + szSmall + 14.0f;
        const size_t rightPerPage =
            std::max<size_t>(3, static_cast<size_t>((bodyH - szSmall - 10.0f) / rightRowH));

        const int leftPages = static_cast<int>(
            std::max<size_t>(1, (logi.cargoDemand.size() + leftPerPage - 1) / leftPerPage));
        const int rightPages = static_cast<int>(
            std::max<size_t>(1, (logi.allOpenQuests.size() + rightPerPage - 1) / rightPerPage));
        totalPages = std::max(leftPages, rightPages);
        curPage = std::clamp(boardPage, 0, totalPages - 1);

        const float splitX = pmin.x + bw * 0.58f;
        dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bodyMaxY), kColDivider, 1.0f);

        // Left: Best Bulk Visual Banner + Cargo Tile Grid
        float ly = y;
        const float lx = pmin.x + pad;
        const float lrx = splitX - 14.0f;
        if (curPage == 0 && logi.loadPlan.valid) {
            const ImVec2 bmin(lx, ly);
            const ImVec2 bmax(lrx, ly + bannerH);
            const ImU32 bCol = logi.loadPlan.overCapacity ? kColWarn : kColEmerald;
            DrawChamferedPanel(dl, bmin, bmax, ChamferSpec{3.0f, 10.0f, 3.0f, 6.0f},
                               PanelMaterial::Carbon, 1.0f, bCol, true, 0, atlasTex,
                               io.DisplaySize, false, true);

            std::string bulkTitle = "BEST BULK @ " + logi.loadPlan.zoneName + " (" +
                                    FormatDist(logi.loadPlan.dist, metric) + ")";
            if (logi.loadPlan.slots > 0 || logi.loadPlan.requiredSlots > 0) {
                const int shown = logi.loadPlan.overCapacity ? logi.loadPlan.requiredSlots
                                                             : logi.loadPlan.slots;
                bulkTitle += " · " + std::to_string(shown);
                if (logi.loadPlan.slotBudget > 0) {
                    bulkTitle += "/" + std::to_string(logi.loadPlan.slotBudget);
                }
                bulkTitle += "s";
            }
            dl->AddText(fSmall, szSmall, ImVec2(lx + 12.0f, ly + 8.0f), bCol,
                        FitText(fSmall, szSmall, bulkTitle, (lrx - lx) * 0.52f).c_str());

            float ix = lx + (lrx - lx) * 0.54f;
            for (size_t i = 0; i < logi.loadPlan.items.size() && ix + 58.0f < lrx; ++i) {
                const LoadPlanItem& it = logi.loadPlan.items[i];
                DrawCargoSprite(dl, ClassifyCargoVisual(it.cargoId, it.cargoName),
                                ImVec2(ix, ly + 4.0f), ImVec2(ix + 28.0f, ly + 30.0f), 1.0f,
                                atlasTex);
                const std::string tag = "x" + std::to_string(it.take);
                dl->AddText(fSmall, szSmall, ImVec2(ix + 31.0f, ly + 8.0f), kColTextPrimary,
                            tag.c_str());
                ix += 58.0f;
            }
            if (logi.loadPlan.overCapacity || logi.loadPlan.needsLogTrailer) {
                std::string warn =
                    logi.loadPlan.overCapacity ? "NEEDS TRAILER" : "NEEDS LOG TRAILER";
                if (!logi.loadPlan.trailerName.empty()) {
                    warn += " · " + logi.loadPlan.trailerName;
                    if (logi.loadPlan.trailerDist > 0.0f && logi.loadPlan.trailerDist < 1e29f) {
                        warn += " (" + FormatDist(logi.loadPlan.trailerDist, metric) + ")";
                    }
                }
                dl->AddText(fSmall, bsz, ImVec2(lx + 10.0f, ly + 31.0f), kColWarn,
                            FitText(fSmall, bsz, warn, lrx - lx - 20.0f).c_str());
            }
            ly += bannerH + 10.0f;
        }

        if (logi.cargoDemand.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, ly), kColTextMuted,
                        "No cargo deliveries in this region.");
        } else {
            const float tileGap = 8.0f;
            const float tileW = (lrx - lx - tileGap) * 0.5f;
            const size_t lStart = static_cast<size_t>(curPage) * leftPerPage;
            const size_t lEnd = std::min(logi.cargoDemand.size(), lStart + leftPerPage);
            for (size_t idx = lStart; idx < lEnd; ++idx) {
                const size_t local = idx - lStart;
                const int col = static_cast<int>(local % 2);
                const int row = static_cast<int>(local / 2);
                const float tx0 = lx + static_cast<float>(col) * (tileW + tileGap);
                const float baseTy0 = ly + static_cast<float>(row) * (tileH + tileGap);
                if (baseTy0 + tileH > bodyMaxY) break;

                const float tileProg =
                    (!boardState || dt <= 0.001f)
                        ? 1.0f
                        : hud_motion::StaggerProgress(tabElapsed, local, 0.014f, 0.11f);
                const float tyLift = (1.0f - tileProg) * 4.0f;
                const float tAlpha = std::clamp(0.82f + 0.18f * tileProg * openEase, 0.82f, 1.0f);
                const float ty0 = baseTy0 + tyLift;

                const CargoDemandRow& cr = logi.cargoDemand[idx];
                const bool hasTracked = cr.trackedNeeded > 0;
                const int here = cr.totalNeeded + cr.futureStageNeeded;
                const int other = cr.regionFutureNeeded;
                const int tot = here + other;
                const bool otherOnly = (here == 0 && other > 0);

                const ImVec2 tmin(tx0, ty0), tmax(tx0 + tileW, ty0 + tileH);
                DrawChamferedPanel(dl, tmin, tmax, ChamferSpec{3.0f, 10.0f, 3.0f, 6.0f},
                                   PanelMaterial::Carbon, tAlpha,
                                   hasTracked ? kColAmber : 0, hasTracked, 0, atlasTex,
                                   io.DisplaySize, false, true);

                // Framed 3D Isometric Sprite Stage
                const ImVec2 smin(tx0 + 8.0f, ty0 + 7.0f);
                const ImVec2 smax(tx0 + 54.0f, ty0 + 47.0f);
                dl->AddRectFilled(smin, smax, ScaleAlpha(kColBgRecessed, tAlpha), 3.0f);
                dl->AddRect(smin, smax, ScaleAlpha(kColBorder, tAlpha), 3.0f, 0, 1.0f);
                if (atlasTex) {
                    DrawAtlasSprite(dl, atlasTex, HudSprite::GlowSoft, smin, smax,
                                    ScaleAlpha(hasTracked ? kColAmber : kColSlateBlue,
                                               0.22f * tAlpha));
                }
                DrawCargoSprite(dl, ClassifyCargoVisual(cr.cargoId, cr.cargoName),
                                ImVec2(smin.x + 3.0f, smin.y + 3.0f),
                                ImVec2(smax.x - 3.0f, smax.y - 3.0f), tAlpha, atlasTex);

                // Right total count
                char totBuf[16];
                std::snprintf(totBuf, sizeof(totBuf), "%d", tot);
                const ImVec2 totSz = fBold->CalcTextSizeA(szReg, 60.0f, 0.0f, totBuf);
                dl->AddText(fBold, szReg, ImVec2(tmax.x - 10.0f - totSz.x, ty0 + 6.0f),
                            ScaleAlpha(cr.covered && !otherOnly ? kColEmerald : kColTextPrimary,
                                       tAlpha),
                            totBuf);

                // Name + slot dots
                const float nameX = smax.x + 8.0f;
                const float nameW = tmax.x - 16.0f - totSz.x - nameX;
                dl->AddText(fBold, szSmall, ImVec2(nameX, ty0 + 6.0f),
                            ScaleAlpha(kColTextPrimary, tAlpha),
                            FitText(fBold, szSmall, cr.cargoName, nameW).c_str());

                char breakdown[48];
                std::snprintf(breakdown, sizeof(breakdown), "H:%d%s  O:%d", cr.totalNeeded,
                              cr.futureStageNeeded > 0
                                  ? ("+" + std::to_string(cr.futureStageNeeded)).c_str()
                                  : "",
                              other);
                const float dotW = DrawSlotDots(dl, ImVec2(nameX, ty0 + 29.0f),
                                                cr.slots > 0 ? cr.slots : 0,
                                                ScaleAlpha(kColTextMuted, tAlpha));
                dl->AddText(fSmall, bsz, ImVec2(nameX + dotW + (dotW > 0 ? 4.0f : 0.0f), ty0 + 26.0f),
                            ScaleAlpha(kColTextMuted, tAlpha),
                            FitText(fSmall, bsz, breakdown, tmax.x - 10.0f - (nameX + dotW)).c_str());

                // Bottom source line + compact slanted demand bar
                std::string srcStr;
                ImU32 srcCol = kColTextSecondary;
                if (cr.hasLocalSource) {
                    srcStr = (cr.sourceIsCraft ? "Craft: " : "Bulk: ") + cr.sourceZoneName +
                             " (" + FormatDistCompact(cr.sourceDist, metric) + ")";
                    srcCol = kColEmerald;
                } else if (cr.localSpawnUnits > 0) {
                    const bool isMapTrailer =
                        cr.localSpawnSummary.find("Semi") != std::string::npos ||
                        cr.localSpawnSummary.find("Trailer") != std::string::npos ||
                        cr.localSpawnSummary.find("Flatbed") != std::string::npos ||
                        cr.localSpawnSummary.find("Carrier") != std::string::npos;
                    srcStr = std::string(isMapTrailer ? "Trailer: " : "Map: ") +
                             cr.localSpawnSummary + " (" + std::to_string(cr.localSpawnUnits) + ")";
                    srcCol = kColEmerald;
                } else if (!cr.unlockQuestTitle.empty()) {
                    srcStr = "Unlock via " + cr.unlockQuestTitle;
                    srcCol = kColCyan;
                } else if (!cr.remoteMapName.empty()) {
                    srcStr = cr.remoteMapName + " (" + cr.remoteZoneName + ")";
                    srcCol = kColWarn;
                } else {
                    srcStr = "Off-map via gateway";
                    srcCol = kColWarn;
                }
                dl->AddText(fSmall, bsz, ImVec2(tx0 + 8.0f, ty0 + 51.0f),
                            ScaleAlpha(srcCol, tAlpha),
                            FitText(fSmall, bsz, srcStr, tileW - 18.0f).c_str());
            }
        }

        // Right: Open Jobs on Map
        float ry = y;
        const float rx0 = splitX + 14.0f;
        const float rx1 = pmax.x - pad;
        char hdr[48];
        std::snprintf(hdr, sizeof(hdr), "OPEN JOBS ON MAP (%zu)", logi.allOpenQuests.size());
        dl->AddText(fSmall, szSmall, ImVec2(rx0, ry), kColCyan, hdr);
        ry += szSmall + 8.0f;

        const size_t rStart = static_cast<size_t>(curPage) * rightPerPage;
        const size_t rEnd = std::min(logi.allOpenQuests.size(), rStart + rightPerPage);
        for (size_t qi = rStart; qi < rEnd; ++qi) {
            const OpenQuestSummary& oq = logi.allOpenQuests[qi];
            if (ry + rightRowH > bodyMaxY) break;
            const ImU32 bcol = StatusBadgeColor(oq.status, oq.sharesTrackedCargo, oq.onRoute);
            dl->AddCircleFilled(ImVec2(rx0 + 4.0f, ry + szReg * 0.5f), 3.5f, bcol, 10);
            float tx0 = rx0 + 13.0f;
            float rowTopH = szReg;
            if (!oq.infraTag.empty()) {
                const ImU32 icol = InfraColor(oq.infraTag);
                const ImVec2 iSz = DrawBadge(dl, fSmall, bsz, ImVec2(tx0, ry + 1.0f),
                                             oq.infraTag.c_str(), kColBgPill, icol,
                                             ScaleAlpha(icol, 0.45f));
                tx0 += iSz.x + 6.0f;
                rowTopH = std::max(rowTopH, iSz.y + 3.0f);
            }
            const std::string dstr = FormatDist(oq.minDist, metric);
            const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, dstr.c_str());
            dl->AddText(fSmall, szSmall, ImVec2(rx1 - ds.x, ry + (szReg - szSmall) * 0.5f),
                        kColTextSecondary, dstr.c_str());
            dl->AddText(fReg, szReg, ImVec2(tx0, ry), kColTextPrimary,
                        FitText(fReg, szReg, oq.title, rx1 - ds.x - tx0 - 8.0f).c_str());
            ry += rowTopH + 3.0f;

            char rew[32]{};
            float rewW = 0.0f;
            if (oq.rewardMoney > 0) std::snprintf(rew, sizeof(rew), "$%d", oq.rewardMoney);
            if (rew[0]) {
                const ImVec2 rws = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, rew);
                rewW = rws.x + 8.0f;
                dl->AddText(fSmall, szSmall, ImVec2(rx1 - rws.x, ry), kColAmber, rew);
            }
            std::string nsum = oq.needsSummary;
            const std::string sTag = FormatSlotsTag(oq.totalSlots, oq.hasLogs);
            if (!sTag.empty()) nsum += " · " + sTag;
            dl->AddText(fSmall, szSmall, ImVec2(rx0 + 13.0f, ry), kColTextMuted,
                        FitText(fSmall, szSmall, nsum, rx1 - rewW - (rx0 + 13.0f)).c_str());
            ry += szSmall + 4.0f;
            DrawHairline(dl, rx0, rx1, ry);
            ry += 5.0f;
        }
    } else if (tab == 1) {
        const float lx = pmin.x + pad;
        const float splitX = pmin.x + bw * 0.5f;
        const float lrx = splitX - 14.0f;
        const float rx0 = splitX + 14.0f;
        const float rx1 = pmax.x - pad;
        dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bodyMaxY), kColDivider, 1.0f);

        const auto& missions = logi.progression.missions;
        if (missions.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, y + 4.0f), kColTextMuted,
                        "No open missions on this map.");
        } else {
            const size_t perCol =
                std::max<size_t>(3, static_cast<size_t>(bodyH / (szReg + szSmall + 22.0f)));
            const size_t perPage = perCol * 2;
            totalPages =
                static_cast<int>(std::max<size_t>(1, (missions.size() + perPage - 1) / perPage));
            curPage = std::clamp(boardPage, 0, totalPages - 1);
            const size_t mStart = std::min(missions.size(), static_cast<size_t>(curPage) * perPage);
            const size_t mEnd = std::min(missions.size(), mStart + perPage);
            std::vector<const MissionBoardEntry*> items;
            items.reserve(mEnd - mStart);
            for (size_t mi = mStart; mi < mEnd; ++mi) items.push_back(&missions[mi]);
            const size_t mid = (items.size() + 1) / 2;
            DrawMissionColumn(dl, items, 0, mid, lx, lrx, y + 2.0f, bodyMaxY, save, fReg,
                              fSmall, szReg, szSmall, bsz);
            DrawMissionColumn(dl, items, mid, items.size(), rx0, rx1, y + 2.0f, bodyMaxY, save,
                              fReg, fSmall, szReg, szSmall, bsz);
        }
    } else if (tab == 2) {
        const float lx = pmin.x + pad;
        const float splitX = pmin.x + bw * 0.5f;
        const float lrx = splitX - 14.0f;
        const float rx0 = splitX + 14.0f;
        const float rx1 = pmax.x - pad;
        dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bodyMaxY), kColDivider, 1.0f);

        const auto& vehicles = logi.progression.vehicles;
        if (vehicles.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, y + 4.0f), kColTextMuted,
                        "No world vehicles indexed for this map.");
        } else {
            const size_t perCol =
                std::max<size_t>(4, static_cast<size_t>(bodyH / (szReg + szSmall + 18.0f)));
            const size_t perPage = perCol * 2;
            totalPages =
                static_cast<int>(std::max<size_t>(1, (vehicles.size() + perPage - 1) / perPage));
            curPage = ClampBoardPage(boardPage, totalPages);
            const size_t vStart = std::min(vehicles.size(), static_cast<size_t>(curPage) * perPage);
            const size_t vEnd = std::min(vehicles.size(), vStart + perPage);
            const size_t mid = vStart + (vEnd - vStart + 1) / 2;
            DrawVehicleColumn(dl, vehicles, vStart, mid, lx, lrx, y + 2.0f, bodyMaxY, save,
                              strings, fReg, fSmall, szReg, szSmall, bsz);
            DrawVehicleColumn(dl, vehicles, mid, vEnd, rx0, rx1, y + 2.0f, bodyMaxY, save,
                              strings, fReg, fSmall, szReg, szSmall, bsz);
        }
    } else {
        // Tab 3: Live Minimap Icon Legend (left 48%) + Active Controls & Status (right 52%)
        const float lx = pmin.x + pad;
        const float splitX = pmin.x + bw * 0.48f;
        const float lrx = splitX - 16.0f;
        const float rx0 = splitX + 16.0f;
        const float rx1 = pmax.x - pad;
        dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, bodyMaxY), kColDivider, 1.0f);

        // --- Left Half: Live Minimap Icon Taxonomy (renders the actual DrawMinimapZoneIcon badges!) ---
        float ly = y;
        dl->AddText(fBold, szSmall, ImVec2(lx, ly), kColCyan, "MINIMAP ICON LEGEND (ZOOM-STABLE)");
        ly += szSmall + 8.0f;

        auto drawSectionHdr = [&](const char* title, ImU32 col) {
            DrawSkewedRibbon(dl, ImVec2(lx, ly + 2.0f), ImVec2(lx + 7.0f, ly + bsz), 2.0f, col,
                             ScaleAlpha(col, 0.65f), 0);
            dl->AddText(fBold, bsz, ImVec2(lx + 12.0f, ly), col, title);
            ly += bsz + 7.0f;
        };

        struct LegendGlyphRow {
            MinimapZoneGlyph glyph;
            const char* name;
            const char* desc;
        };
        const float colHalfW = (lrx - lx - 10.0f) * 0.5f;
        const float rowH = 38.0f;

        auto drawGlyphGrid = [&](const LegendGlyphRow* rows, size_t count) {
            for (size_t i = 0; i < count; ++i) {
                const int col = static_cast<int>(i % 2);
                const int row = static_cast<int>(i / 2);
                const float cx0 = lx + static_cast<float>(col) * (colHalfW + 10.0f);
                const float ry0 = ly + static_cast<float>(row) * rowH;
                if (ry0 + rowH > bodyMaxY) break;
                const ImVec2 iconC(cx0 + 13.0f, ry0 + 16.0f);
                DrawMinimapZoneIcon(dl, iconC, 9.2f, rows[i].glyph, 1.0f);
                const float textX = cx0 + 29.0f;
                const float textW = colHalfW - 31.0f;
                dl->AddText(fBold, szSmall - 1.5f, ImVec2(textX, ry0 + 2.0f), kColTextPrimary,
                            FitText(fBold, szSmall - 1.5f, rows[i].name, textW).c_str());
                dl->AddText(fSmall, bsz - 1.0f, ImVec2(textX, ry0 + 19.0f), kColTextMuted,
                            FitText(fSmall, bsz - 1.0f, rows[i].desc, textW).c_str());
            }
            ly += static_cast<float>((count + 1) / 2) * rowH + 6.0f;
        };

        drawSectionHdr("TIER 2B · ESSENTIAL RIG SERVICES", kColAmber);
        static constexpr LegendGlyphRow kServiceRows[4] = {
            {MinimapZoneGlyph::Fuel, "Fuel Station", "Refuel stop & fuel trailers"},
            {MinimapZoneGlyph::Garage, "Garage", "Repair, tune & recover rig"},
            {MinimapZoneGlyph::TrailerStore, "Trailer Store", "Buy, hitch & sell trailers"},
            {MinimapZoneGlyph::Gateway, "Map Gateway", "Tunnel to linked region map"},
        };
        drawGlyphGrid(kServiceRows, 4);

        DrawHairline(dl, lx, lrx, ly - 2.0f);
        ly += 6.0f;
        drawSectionHdr("TIER 2A · CARGO & EXPLORATION", kColEmerald);
        static constexpr LegendGlyphRow kLogisticsRows[4] = {
            {MinimapZoneGlyph::Warehouse, "Warehouse", "Bulk cargo loading bay"},
            {MinimapZoneGlyph::CraftYard, "Craft Yard", "Convert materials to cargo"},
            {MinimapZoneGlyph::Watchtower, "Watchtower", "Unexplored map tower"},
            {MinimapZoneGlyph::Upgrade, "Upgrade", "Uncollected vehicle part"},
        };
        drawGlyphGrid(kLogisticsRows, 4);

        DrawHairline(dl, lx, lrx, ly - 2.0f);
        ly += 6.0f;
        drawSectionHdr("TIER 4 · ACTIVE NAVIGATION & ALERTS", kColCyan);
        if (ly + 42.0f <= bodyMaxY) {
            // Active Stop #1 badge swatch
            const ImVec2 s1(lx + 13.0f, ly + 16.0f);
            dl->AddCircleFilled(s1, 10.0f, IM_COL32(12, 16, 24, 245), 20);
            dl->AddCircle(s1, 10.0f, kColAmber, 20, 2.1f);
            const ImVec2 oneSz = fBold->CalcTextSizeA(bsz, 20.0f, 0.0f, "1");
            dl->AddText(fBold, bsz, ImVec2(s1.x - oneSz.x * 0.5f, s1.y - oneSz.y * 0.5f),
                        kColAmber, "1");
            dl->AddText(fBold, szSmall - 1.5f, ImVec2(lx + 29.0f, ly + 2.0f), kColTextPrimary,
                        "Active Route Stop");
            dl->AddText(fSmall, bsz - 1.0f, ImVec2(lx + 29.0f, ly + 19.0f), kColTextMuted,
                        "Numbered next pickup/drop");

            // Spilled cargo / hazard diamond swatch
            const float x2 = lx + colHalfW + 10.0f;
            const ImVec2 s2(x2 + 13.0f, ly + 16.0f);
            dl->AddCircleFilled(s2, 10.0f, ScaleAlpha(kColDanger, 0.25f), 16);
            DrawShape(dl, s2, 6.2f, kColDanger, MarkerShape::Diamond);
            dl->AddText(fBold, szSmall - 1.5f, ImVec2(x2 + 29.0f, ly + 2.0f), kColTextPrimary,
                        "Spilled Cargo / Blocker");
            dl->AddText(fSmall, bsz - 1.0f, ImVec2(x2 + 29.0f, ly + 19.0f), kColTextMuted,
                        "Lost crate or roadblock");
            ly += 42.0f;
        }
        if (ly + 108.0f <= bodyMaxY) {
            DrawHairline(dl, lx, lrx, ly - 2.0f);
            ly += 6.0f;
            drawSectionHdr("ROUTE SURFACE & BREADCRUMB LINES", kColTextSecondary);
            const ImVec2 swMin(lx, ly);
            const ImVec2 swMax(lrx, std::min(bodyMaxY - 2.0f, ly + 86.0f));
            DrawChamferedPanel(dl, swMin, swMax, ChamferSpec{3.0f, 10.0f, 3.0f, 6.0f},
                               PanelMaterial::Carbon, 1.0f, kColBorderStrong, false, 0, atlasTex,
                               io.DisplaySize, false, true);
            struct LineSwatch {
                ImU32 col;
                bool dashed;
                const char* title;
                const char* sub;
            };
            static constexpr LineSwatch kSwatches[4] = {
                {IM_COL32(72, 214, 255, 255), false, "Tarmac / Paved", "Fastest road surface"},
                {IM_COL32(246, 186, 62, 255), false, "Dirt / Gravel", "Standard off-road pace"},
                {IM_COL32(236, 92, 68, 255), false, "Mud / Deep Bog", "Slow terrain · 2.8x ETA"},
                {IM_COL32(238, 128, 72, 225), true, "Heat Breadcrumbs", "Past mud & >=15° tilt"},
            };
            const float swHalfW = (swMax.x - swMin.x - 24.0f) * 0.5f;
            for (int si = 0; si < 4; ++si) {
                const int sc = si % 2;
                const int sr = si / 2;
                const float sx0 = swMin.x + 12.0f + static_cast<float>(sc) * (swHalfW + 10.0f);
                const float sy0 = swMin.y + 8.0f + static_cast<float>(sr) * 37.0f;
                const float lineY = sy0 + 14.0f;
                if (kSwatches[si].dashed) {
                    for (int di = 0; di < 3; ++di) {
                        const float dx0 = sx0 + static_cast<float>(di) * 8.5f;
                        dl->AddLine(ImVec2(dx0, lineY), ImVec2(dx0 + 5.0f, lineY),
                                    kSwatches[si].col, 2.8f);
                    }
                } else {
                    dl->AddLine(ImVec2(sx0, lineY), ImVec2(sx0 + 23.0f, lineY),
                                IM_COL32(8, 10, 14, 230), 5.2f);
                    dl->AddLine(ImVec2(sx0, lineY), ImVec2(sx0 + 23.0f, lineY),
                                kSwatches[si].col, 2.8f);
                }
                const float tx0 = sx0 + 30.0f;
                const float tw = swHalfW - 32.0f;
                dl->AddText(fBold, bsz, ImVec2(tx0, sy0 + 1.0f), kColTextPrimary,
                            FitText(fBold, bsz, kSwatches[si].title, tw).c_str());
                dl->AddText(fSmall, bsz - 1.5f, ImVec2(tx0, sy0 + 16.0f), kColTextMuted,
                            FitText(fSmall, bsz - 1.5f, kSwatches[si].sub, tw).c_str());
            }
        }

        // --- Right Half: Live Bound Hotkeys + Active Config Status ---
        float ry = y;
        dl->AddText(fBold, szSmall, ImVec2(rx0, ry), kColAmber, "CONTROLS & LIVE CONFIGURATION");
        ry += szSmall + 8.0f;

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
            {FormatVirtualKeyName(cfg.hotkeyCyclePreset), "Cycle HUD Preset (Full / Focused / Min / Hide)", kColAmber},
            {FormatVirtualKeyName(cfg.hotkeyCycleZoom), "Cycle Zoom (Cruising Auto / 520m / Full Map)", kColCyan},
            {zoomInK + " / " + zoomOutK, "Manual Minimap Zoom In / Out", kColCyan},
            {FormatVirtualKeyName(cfg.hotkeyToggleRotate), "Toggle Heading-Up / North-Up", kColTextPrimary},
            {FormatVirtualKeyName(cfg.hotkeyCycleCorner), "Move Minimap Corner", kColTextPrimary},
            {FormatVirtualKeyName(cfg.hotkeyToggleMinimap) + " / " +
                 FormatVirtualKeyName(cfg.hotkeyToggleQuest),
             "Toggle Minimap / Co-Driver & Cargo HUD", kColTextPrimary},
            {FormatVirtualKeyName(cfg.hotkeyToggleBoard) + " · " + prevTabK + "/" + nextTabK,
             "Dispatch Board · Switch Tabs (Esc closes)", kColAmber},
            {FormatVirtualKeyName(cfg.hotkeyReload), "Reload VXNQRQoL.ini Live", kColEmerald},
        };
        const BoundKeyRow kRouteKeys[] = {
            {"ALT+1..4", "Toggle Quick-Win Job into Multi-Stop Route", kColEmerald},
            {"ALT+A", "Auto-Bundle Nearby Compatible Jobs", kColEmerald},
            {"ALT+L", "Lock / Unlock Current Route Plan", kColAmber},
            {"ALT+S", "Cycle Cargo Slot Budget (Auto / 2..8 / Unlim)", kColCyan},
            {"ALT+O", "Allow Loose Overpack Beyond Bed Slots", kColWarn},
            {"ALT+N / R", "Mark Pickup Loaded / Reset Loaded Flags", kColTextPrimary},
            {"ALT+C", "Clear All Bundled Route Stops", kColWarn},
        };

        auto drawKeyList = [&](const char* heading, ImU32 headCol, const BoundKeyRow* list,
                               size_t count) {
            dl->AddText(fBold, bsz, ImVec2(rx0, ry), headCol, heading);
            ry += bsz + 5.0f;
            const float capFont = std::max(13.0f, bsz - 1.5f);
            const float rowStep = capFont + 9.0f;
            constexpr float kKeyColW = 94.0f;
            for (size_t i = 0; i < count; ++i) {
                if (ry + rowStep > bodyMaxY - 62.0f) break;
                const BoundKeyRow& kr = list[i];
                const ImVec2 ks = fBold->CalcTextSizeA(capFont, kKeyColW + 12.0f, 0.0f, kr.key.c_str());
                const float capW = std::min(kKeyColW, std::max(64.0f, ks.x + 12.0f));
                const float capH = capFont + 4.5f;
                const ImVec2 c0(rx0, ry);
                const ImVec2 c1(rx0 + capW, ry + capH);
                dl->AddRectFilled(c0, c1, IM_COL32(10, 13, 18, 225), 2.5f);
                dl->AddRect(c0, c1, ScaleAlpha(kr.accent, 0.58f), 2.5f, 0, 1.0f);
                dl->AddText(fBold, capFont,
                            ImVec2(c0.x + (capW - ks.x) * 0.5f, c0.y + (capH - ks.y) * 0.5f),
                            kr.accent, kr.key.c_str());
                const float descX = rx0 + kKeyColW + 12.0f;
                dl->AddText(fSmall, capFont + 0.5f, ImVec2(descX, c0.y + 1.5f), kColTextSecondary,
                            FitText(fSmall, capFont + 0.5f, kr.label, rx1 - descX).c_str());
                ry += rowStep;
            }
            ry += 5.0f;
        };

        drawKeyList("HUD & MINIMAP", kColCyan, kHudKeys, std::size(kHudKeys));
        DrawHairline(dl, rx0, rx1, ry - 2.0f);
        ry += 4.0f;
        drawKeyList("ROUTE DISPATCH (WHILE DRIVING OR STOPPED)", kColEmerald, kRouteKeys,
                    std::size(kRouteKeys));

        // Bottom live status card on right half
        if (ry + 52.0f <= bodyMaxY) {
            const ImVec2 smin(rx0, bodyMaxY - 52.0f);
            const ImVec2 smax(rx1, bodyMaxY - 2.0f);
            DrawChamferedPanel(dl, smin, smax, ChamferSpec{3.0f, 10.0f, 3.0f, 6.0f},
                               PanelMaterial::Carbon, 1.0f, kColCyan, true, 0, atlasTex,
                               io.DisplaySize, false, true);
            static constexpr const char* kPresets[4] = {"Full", "Focused", "Minimal", "Hidden"};
            static constexpr const char* kZooms[3] = {"Cruising", "Regional 520m", "Full Map"};
            static constexpr const char* kCorners[4] = {"Top-R", "Top-L", "Bot-R", "Bot-L"};
            const int pIdx = std::clamp(cfg.hudPreset, 0, 3);
            const int zIdx = std::clamp(cfg.minimapZoomStep, 0, 2);
            const int cIdx = std::clamp(cfg.minimapCorner, 0, 3);
            char st1[128];
            std::snprintf(st1, sizeof(st1), "HUD: %s  ·  Zoom: %s (%dm)  ·  %s  ·  %s",
                          kPresets[pIdx], kZooms[zIdx], static_cast<int>(std::lround(cfg.zoomMeters)),
                          cfg.rotateWithPlayer ? "Heading-Up" : "North-Up", kCorners[cIdx]);
            const bool autoOn = planner && planner->autoBundle;
            const bool lockOn = (planner && planner->locked) || logi.route.locked;
            const bool overOn = planner && planner->allowOverpack;
            const int budget = planner ? planner->slotBudget : cfg.routeSlotBudget;
            const std::string budStr =
                (planner && !planner->slotBudgetManual)
                    ? "Auto"
                    : (budget > 0 ? (std::to_string(budget) + "s") : "Unlim");
            dl->AddText(fBold, bsz - 0.5f, ImVec2(smin.x + 12.0f, smin.y + 6.0f), kColTextPrimary,
                        FitText(fBold, bsz - 0.5f, st1, smax.x - smin.x - 24.0f).c_str());
            const float chipSz = std::max(12.0f, bsz - 2.0f);
            float cx = smin.x + 12.0f;
            const float cy = smin.y + 26.0f;
            const auto drawStatusChip = [&](const std::string& label, ImU32 bg, ImU32 fg,
                                            ImU32 border) {
                if (cx >= smax.x - 36.0f) return;
                const ImVec2 ts = fBold->CalcTextSizeA(chipSz, 200.0f, 0.0f, label.c_str());
                if (cx + ts.x + 11.0f > smax.x - 8.0f) return;
                const ImVec2 chip = DrawBadge(dl, fBold, chipSz, ImVec2(cx, cy), label.c_str(), bg,
                                              fg, border);
                cx += chip.x + 6.0f;
            };
            drawStatusChip("BUDGET " + budStr, ScaleAlpha(kColCyan, 0.14f), kColCyan, kColCyan);
            drawStatusChip(autoOn ? "AUTO-BUNDLE ON" : "AUTO-BUNDLE OFF",
                           autoOn ? ScaleAlpha(kColEmerald, 0.15f) : kColBgPill,
                           autoOn ? kColEmerald : kColTextMuted,
                           autoOn ? kColEmerald : kColBorder);
            drawStatusChip(lockOn ? "PLAN LOCKED" : "LOCK OFF",
                           lockOn ? ScaleAlpha(kColWarn, 0.18f) : kColBgPill,
                           lockOn ? kColWarn : kColTextMuted, lockOn ? kColWarn : kColBorder);
            drawStatusChip(overOn ? "OVERPACK ON" : "OVERPACK OFF",
                           overOn ? ScaleAlpha(kColAmber, 0.16f) : kColBgPill,
                           overOn ? kColAmber : kColTextMuted, overOn ? kColAmber : kColBorder);
        }
    }

    char hintBuf[112];
    if (tab == 3) {
        std::snprintf(hintBuf, sizeof(hintBuf), "[ ] or / Switch Tab  ·  %s / Esc Close",
                      FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    } else {
        std::snprintf(hintBuf, sizeof(hintBuf), "Page %d/%d  ·  [ ] or / Tab  ·  PgUp/PgDn  ·  %s / Esc Close",
                      curPage + 1, totalPages, FormatVirtualKeyName(cfg.hotkeyToggleBoard).c_str());
    }
    const ImVec2 hPos(pmin.x + pad, pmax.y - bsz - 10.0f);
    dl->AddText(fSmall, bsz, hPos, kColTextMuted, hintBuf);
    if (tab != 3 && totalPages > 1) {
        const ImVec2 hs = fSmall->CalcTextSizeA(bsz, 480.0f, 0.0f, hintBuf);
        float pipX = hPos.x + hs.x + 14.0f;
        const float pipY = hPos.y + bsz * 0.52f;
        const int maxPips = std::min(totalPages, 12);
        for (int pi = 0; pi < maxPips; ++pi) {
            const bool cur = (pi == curPage);
            const float pw = cur ? 14.0f : 6.0f;
            if (pipX + pw > pmax.x - pad - 220.0f) break;
            dl->AddRectFilled(ImVec2(pipX, pipY - 2.5f), ImVec2(pipX + pw, pipY + 2.5f),
                              cur ? kColAmber : IM_COL32(148, 163, 184, 96), 2.5f);
            pipX += pw + 4.0f;
        }
    }

    if (session &&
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
            addPart(FormatDist(session->distanceDrivenMeters, metric));
        }
        const ImVec2 ss = fSmall->CalcTextSizeA(bsz, 460.0f, 0.0f, sess.c_str());
        dl->AddText(fBold, bsz, ImVec2(pmax.x - pad - ss.x, pmax.y - bsz - 10.0f), kColEmerald,
                    sess.c_str());
    }
    return totalPages;
}

void DrawMilestoneRibbon(ImDrawList* dl, const MilestoneBanner& banner, const Config& cfg,
                         const UiFonts& fonts, ImTextureID blurTex, ImTextureID atlasTex,
                         float minTopY = 0.0f) {
    if (!dl || banner.headline.empty()) return;
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szBold = fBold->FontSize > 0 ? fBold->FontSize : 26.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float kickSz = std::max(13.5f, szSmall - 3.5f);

    const float enterT = std::clamp(banner.elapsedSec / 0.30f, 0.0f, 1.0f);
    const float enterEase = 1.0f - (1.0f - enterT) * (1.0f - enterT) * (1.0f - enterT);
    const float remain = std::max(0.0f, banner.durationSec - banner.elapsedSec);
    const float exitEase = std::clamp(remain / 0.55f, 0.0f, 1.0f);
    const float alpha = enterEase * exitEase;
    if (alpha <= 0.02f) return;

    ImU32 accent = kColAmber;
    switch (banner.kind) {
        case MilestoneKind::MissionComplete: accent = kColAmber; break;
        case MilestoneKind::CargoDelivered: accent = kColEmerald; break;
        case MilestoneKind::WatchpointFound: accent = kColCyan; break;
        case MilestoneKind::UpgradeFound: accent = kColViolet; break;
    }

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ks = fBold->CalcTextSizeA(kickSz, 260.0f, 0.0f, banner.kicker.c_str());
    const ImVec2 hs = fBold->CalcTextSizeA(szBold, 480.0f, 0.0f, banner.headline.c_str());
    const ImVec2 ss = banner.subline.empty()
                          ? ImVec2(0.0f, 0.0f)
                          : fSmall->CalcTextSizeA(szSmall, 440.0f, 0.0f, banner.subline.c_str());
    const float contentW = std::max({ks.x + 28.0f, hs.x, ss.x});
    const float bw = std::clamp(contentW + 64.0f, 300.0f, std::min(560.0f, io.DisplaySize.x * 0.52f));
    const float bh = kickSz + szBold + (banner.subline.empty() ? 22.0f : (szSmall + 26.0f));
    const float targetY = std::max({118.0f, cfg.topClearance + 98.0f, minTopY + 8.0f});
    const float y = targetY - (1.0f - enterEase) * 20.0f;
    const ImVec2 pmin((io.DisplaySize.x - bw) * 0.5f, y);
    const ImVec2 pmax(pmin.x + bw, y + bh);

    DrawChamferedPanel(dl, pmin, pmax, ChamferSpec{5.0f, 16.0f, 5.0f, 16.0f},
                       PanelMaterial::Carbon, alpha, accent, true, blurTex, atlasTex,
                       io.DisplaySize, true, true);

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
    float cy = pmin.y + 9.0f;
    // Kicker ribbon
    if (alpha * kProg > 0.02f) {
        const float ka = alpha * kProg;
        const float ky = cy + (1.0f - kProg) * 6.0f;
        const float kw = ks.x + 18.0f;
        const ImVec2 k0(cx - kw * 0.5f, ky);
        const ImVec2 k1(cx + kw * 0.5f, ky + kickSz + 4.0f);
        DrawSkewedRibbon(dl, k0, k1, 4.0f, ScaleAlpha(accent, 0.24f * ka),
                         ScaleAlpha(accent, 0.14f * ka), ScaleAlpha(accent, 0.65f * ka),
                         atlasTex, ScaleAlpha(accent, 0.14f * ka));
        dl->AddText(fBold, kickSz, ImVec2(cx - ks.x * 0.5f, ky + 2.0f), ScaleAlpha(accent, ka),
                    banner.kicker.c_str());
    }
    cy += kickSz + 8.0f;

    if (alpha * hProg > 0.02f) {
        const float ha = alpha * hProg;
        const float hy = cy + (1.0f - hProg) * 6.0f;
        const std::string fitHead = FitText(fBold, szBold, banner.headline, bw - 32.0f);
        const ImVec2 fhs = fBold->CalcTextSizeA(szBold, bw - 32.0f, 0.0f, fitHead.c_str());
        DrawShadowText(dl, fBold, szBold, ImVec2(cx - fhs.x * 0.5f, hy),
                       ScaleAlpha(kColTextPrimary, ha), fitHead.c_str());
    }
    cy += szBold + 3.0f;

    if (!banner.subline.empty() && alpha * sProg > 0.02f) {
        const float sa = alpha * sProg;
        const float sy = cy + (1.0f - sProg) * 6.0f;
        const std::string fitSub = FitText(fSmall, szSmall, banner.subline, bw - 32.0f);
        const ImVec2 fss = fSmall->CalcTextSizeA(szSmall, bw - 32.0f, 0.0f, fitSub.c_str());
        dl->AddText(fSmall, szSmall, ImVec2(cx - fss.x * 0.5f, sy), ScaleAlpha(accent, sa * 0.92f),
                    fitSub.c_str());
    }
}

float DrawToastPill(ImDrawList* dl, const UiToast& toast, const Config& cfg, const UiFonts& fonts,
                    ImTextureID blurTex, ImTextureID atlasTex, float minTopY = 0.0f,
                    HudRuntimeState::ToastStackState* stack = nullptr) {
    if (toast.remainingSec <= 0.0f || toast.text.empty()) return minTopY;
    const ToastVisual tv = EvaluateToastVisual(toast.remainingSec, toast.totalDurationSec);
    if (tv.alpha <= 0.02f) return minTopY;

    ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
    ImFont* fBold = fonts.bold ? fonts.bold : fSmall;
    const float sz = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;

    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    const float maxTextW = std::min(560.0f, io.DisplaySize.x * 0.56f);
    const std::string fitTxt = FitText(fBold, sz, toast.text, maxTextW);
    const ImVec2 ts = fBold->CalcTextSizeA(sz, maxTextW + 8.0f, 0.0f, fitTxt.c_str());
    const float bw = ts.x + 34.0f;
    const float bh = sz + 13.0f;
    const float bx = (io.DisplaySize.x - bw) * 0.5f;
    const float by = std::max({72.0f, cfg.topClearance + 54.0f, minTopY + 6.0f}) + tv.offsetY;
    const ImVec2 pmin(bx, by);
    const ImVec2 pmax(bx + bw, by + bh);
    const ImU32 accent = toast.accent ? toast.accent : kColAmber;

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
                    const float gx = (io.DisplaySize.x - gw) * 0.5f;
                    const ImVec2 gmin(gx, by + 6.0f);
                    const ImVec2 gmax(gx + gw, by + 6.0f + bh);
                    const ImU32 gAccent = stack->ghostAccent ? stack->ghostAccent : kColAmber;
                    DrawChamferedPanel(dl, gmin, gmax, ChamferSpec{4.0f, 12.0f, 4.0f, 12.0f},
                                       PanelMaterial::Carbon, gAlpha, gAccent, false, 0, atlasTex,
                                       io.DisplaySize, false, true);
                    const std::string fitGhost =
                        FitText(fSmall, sz, stack->ghostText, std::max(40.0f, gw - 28.0f));
                    const ImVec2 gts = fSmall->CalcTextSizeA(sz, gw, 0.0f, fitGhost.c_str());
                    dl->AddText(fSmall, sz,
                                ImVec2(gmin.x + 14.0f, gmin.y + (bh - gts.y) * 0.5f),
                                ScaleAlpha(kColTextMuted, gAlpha), fitGhost.c_str());
                    hasGhost = true;
                }
                stack->ghostFadeSec = std::max(0.0f, stack->ghostFadeSec - dt);
            }
        }
    }

    DrawChamferedPanel(dl, pmin, pmax, ChamferSpec{4.0f, 12.0f, 4.0f, 12.0f},
                       PanelMaterial::Carbon, tv.alpha, accent, true, blurTex, atlasTex,
                       io.DisplaySize, true, true);
    if (tv.sheenT > 0.0f && tv.sheenT < 1.0f) {
        DrawShimmerSweep(dl, pmin, pmax, tv.sheenT, accent, 0.22f * tv.alpha);
    }
    if (tv.progressFrac > 0.01f) {
        const float barSpan = std::max(0.0f, bw - 24.0f) * tv.progressFrac;
        if (barSpan >= 1.5f) {
            dl->AddRectFilled(ImVec2(pmin.x + 12.0f, pmax.y - 2.5f),
                              ImVec2(pmin.x + 12.0f + barSpan, pmax.y - 1.0f),
                              ScaleAlpha(accent, 0.78f * tv.alpha), 0.75f);
        }
    }
    dl->AddText(fBold, sz, ImVec2(pmin.x + 17.0f, pmin.y + (bh - ts.y) * 0.5f),
                ScaleAlpha(kColTextPrimary, tv.alpha), fitTxt.c_str());
    return hasGhost ? (pmax.y + 6.0f) : pmax.y;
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

    const bool haveLevel = level && level->loaded;
    const bool presetHidden = (cfg.hudPreset == 3);
    const bool showMinimap = !presetHidden && cfg.minimapEnabled;
    const bool showStatus = !presetHidden && cfg.hudPreset == 0 && cfg.showStatus;
    const bool showQuest = !presetHidden && cfg.hudPreset <= 1 && cfg.showQuestPanel;
    const bool showNearby = !presetHidden && cfg.hudPreset == 0 && cfg.showNearbyNeeds;

    const ImGuiIO& ioEarly = ImGui::GetIO();
    const float dtEarly = std::clamp(ioEarly.DeltaTime, 0.0f, 0.25f);
    if (!showMinimap && !showStatus && !showQuest && !showNearby && !cfg.showLogisticsBoard) {
        if (toast && toast->remainingSec > 0.0f) {
            DrawToastPill(dl, *toast, cfg, fonts, blurTex, hudAtlasTex, 0.0f, &state.toastStack);
        } else {
            state.toastStack.lastRemaining = 0.0f;
            state.toastStack.ghostFadeSec =
                std::max(0.0f, state.toastStack.ghostFadeSec - dtEarly);
        }
        return;
    }

    if (planner && haveLevel) {
        if (planner->levelId != level->id) {
            planner->levelId = level->id;
            planner->selectedKeys.clear();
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
    }

    MapLogistics syncLogi;
    if (!precomputedLogi) {
        if (haveLevel) {
            syncLogi = BuildMapLogistics(*level, gs, save, cfg, strings, siblings, planner,
                                         worldVehicles);
        } else {
            syncLogi = BuildMinimalLogistics(level, save, strings);
        }
    }
    const MapLogistics& logi = precomputedLogi ? *precomputedLogi : syncLogi;

    if (feedback) {
        feedback->quickWinKeys.clear();
        feedback->quickWinTitles.clear();
        feedback->activePickupKey.clear();
        feedback->activePickupZone.clear();
        feedback->maxBoardPage = 0;
        for (const TripSuggestion& qw : logi.quickWins) {
            feedback->quickWinKeys.push_back(qw.key);
            feedback->quickWinTitles.push_back(qw.questTitle);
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
    }

    const ImTextureID effBlur = cfg.frostedGlass ? blurTex : static_cast<ImTextureID>(0);
    const ImGuiIO& io = ImGui::GetIO();
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);

    // Track live session accomplishments & milestone celebrations (missions, cargo, WT, upgrades)
    state.milestones.Update(save, level, gs, strings, dt, logi.watchpointsDone,
                            logi.watchpointsTotal, logi.upgradesDone, logi.upgradesTotal);

    const bool boardOpen = cfg.showLogisticsBoard && haveLevel && gs.valid;

    // 0. Directional Peripheral Tip-Over Edge Halo (smoothed attack/release, drawn beneath HUD)
    if (!presetHidden && !boardOpen && gs.valid && cfg.showInstruments) {
        const TipEdgeHalo rawHalo =
            ComputeTipEdgeHalo(gs.rollDeg, gs.rollRateDegPerSec, gs.pitchDeg);
        const TipEdgeHalo halo =
            state.haloSmoother.Update(haveLevel ? level->id : std::string{}, rawHalo, dt);
        if (halo.leftAlpha > 0.01f || halo.rightAlpha > 0.01f || halo.pitchAlpha > 0.01f) {
            const float pulse =
                0.72f + 0.28f * static_cast<float>(std::sin(ImGui::GetTime() * kTwoPi * 2.8));
            DrawDirectionalTipHalo(dl, io.DisplaySize, halo, pulse, kColAmber, kColDanger);
        }
    }

    // Track live spilled/dropped cargo outside dropoff zones
    bool nearDropoffZone = false;
    if (gs.valid && haveLevel) {
        for (const RouteStop& st : logi.route.stops) {
            if (st.kind == RouteStopKind::Dropoff &&
                std::hypot(st.x - gs.position.x, st.z - gs.position.z) <= 68.0f) {
                nearDropoffZone = true;
                break;
            }
        }
        if (!nearDropoffZone) {
            for (const Zone& z : level->zones) {
                if ((HasType(z, "dropoff") || HasType(z, "objective_cargo") ||
                     HasType(z, "objective")) &&
                    std::hypot(z.x - gs.position.x, z.z - gs.position.z) <= 68.0f) {
                    nearDropoffZone = true;
                    break;
                }
            }
        }
    }
    state.cargoLoss.Update(haveLevel ? level->id : std::string{}, gs, save, strings,
                           nearDropoffZone, dt);
    const DroppedCargoAlert* droppedCargoPtr =
        state.cargoLoss.alert.active ? &state.cargoLoss.alert : nullptr;

    // Cached O(1) surface profile for the active road leg (recomputed only on >=8m move or leg change)
    const RouteSurfaceProfile* activeSurfProfPtr = nullptr;
    if (haveLevel && gs.valid && level->roadGrid && level->roadGrid->loaded() &&
        logi.route.active && logi.route.activeStopIndex >= 0 &&
        logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size())) {
        const RouteStop& activeSt =
            logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
        if (activeSt.legPoints.size() >= 2) {
            const std::string skey = std::to_string(activeSt.stepNumber) + ":" + activeSt.zoneId;
            const RouteSurfaceProfile& prof = state.surfCache.GetOrCompute(
                level->id, skey, activeSt.legPoints.size(), logi.activeBlockerMask,
                logi.builtBlockerMask, gs.position.x, gs.position.z, [&]() {
                    return ComputeRouteSurfaceProfile(
                        activeSt.legPoints, gs.position.x, gs.position.z, true, *level->roadGrid,
                        logi.activeBlockerMask, logi.builtBlockerMask);
                });
            if (prof.totalMeters >= 15.0f) {
                activeSurfProfPtr = &prof;
            }
        }
    }

    MinimapRect mapRect{};
    const bool minimapDrawn = !boardOpen && showMinimap && gs.valid && haveLevel && mapTex;
    if (minimapDrawn) {
        mapRect = DrawMinimap(dl, gs, save, cfg, *level, mapTex, strings, logi, fonts, effBlur,
                              hudAtlasTex, state, droppedCargoPtr, activeSurfProfPtr);
    }

    // 1. Top-Center Horizon Compass + Co-Driver Cue (returns bottom Y so toasts/ribbons never collide)
    float topStackBottomY = 0.0f;
    if (!boardOpen && (showStatus || showQuest)) {
        topStackBottomY = DrawHorizonCompassBar(dl, gs, save, cfg, level, logi, fonts, effBlur,
                                                hudAtlasTex, showStatus, showQuest, state,
                                                droppedCargoPtr, activeSurfProfPtr);
    }

    // 2. Bottom-Center Visual Rig & Cargo Bay
    if (!boardOpen && showQuest) {
        DrawRigCargoBay(dl, save, cfg, strings, logi, fonts, effBlur, hudAtlasTex, mapRect, state);
    }

    // 3. Tier 2 Stopped Dispatch Drawer (spring-glides in smoothly after >=1.5s stationary)
    auto& dw = state.drawer;
    if (!haveLevel || level->id != dw.tier2Level) {
        dw.tier2Level = haveLevel ? level->id : std::string{};
        dw.stoppedOpen = false;
        dw.belowThreshSec = 0.0f;
        dw.drawerAnim = 0.0f;
        dw.drawerOpenSec = 0.0f;
        dw.drawerSpring.Reset();
    }
    if (!gs.valid || logi.route.locked || gs.speedKmh > 5.0f) {
        dw.stoppedOpen = false;
        dw.belowThreshSec = 0.0f;
    } else if (gs.speedKmh < 3.0f) {
        dw.belowThreshSec += dt;
        if (dw.belowThreshSec >= 1.5f) dw.stoppedOpen = true;
    }
    const bool tier2Open =
        showNearby && haveLevel && gs.valid && !logi.route.locked && dw.stoppedOpen &&
        !cfg.showLogisticsBoard;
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
    if (dw.drawerAnim > 0.02f) {
        DrawStoppedDrawer(dl, dw.drawerAnim, dw.drawerOpenSec, save, cfg, logi, fonts, effBlur,
                          hudAtlasTex, mapRect, state, planner);
    }

    // 4. Visual F12 Dispatch Board (with live Session Haul Ledger footer & Legend/Keys tab)
    if (boardOpen) {
        const int totalPages = DrawLogisticsBoard(dl, *level, save, strings, logi, cfg, fonts,
                                                  boardPage, effBlur, hudAtlasTex,
                                                  &state.milestones.session, planner, &state.board);
        if (feedback) {
            feedback->maxBoardPage = std::max(0, totalPages - 1);
        }
    } else {
        state.board.wasOpen = false;
        state.board.openSpring.Snap(0.0f);
    }

    // 5. Action Toast + Cinematic Milestone Celebration Ribbon (strictly stacked below Co-Driver bar)
    float floatingTopY = topStackBottomY;
    if (toast && toast->remainingSec > 0.0f) {
        floatingTopY = DrawToastPill(dl, *toast, cfg, fonts, effBlur, hudAtlasTex, floatingTopY,
                                     &state.toastStack);
    } else {
        state.toastStack.lastRemaining = 0.0f;
        state.toastStack.ghostFadeSec = std::max(0.0f, state.toastStack.ghostFadeSec - dt);
    }
    if (!presetHidden && !boardOpen) {
        if (const MilestoneBanner* mb = state.milestones.ActiveBanner()) {
            DrawMilestoneRibbon(dl, *mb, cfg, fonts, effBlur, hudAtlasTex, floatingTopY);
        }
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

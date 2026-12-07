// SPDX-License-Identifier: MIT
#include "ui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// Option D — Stealth Floating Scrim palette:
// Unified neutral monochrome chrome + shadowed floating text + colored semantic icons.
constexpr ImU32 kColBgCard = IM_COL32(11, 14, 20, 228);
constexpr ImU32 kColBgHud = IM_COL32(11, 14, 20, 178);
constexpr ImU32 kColBgPill = IM_COL32(11, 14, 20, 162);
constexpr ImU32 kColBorder = IM_COL32(255, 255, 255, 28);
constexpr ImU32 kColBorderStrong = IM_COL32(255, 255, 255, 54);
constexpr ImU32 kColDivider = IM_COL32(255, 255, 255, 26);

constexpr ImU32 kColTextPrimary = IM_COL32(244, 247, 251, 255);
constexpr ImU32 kColTextSecondary = IM_COL32(203, 213, 225, 245);
constexpr ImU32 kColTextMuted = IM_COL32(148, 163, 184, 232);

constexpr ImU32 kColAmber = IM_COL32(245, 184, 65, 255);
constexpr ImU32 kColEmerald = IM_COL32(52, 211, 153, 255);
constexpr ImU32 kColCyan = IM_COL32(34, 211, 238, 255);
constexpr ImU32 kColSlateBlue = IM_COL32(96, 165, 250, 255);
constexpr ImU32 kColWarn = IM_COL32(251, 146, 60, 255);
constexpr ImU32 kColDanger = IM_COL32(239, 68, 68, 255);
constexpr ImU32 kColViolet = IM_COL32(192, 132, 252, 255);
constexpr ImU32 kColFuelYellow = IM_COL32(250, 204, 21, 255);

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

[[maybe_unused]] std::string Shorten(const std::string& value, size_t limit) {
    if (value.size() <= limit) return value;
    if (limit < 4) return value.substr(0, limit);
    return value.substr(0, limit - 3) + "...";
}

std::string FitText(ImFont* font, float fontSize, const std::string& text, float maxWidth) {
    if (text.empty() || maxWidth <= 4.0f || !font) return {};
    if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, text.c_str()).x <= maxWidth) return text;
    const char* ell = "...";
    const float ellW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, ell).x;
    if (ellW >= maxWidth) return {};
    size_t lo = 0;
    size_t hi = text.size();
    while (lo < hi) {
        const size_t mid = (lo + hi + 1) / 2;
        const std::string cand = text.substr(0, mid);
        if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, cand.c_str()).x + ellW <= maxWidth) {
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    return lo == 0 ? std::string{} : (text.substr(0, lo) + ell);
}

std::string FitLabeledTag(ImFont* font, float fontSize, const std::string& name,
                          const std::string& suffix, float maxWidth) {
    if (suffix.empty()) return FitText(font, fontSize, name, maxWidth);
    const std::string full = name + " " + suffix;
    if (font->CalcTextSizeA(fontSize, 1e6f, 0.0f, full.c_str()).x <= maxWidth) return full;
    const std::string tail = " " + suffix;
    const float tailW = font->CalcTextSizeA(fontSize, 1e6f, 0.0f, tail.c_str()).x;
    if (tailW + 24.0f <= maxWidth) {
        const std::string fitted = FitText(font, fontSize, name, maxWidth - tailW);
        if (!fitted.empty()) return fitted + tail;
    }
    return FitText(font, fontSize, full, maxWidth);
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

std::string FormatSlotsTag(int totalSlots, bool hasLogs, bool longLabel = false) {
    if (totalSlots <= 0 && !hasLogs) return {};
    if (totalSlots > 0 && hasLogs) {
        return std::to_string(totalSlots) + "S+LOG";
    }
    if (hasLogs) return longLabel ? "LOG CARRIER" : "LOGS";
    if (longLabel) {
        return std::to_string(totalSlots) + (totalSlots == 1 ? " SLOT" : " SLOTS");
    }
    return std::to_string(totalSlots) + "s";
}

std::string FormatUnitSlotTag(int slots) {
    if (slots < 0) return "[LOG]";
    return "[" + std::to_string(std::max(1, slots)) + "s]";
}

ImU32 FadeColor(ImU32 color, float fade) {
    const float f = std::clamp(fade, 0.0f, 1.0f);
    const int a = static_cast<int>(((color >> IM_COL32_A_SHIFT) & 0xFF) * f);
    return (color & ~IM_COL32_A_MASK) | (static_cast<ImU32>(a) << IM_COL32_A_SHIFT);
}

void DrawShadowText(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, ImU32 col,
                    const char* text) {
    if (!text || !*text) return;
    const float alphaScale = ((col >> IM_COL32_A_SHIFT) & 0xFF) * (1.0f / 255.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + 1.5f, pos.y + 2.0f),
                FadeColor(IM_COL32(4, 6, 10, 175), alphaScale), text);
    dl->AddText(font, fontSize, ImVec2(pos.x + 0.8f, pos.y + 1.0f),
                FadeColor(IM_COL32(0, 0, 0, 235), alphaScale), text);
    dl->AddText(font, fontSize, pos, col, text);
}

void DrawStealthDivider(ImDrawList* dl, float x0, float x1, float y) {
    const float mid = x0 + (x1 - x0) * 0.68f;
    dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(mid, y + 1.0f), kColDivider, kColDivider,
                                kColDivider, kColDivider);
    dl->AddRectFilledMultiColor(ImVec2(mid, y), ImVec2(x1, y + 1.0f), kColDivider,
                                IM_COL32(255, 255, 255, 0), IM_COL32(255, 255, 255, 0),
                                kColDivider);
}

// Smooth radial/elliptical feathered scrim anchored behind the floating HUD stack.
void DrawStealthScrim(ImDrawList* dl, const ImVec2& origin, float radiusX, float radiusY,
                      int peakAlpha = 204) {
    if (radiusX <= 8.0f || radiusY <= 8.0f || peakAlpha <= 0) return;
    constexpr int kRings = 6;
    constexpr int kSegs = 28;
    constexpr float kStops[kRings + 1] = {0.0f, 0.36f, 0.54f, 0.68f, 0.80f, 0.91f, 1.0f};
    constexpr float kFalloff[kRings + 1] = {1.0f, 0.94f, 0.78f, 0.52f, 0.24f, 0.06f, 0.0f};
    constexpr float kTwoPi = 6.28318530718f;

    const ImVec2 whiteUv = ImGui::GetIO().Fonts->TexUvWhitePixel;
    auto ringCol = [&](int r) -> ImU32 {
        const int a = std::clamp(static_cast<int>(std::round(peakAlpha * kFalloff[r])), 0, 255);
        return IM_COL32(8, 11, 16, a);
    };

    // Center fan for inner core (ring 0 -> ring 1)
    {
        dl->PrimReserve(kSegs * 3, kSegs + 1);
        const ImDrawIdx cIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        dl->PrimWriteVtx(origin, whiteUv, ringCol(0));
        const ImU32 c1 = ringCol(1);
        for (int s = 0; s < kSegs; ++s) {
            const float a = (kTwoPi * static_cast<float>(s)) / static_cast<float>(kSegs);
            dl->PrimWriteVtx(ImVec2(origin.x + std::cos(a) * radiusX * kStops[1],
                                    origin.y + std::sin(a) * radiusY * kStops[1]),
                             whiteUv, c1);
        }
        for (int s = 0; s < kSegs; ++s) {
            dl->PrimWriteIdx(cIdx);
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(cIdx + 1 + s));
            dl->PrimWriteIdx(static_cast<ImDrawIdx>(cIdx + 1 + ((s + 1) % kSegs)));
        }
    }

    // Concentric feathered bands (ring 1 .. kRings)
    for (int r = 1; r < kRings; ++r) {
        const float r0x = radiusX * kStops[r];
        const float r0y = radiusY * kStops[r];
        const float r1x = radiusX * kStops[r + 1];
        const float r1y = radiusY * kStops[r + 1];
        const ImU32 col0 = ringCol(r);
        const ImU32 col1 = ringCol(r + 1);

        dl->PrimReserve(kSegs * 6, kSegs * 2);
        const ImDrawIdx base = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
        for (int s = 0; s < kSegs; ++s) {
            const float a = (kTwoPi * static_cast<float>(s)) / static_cast<float>(kSegs);
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            dl->PrimWriteVtx(ImVec2(origin.x + ca * r0x, origin.y + sa * r0y), whiteUv, col0);
            dl->PrimWriteVtx(ImVec2(origin.x + ca * r1x, origin.y + sa * r1y), whiteUv, col1);
        }
        for (int s = 0; s < kSegs; ++s) {
            const int ns = (s + 1) % kSegs;
            const ImDrawIdx i0 = static_cast<ImDrawIdx>(base + s * 2);
            const ImDrawIdx i1 = static_cast<ImDrawIdx>(base + s * 2 + 1);
            const ImDrawIdx i2 = static_cast<ImDrawIdx>(base + ns * 2);
            const ImDrawIdx i3 = static_cast<ImDrawIdx>(base + ns * 2 + 1);
            dl->PrimWriteIdx(i0);
            dl->PrimWriteIdx(i1);
            dl->PrimWriteIdx(i3);
            dl->PrimWriteIdx(i0);
            dl->PrimWriteIdx(i3);
            dl->PrimWriteIdx(i2);
        }
    }
}

// --- Colored Semantic Vector Icons (chrome stays monochrome, icons carry color) ---

void DrawIconTarget(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    dl->AddCircle(c, r * 0.78f, IM_COL32(0, 0, 0, 190), 16, 2.4f);
    dl->AddCircle(c, r * 0.78f, col, 16, 1.5f);
    dl->AddCircleFilled(c, r * 0.26f, col, 10);
    dl->AddLine(ImVec2(c.x, c.y - r * 1.12f), ImVec2(c.x, c.y - r * 0.72f), col, 1.4f);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.72f), ImVec2(c.x, c.y + r * 1.12f), col, 1.4f);
    dl->AddLine(ImVec2(c.x - r * 1.12f, c.y), ImVec2(c.x - r * 0.72f, c.y), col, 1.4f);
    dl->AddLine(ImVec2(c.x + r * 0.72f, c.y), ImVec2(c.x + r * 1.12f, c.y), col, 1.4f);
}

void DrawIconCube(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    const float dx = r * 0.86f;
    const float dy = r * 0.48f;
    const ImVec2 top(c.x, c.y - r * 0.96f);
    const ImVec2 right(c.x + dx, c.y - dy);
    const ImVec2 botR(c.x + dx, c.y + dy);
    const ImVec2 bot(c.x, c.y + r * 0.96f);
    const ImVec2 botL(c.x - dx, c.y + dy);
    const ImVec2 left(c.x - dx, c.y - dy);
    const ImVec2 hex[6] = {top, right, botR, bot, botL, left};
    dl->AddConvexPolyFilled(hex, 6, IM_COL32(8, 11, 16, 175));
    dl->AddPolyline(hex, 6, col, ImDrawFlags_Closed, 1.5f);
    dl->AddLine(left, c, col, 1.3f);
    dl->AddLine(right, c, col, 1.3f);
    dl->AddLine(c, bot, col, 1.3f);
}

void DrawIconPortal(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    // Tunnel arch + upward chevron
    dl->PathArcTo(ImVec2(c.x, c.y - r * 0.1f), r * 0.78f, 3.14159265f, 6.2831853f, 10);
    dl->PathLineTo(ImVec2(c.x + r * 0.78f, c.y + r * 0.88f));
    dl->PathStroke(col, 0, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.78f, c.y - r * 0.1f),
                ImVec2(c.x - r * 0.78f, c.y + r * 0.88f), col, 1.5f);
    dl->AddLine(ImVec2(c.x, c.y + r * 0.88f), ImVec2(c.x, c.y + r * 0.05f), col, 1.5f);
    dl->AddLine(ImVec2(c.x - r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
    dl->AddLine(ImVec2(c.x + r * 0.34f, c.y + r * 0.38f), ImVec2(c.x, c.y + r * 0.02f), col, 1.5f);
}

void DrawIconRoute(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    const ImVec2 p0(c.x - r * 0.78f, c.y + r * 0.72f);
    const ImVec2 p1(c.x - r * 0.78f, c.y - r * 0.05f);
    const ImVec2 p2(c.x + r * 0.78f, c.y + r * 0.05f);
    const ImVec2 p3(c.x + r * 0.78f, c.y - r * 0.75f);
    dl->AddBezierCubic(p0, p1, p2, p3, IM_COL32(0, 0, 0, 190), 2.5f, 12);
    dl->AddBezierCubic(p0, p1, p2, p3, col, 1.6f, 12);
    dl->AddCircleFilled(p0, r * 0.28f, col, 8);
    dl->AddLine(ImVec2(p3.x - r * 0.44f, p3.y + r * 0.06f), p3, col, 1.5f);
    dl->AddLine(ImVec2(p3.x - r * 0.04f, p3.y + r * 0.46f), p3, col, 1.5f);
}

void DrawIconCheck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    dl->AddCircleFilled(c, r * 0.92f, IM_COL32(8, 11, 16, 165), 14);
    dl->AddCircle(c, r * 0.92f, FadeColor(col, 0.55f), 14, 1.3f);
    const ImVec2 pts[3] = {
        ImVec2(c.x - r * 0.44f, c.y + r * 0.04f),
        ImVec2(c.x - r * 0.10f, c.y + r * 0.38f),
        ImVec2(c.x + r * 0.48f, c.y - r * 0.32f),
    };
    dl->AddPolyline(pts, 3, col, 0, 1.8f);
}

void DrawIconTruck(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    const ImVec2 bedMin(c.x - r * 0.98f, c.y - r * 0.52f);
    const ImVec2 bedMax(c.x + r * 0.22f, c.y + r * 0.40f);
    dl->AddRectFilled(bedMin, bedMax, IM_COL32(8, 11, 16, 175), 1.0f);
    dl->AddRect(bedMin, bedMax, col, 1.0f, 0, 1.4f);
    const ImVec2 cab[4] = {
        ImVec2(c.x + r * 0.22f, c.y - r * 0.22f),
        ImVec2(c.x + r * 0.68f, c.y - r * 0.22f),
        ImVec2(c.x + r * 0.98f, c.y + r * 0.12f),
        ImVec2(c.x + r * 0.98f, c.y + r * 0.40f),
    };
    dl->AddLine(cab[0], cab[1], col, 1.4f);
    dl->AddLine(cab[1], cab[2], col, 1.4f);
    dl->AddLine(cab[2], cab[3], col, 1.4f);
    dl->AddLine(ImVec2(c.x + r * 0.22f, c.y + r * 0.40f), cab[3], col, 1.4f);
    dl->AddCircleFilled(ImVec2(c.x - r * 0.52f, c.y + r * 0.56f), r * 0.25f, col, 10);
    dl->AddCircleFilled(ImVec2(c.x + r * 0.58f, c.y + r * 0.56f), r * 0.25f, col, 10);
}

void DrawIconFuel(ImDrawList* dl, const ImVec2& c, float r, ImU32 col) {
    const ImVec2 bmin(c.x - r * 0.68f, c.y - r * 0.85f);
    const ImVec2 bmax(c.x + r * 0.38f, c.y + r * 0.85f);
    dl->AddRectFilled(bmin, bmax, IM_COL32(8, 11, 16, 185), 1.5f);
    dl->AddRect(bmin, bmax, col, 1.5f, 0, 1.4f);
    dl->AddRectFilled(ImVec2(bmin.x + 2.0f, bmin.y + 2.0f),
                      ImVec2(bmax.x - 2.0f, c.y - r * 0.08f), col, 0.5f);
    dl->AddLine(ImVec2(bmax.x, c.y - r * 0.25f), ImVec2(c.x + r * 0.76f, c.y + r * 0.05f), col, 1.4f);
    dl->AddLine(ImVec2(c.x + r * 0.76f, c.y + r * 0.05f),
                ImVec2(c.x + r * 0.76f, c.y + r * 0.68f), col, 1.4f);
}

void DrawIconTilt(ImDrawList* dl, const ImVec2& c, float r, ImU32 ringCol, ImU32 barCol,
                  float rollDeg, float pitchDeg) {
    dl->AddCircleFilled(c, r, IM_COL32(8, 11, 16, 185), 14);
    dl->AddCircle(c, r, ringCol, 14, 1.4f);
    const float rollRad = std::clamp(rollDeg, -45.0f, 45.0f) * 0.01745329252f;
    const float pitchShift = std::clamp(pitchDeg / 35.0f, -1.0f, 1.0f) * (r * 0.34f);
    const float rc = std::cos(rollRad) * (r - 1.6f);
    const float rs = std::sin(rollRad) * (r - 1.6f);
    dl->AddLine(ImVec2(c.x - rc, c.y + pitchShift - rs),
                ImVec2(c.x + rc, c.y + pitchShift + rs), barCol, 1.8f);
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

ImVec2 DrawBadge(ImDrawList* dl, ImFont* font, float fontSize, const ImVec2& pos, const char* text,
                 ImU32 bg, ImU32 fg, ImU32 border = kColBorder) {
    const ImVec2 ts = font->CalcTextSizeA(fontSize, 400.0f, 0.0f, text);
    const float padX = 5.5f;
    const float padY = 1.5f;
    const ImVec2 bmax(pos.x + ts.x + padX * 2.0f, pos.y + ts.y + padY * 2.0f);
    dl->AddRectFilled(pos, bmax, bg, 4.0f);
    if (border != 0) dl->AddRect(pos, bmax, border, 4.0f, 0, 1.0f);
    dl->AddText(font, fontSize, ImVec2(pos.x + padX, pos.y + padY), fg, text);
    return ImVec2(bmax.x - pos.x, bmax.y - pos.y);
}

// Used only for full-screen modal overlays (F12 Logistics Board): unified neutral obsidian frame.
void DrawCardFrame(ImDrawList* dl, const ImVec2& pmin, const ImVec2& pmax, ImU32 /*accentColor*/,
                   ImU32 bgColor = kColBgCard) {
    dl->AddRectFilled(ImVec2(pmin.x + 2.0f, pmin.y + 4.0f),
                      ImVec2(pmax.x + 2.0f, pmax.y + 4.0f), IM_COL32(0, 0, 0, 130), 8.0f);
    dl->AddRectFilled(pmin, pmax, bgColor, 8.0f);
    dl->AddRect(pmin, pmax, kColBorderStrong, 8.0f, 0, 1.0f);
}

// --- Minimap polygon clipper & textured disc drawer ---

struct MapVert {
    ImVec2 pos;
    ImVec2 uv;
};

template <typename EvalFn>
void ClipPolygonHalfPlane(const std::vector<MapVert>& in, std::vector<MapVert>& out,
                          EvalFn&& eval) {
    out.clear();
    if (in.empty()) return;
    const size_t n = in.size();
    for (size_t i = 0; i < n; ++i) {
        const MapVert& a = in[i];
        const MapVert& b = in[(i + 1) % n];
        const float fa = eval(a.uv);
        const float fb = eval(b.uv);
        const bool ina = fa >= 0.0f;
        const bool inb = fb >= 0.0f;
        if (ina && inb) {
            out.push_back(b);
        } else if (ina && !inb) {
            const float t = fa / (fa - fb);
            out.push_back(MapVert{ImVec2(a.pos.x + t * (b.pos.x - a.pos.x),
                                         a.pos.y + t * (b.pos.y - a.pos.y)),
                                  ImVec2(a.uv.x + t * (b.uv.x - a.uv.x),
                                         a.uv.y + t * (b.uv.y - a.uv.y))});
        } else if (!ina && inb) {
            const float t = fa / (fa - fb);
            out.push_back(MapVert{ImVec2(a.pos.x + t * (b.pos.x - a.pos.x),
                                         a.pos.y + t * (b.pos.y - a.pos.y)),
                                  ImVec2(a.uv.x + t * (b.uv.x - a.uv.x),
                                         a.uv.y + t * (b.uv.y - a.uv.y))});
            out.push_back(b);
        }
    }
}

void DrawTexturedMapPoly(ImDrawList* dl, ImTextureID texture, const ImVec2& center, float half,
                         bool circular, float mapPx, float mapPz, float c, float s, float mpp,
                         float mirrorX, float mapX, float mapZ, ImU32 tint) {
    if (!texture || mapX <= 0.0f || mapZ <= 0.0f || (tint & IM_COL32_A_MASK) == 0) return;

    const float hx = mapX * 0.5f;
    const float hz = mapZ * 0.5f;
    auto screenToUv = [&](const ImVec2& p) -> ImVec2 {
        const float sx = p.x - center.x;
        const float sy = p.y - center.y;
        const float rx = (sx * mpp) / mirrorX;
        const float ry = sy * mpp;
        const float dx = c * rx - s * ry;
        const float dz = s * rx + c * ry;
        const float wx = mapPx + dx;
        const float wz = mapPz + dz;
        // Map PNGs follow MapRunner's layout verbatim: u=(x+mapX/2)/mapX, v=(z+mapZ/2)/mapZ
        // (stbi_load row 0 = v=0 = -mapZ/2; WorldToMap already maps +Z North to screen-up).
        return ImVec2((wx + hx) / mapX, (wz + hz) / mapZ);
    };

    std::vector<MapVert> poly;
    if (circular) {
        constexpr int kSegs = 72;
        poly.reserve(kSegs);
        const float r = std::max(4.0f, half - 1.0f);
        constexpr float kTwoPi = 6.28318530718f;
        for (int i = 0; i < kSegs; ++i) {
            const float a = (kTwoPi * static_cast<float>(i)) / static_cast<float>(kSegs);
            const ImVec2 p(center.x + std::cos(a) * r, center.y + std::sin(a) * r);
            poly.push_back(MapVert{p, screenToUv(p)});
        }
    } else {
        const ImVec2 corners[4] = {
            ImVec2(center.x - half, center.y - half),
            ImVec2(center.x + half, center.y - half),
            ImVec2(center.x + half, center.y + half),
            ImVec2(center.x - half, center.y + half),
        };
        for (const ImVec2& p : corners) poly.push_back(MapVert{p, screenToUv(p)});
    }

    std::vector<MapVert> tmp;
    ClipPolygonHalfPlane(poly, tmp, [](const ImVec2& uv) { return uv.x; });
    ClipPolygonHalfPlane(tmp, poly, [](const ImVec2& uv) { return 1.0f - uv.x; });
    ClipPolygonHalfPlane(poly, tmp, [](const ImVec2& uv) { return uv.y; });
    ClipPolygonHalfPlane(tmp, poly, [](const ImVec2& uv) { return 1.0f - uv.y; });

    if (poly.size() < 3) return;

    const int n = static_cast<int>(poly.size());
    const bool pushTex = (texture != dl->_CmdHeader.TextureId);
    if (pushTex) dl->PushTextureID(texture);

    dl->PrimReserve((n - 2) * 3, n);
    const ImDrawIdx baseIdx = static_cast<ImDrawIdx>(dl->_VtxCurrentIdx);
    for (int i = 0; i < n; ++i) {
        dl->PrimWriteVtx(poly[i].pos, poly[i].uv, tint);
    }
    for (int i = 1; i + 1 < n; ++i) {
        dl->PrimWriteIdx(baseIdx);
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i));
        dl->PrimWriteIdx(static_cast<ImDrawIdx>(baseIdx + i + 1));
    }

    if (pushTex) dl->PopTextureID();
}

enum class MarkerShape { TriangleUp, TriangleDown, Diamond, Square, Circle, Ring, Star, Flag };

MarkerShape ShapeFor(const Zone& z) {
    if (HasType(z, "pickup") || HasType(z, "pickup_manual")) return MarkerShape::TriangleUp;
    if (HasType(z, "dropoff")) return MarkerShape::TriangleDown;
    if (HasType(z, "objective") || HasType(z, "objective_cargo")) return MarkerShape::Diamond;
    if (HasType(z, "garage") || HasType(z, "garage_exit")) return MarkerShape::Square;
    if (HasType(z, "fuel") || HasType(z, "refuel")) return MarkerShape::Circle;
    if (HasType(z, "trailer")) return MarkerShape::Diamond;
    if (HasType(z, "watchpoint")) return MarkerShape::Ring;
    if (HasType(z, "upgrade")) return MarkerShape::Star;
    return MarkerShape::Circle;
}

ImU32 ZoneColor(const Zone& z, const Config& cfg) {
    if (HasType(z, "pickup") && cfg.showPickup) return IM_COL32(60, 220, 120, 240);
    if (HasType(z, "pickup_manual") && cfg.showPickup) return IM_COL32(45, 175, 105, 225);
    if (HasType(z, "dropoff") && cfg.showDropoff) return IM_COL32(255, 140, 48, 240);
    if (HasType(z, "objective") && cfg.showDropoff) return IM_COL32(255, 85, 165, 240);
    if (HasType(z, "objective_cargo") && cfg.showDropoff) return IM_COL32(255, 95, 120, 240);
    if (HasType(z, "garage") && cfg.showGarage) return IM_COL32(80, 155, 255, 240);
    if (HasType(z, "garage_exit") && cfg.showGarage) return IM_COL32(75, 110, 205, 215);
    if (HasType(z, "fuel") && cfg.showFuel) return IM_COL32(255, 215, 64, 245);
    if (HasType(z, "refuel") && cfg.showFuel) return IM_COL32(255, 195, 64, 225);
    if (HasType(z, "trailer") && cfg.showTrailer) return IM_COL32(185, 120, 255, 235);
    if (HasType(z, "watchpoint") && cfg.showWatchpoint) return IM_COL32(64, 220, 255, 235);
    if (HasType(z, "upgrade") && cfg.showUpgrade) return IM_COL32(255, 205, 70, 245);
    if ((HasType(z, "gateway") || HasType(z, "gateway_winch")) && cfg.showGateway)
        return IM_COL32(190, 200, 210, 220);
    return 0;
}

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
            constexpr float kStart = -1.57079632679f;
            constexpr float kStep = 6.28318530718f / 5.0f;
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
    while (dist < endDist) {
        const float dEnd = std::min(endDist, dist + dashLen);
        dl->AddLine(ImVec2(a.x + ux * dist, a.y + uy * dist),
                    ImVec2(a.x + ux * dEnd, a.y + uy * dEnd), color, thickness);
        dist += step;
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

const char* TripBadgeLabel(const TripSuggestion& ts) {
    switch (ts.badge) {
        case TripBadgeKind::GrabHere: return "GRAB HERE";
        case TripBadgeKind::SameCargo: return "SAME CARGO";
        case TripBadgeKind::Onboard: return "ONBOARD";
        case TripBadgeKind::OnRoute: return "ON ROUTE";
        case TripBadgeKind::QuickWin: return "QUICK WIN";
        case TripBadgeKind::Infra:
            if (ts.clearsTrackedDetour) return "FIX ROUTE";
            if (ts.unlocksTrackedCargo) return "UNLOCKS";
            return ts.infraTag.empty() ? "INFRA" : ts.infraTag.c_str();
        case TripBadgeKind::Accept: return "ACCEPT";
        case TripBadgeKind::Nearby:
            if (ts.isBackhaul) return "BACKHAUL";
            if (ts.samePickupWarehouse) return "CO-LOAD";
            if (ts.sameDropoff) return "SAME DROP";
            return ts.isVehicleRecovery ? "TOW" : "NEARBY";
    }
    return "NEARBY";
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

struct Rect2D {
    float x0, y0, x1, y1;
    bool Overlaps(const Rect2D& o) const {
        return !(x1 < o.x0 || x0 > o.x1 || y1 < o.y0 || y0 > o.y1);
    }
};

struct MicroLabel {
    ImVec2 anchor;
    std::string text;
    ImU32 accent;
    int priority;
};

void UpdateBreadcrumbs(std::vector<Vec3>& crumbs, std::string& crumbLevel, const LevelInfo& level,
                       const GameState& gs) {
    if (crumbLevel != level.id) {
        crumbLevel = level.id;
        crumbs.clear();
    }
    if (!gs.valid) return;
    if (!crumbs.empty()) {
        const Vec3& last = crumbs.back();
        const float d =
            std::hypot(gs.position.x - last.x, gs.position.z - last.z);
        if (d >= 120.0f) {
            crumbs.clear();  // vehicle swap / fast travel
        } else if (d < 10.0f) {
            return;
        }
    }
    crumbs.push_back(gs.position);
    if (crumbs.size() > 160) {
        crumbs.erase(crumbs.begin());
    }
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
                             float thickness, bool dashed, bool withChevrons) {
    if (worldPts.size() < 2) return false;

    struct ClippedSeg {
        ImVec2 p0;
        ImVec2 p1;
        float len;
    };
    std::vector<ClippedSeg> segs;
    segs.reserve(worldPts.size() - 1);

    ImVec2 prev = WorldToMap(worldPts[0].x - camX, worldPts[0].z - camZ, c, s, mpp, mirrorX, center);
    for (size_t i = 1; i < worldPts.size(); ++i) {
        const ImVec2 cur =
            WorldToMap(worldPts[i].x - camX, worldPts[i].z - camZ, c, s, mpp, mirrorX, center);
        float t0 = 0.0f, t1 = 1.0f;
        if (ClipSegmentToMap(prev, cur, center, clipR, circular, t0, t1)) {
            const float dx = cur.x - prev.x;
            const float dy = cur.y - prev.y;
            const ImVec2 c0(prev.x + dx * t0, prev.y + dy * t0);
            const ImVec2 c1(prev.x + dx * t1, prev.y + dy * t1);
            const float clen = std::hypot(c1.x - c0.x, c1.y - c0.y);
            if (clen >= 0.7f) {
                segs.push_back(ClippedSeg{c0, c1, clen});
            }
        }
        prev = cur;
    }
    if (segs.empty()) return false;

    if (dashed) {
        constexpr float kDashLen = 6.5f;
        constexpr float kGapLen = 5.0f;
        constexpr float kPeriod = kDashLen + kGapLen;
        float phase = 0.0f;
        for (const ClippedSeg& sg : segs) {
            const float ux = (sg.p1.x - sg.p0.x) / sg.len;
            const float uy = (sg.p1.y - sg.p0.y) / sg.len;
            float cursor = 0.0f;
            while (cursor < sg.len) {
                const float rem = sg.len - cursor;
                const float inCycle = std::fmod(phase, kPeriod);
                if (inCycle < kDashLen) {
                    const float drawLen = std::min(rem, kDashLen - inCycle);
                    const ImVec2 d0(sg.p0.x + ux * cursor, sg.p0.y + uy * cursor);
                    const ImVec2 d1(sg.p0.x + ux * (cursor + drawLen),
                                    sg.p0.y + uy * (cursor + drawLen));
                    dl->AddLine(d0, d1, IM_COL32(6, 10, 16, 150), thickness + 1.8f);
                    dl->AddLine(d0, d1, col, thickness);
                    cursor += drawLen;
                    phase += drawLen;
                } else {
                    const float skipLen = std::min(rem, kPeriod - inCycle);
                    cursor += skipLen;
                    phase += skipLen;
                }
            }
        }
        return true;
    }

    // Solid road route: draw dark casing + soft glow first so road bends join cleanly
    for (const ClippedSeg& sg : segs) {
        dl->AddLine(sg.p0, sg.p1, FadeColor(col, 0.26f), thickness + 4.0f);
        dl->AddLine(sg.p0, sg.p1, IM_COL32(6, 10, 16, 200), thickness + 2.2f);
    }
    float nextChevAt = 24.0f;
    float accumPx = 0.0f;
    for (const ClippedSeg& sg : segs) {
        dl->AddLine(sg.p0, sg.p1, col, thickness);
        if (withChevrons) {
            const float ux = (sg.p1.x - sg.p0.x) / sg.len;
            const float uy = (sg.p1.y - sg.p0.y) / sg.len;
            const float px = -uy;
            const float py = ux;
            while (accumPx + sg.len >= nextChevAt) {
                const float local = nextChevAt - accumPx;
                const ImVec2 tip(sg.p0.x + ux * local, sg.p0.y + uy * local);
                const ImVec2 lWing(tip.x - ux * 5.8f + px * 4.0f, tip.y - uy * 5.8f + py * 4.0f);
                const ImVec2 rWing(tip.x - ux * 5.8f - px * 4.0f, tip.y - uy * 5.8f - py * 4.0f);
                dl->AddLine(lWing, tip, IM_COL32(6, 10, 16, 210), 3.0f);
                dl->AddLine(rWing, tip, IM_COL32(6, 10, 16, 210), 3.0f);
                dl->AddLine(lWing, tip, col, 1.8f);
                dl->AddLine(rWing, tip, col, 1.8f);
                nextChevAt += 56.0f;
            }
            accumPx += sg.len;
        }
    }
    return true;
}

void DrawMinimap(ImDrawList* dl, const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo& level, ImTextureID mapTex, const StringTable& strings,
                 const MapLogistics& logi, const UiFonts& fonts) {
    if (!level.loaded || !mapTex) return;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const bool metric = save.metricSystem;

    // 3-Level Minimap Zoom:
    //   0 = Cruising (cfg.zoomMeters, ~180m)
    //   1 = Regional (520m wide-area road view)
    //   2 = Full-Map Tactical (North-Up square full-map overview showing entire road route)
    const int zoomStep = std::clamp(cfg.minimapZoomStep, 0, 2);
    const bool isRegional = (zoomStep == 1);
    const bool isFullMap = (zoomStep == 2);
    const bool useCircle = isFullMap ? false : cfg.circularMinimap;
    const bool effRotate = isFullMap ? false : cfg.rotateWithPlayer;

    const ImGuiIO& io = ImGui::GetIO();
    const float baseSize = static_cast<float>(cfg.minimapSize);
    const float size = isFullMap
                           ? std::clamp(baseSize * 1.44f, 420.0f, 520.0f)
                           : (isRegional ? std::min(baseSize * 1.10f, 380.0f) : baseSize);
    const float half = size * 0.5f;
    const bool onLeft = cfg.minimapCorner == 1 || cfg.minimapCorner == 3;
    const bool onBottom = cfg.minimapCorner >= 2;
    const float uiScaleY = io.DisplaySize.y > 100.0f ? (io.DisplaySize.y / 1080.0f) : 1.0f;
    const float topMargin = std::max(cfg.minimapMargin, cfg.topClearance * uiScaleY);
    const float bottomMargin = std::max(cfg.minimapMargin, cfg.bottomClearance * uiScaleY);
    const float rawCy = onBottom ? (io.DisplaySize.y - half - bottomMargin) : (half + topMargin);
    const float minCy = half + topMargin + (onBottom ? 62.0f : 0.0f);
    const float maxCy = std::max(minCy, io.DisplaySize.y - half - 22.0f);
    const ImVec2 center(onLeft ? cfg.minimapMargin + half
                               : io.DisplaySize.x - half - cfg.minimapMargin,
                        std::clamp(rawCy, minCy, maxCy));
    const ImVec2 pmin(center.x - half, center.y - half);
    const ImVec2 pmax(center.x + half, center.y + half);
    const float mirrorX = cfg.mirrorMapX ? -1.0f : 1.0f;

    const float effZoomMeters =
        isFullMap ? (0.52f * std::max(level.mapX, level.mapZ))
                  : (isRegional ? std::max(cfg.zoomMeters, 520.0f) : cfg.zoomMeters);
    const float camX = isFullMap ? 0.0f : gs.position.x;
    const float camZ = isFullMap ? 0.0f : gs.position.z;

    static std::string lastLevelId;
    static bool lastRotate = true;
    static int lastZoomStep = 0;
    static float lastValidRotAng = 3.14159265358979f;
    static float smoothAng = 0.0f;
    static bool haveSmooth = false;

    if (effRotate && std::hypot(gs.forward.x, gs.forward.z) > 1e-3f) {
        lastValidRotAng =
            std::atan2(gs.forward.x, -gs.forward.z) + cfg.headingOffsetDeg * 0.01745329252f;
    }
    const float targetAng = effRotate ? lastValidRotAng : 3.14159265358979f;
    if (!haveSmooth || lastLevelId != level.id || lastRotate != effRotate ||
        lastZoomStep != zoomStep) {
        smoothAng = targetAng;
        haveSmooth = true;
        lastLevelId = level.id;
        lastRotate = effRotate;
        lastZoomStep = zoomStep;
    } else if (cfg.smoothHeading) {
        const float diff = std::remainder(targetAng - smoothAng, 6.28318530718f);
        smoothAng += diff * 0.22f;
    } else {
        smoothAng = targetAng;
    }
    const float c = std::cos(smoothAng);
    const float s = std::sin(smoothAng);
    const float mpp = effZoomMeters / half;

    // Soft feathered drop-shadow + dark slate backing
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
                        IM_COL32(255, 255, 255, static_cast<int>(255 * cfg.opacity)));

    dl->PushClipRect(pmin, pmax, true);

    if (useCircle) {
        for (int i = 0; i < 12; ++i) {
            const float a = static_cast<float>(i) * (6.28318530718f / 12.0f);
            const float r0 = half - ((i % 3 == 0) ? 7.0f : 4.0f);
            const float r1 = half - 1.5f;
            dl->AddLine(ImVec2(center.x + std::cos(a) * r0, center.y + std::sin(a) * r0),
                        ImVec2(center.x + std::cos(a) * r1, center.y + std::sin(a) * r1),
                        IM_COL32(200, 220, 240, (i % 3 == 0) ? 95 : 45), 1.2f);
        }
    }

    // Breadcrumb trail (drawn beneath markers)
    static std::vector<Vec3> s_crumbs;
    static std::string s_crumbLevel;
    if (cfg.showBreadcrumbs) {
        UpdateBreadcrumbs(s_crumbs, s_crumbLevel, level, gs);
        for (size_t i = 0; i < s_crumbs.size(); ++i) {
            const float age = static_cast<float>(i + 1) / static_cast<float>(s_crumbs.size());
            const ImVec2 p =
                WorldToMap(s_crumbs[i].x - camX, s_crumbs[i].z - camZ, c, s, mpp, mirrorX, center);
            if (!VisibleInMap(p, center, half, useCircle, -4.0f)) continue;
            const int alpha = static_cast<int>(45.0f + 135.0f * age);
            dl->AddCircleFilled(p, 2.0f, IM_COL32(110, 210, 250, alpha), 8);
        }
    }

    auto routeStopColor = [](RouteStopKind kind) -> ImU32 {
        switch (kind) {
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
        dl->AddLine(startP, endP, FadeColor(col, 0.30f), thickness + 3.0f);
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

    // Multi-stop Road-Following Route Guidance polyline (detouring around broken bridges)
    const bool hasRouteGuide = logi.route.active && logi.route.activeStopIndex >= 0 &&
                               logi.route.activeStopIndex < static_cast<int>(logi.route.stops.size());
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
            const ImU32 legCol = isLeg0 ? routeStopColor(st.kind) : FadeColor(kColCyan, 0.80f);
            if (st.legPoints.size() >= 2) {
                DrawClippedRoadPolyline(dl, st.legPoints, camX, camZ, c, s, mpp, mirrorX, center,
                                        half - 4.0f, useCircle, legCol, isLeg0 ? 2.6f : 1.9f,
                                        !isLeg0 && !isFullMap, isLeg0 || isFullMap);
            } else {
                drawStraightRouteLeg(prevP, curP, legCol, isLeg0 ? 2.3f : 1.7f, !isLeg0, isLeg0);
            }
            prevP = curP;
        }

        // Highlight unfinished bridge/roadblock spans avoided by active detour
        if (logi.route.hasRoadDetour && level.roadGrid && level.roadGrid->loaded()) {
            std::set<std::string> labeledBlockers;
            for (const RoadBlocker& rb : level.roadGrid->blockers()) {
                if (!rb.questId.empty() && save.finished.count(rb.questId)) continue;
                const ImVec2 bp =
                    WorldToMap(rb.x - camX, rb.z - camZ, c, s, mpp, mirrorX, center);
                if (!VisibleInMap(bp, center, half, useCircle, -5.0f)) continue;
                DrawShape(dl, bp, 5.8f * cfg.markerScale, kColWarn, MarkerShape::Diamond);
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

    const auto& wpMap = save.DiscoveredWatchpoints();
    const auto& upgMap = save.CollectedUpgrades();
    const auto wpIt = wpMap.find(level.id);
    const auto upgIt = upgMap.find(level.id);

    // Tier 1: Base POIs & services (decluttered automatically at Regional / Full-Map zoom)
    const bool focusJob = cfg.focusTrackedJob && logi.tracked.hasTracked && logi.tracked.onCurrentMap;
    for (const Zone& z : level.zones) {
        if (cfg.hideCompletedMarkers) {
            const bool isWp =
                z.typeMask ? ((z.typeMask & kZoneBitWatchpoint) != 0) : HasType(z, "watchpoint");
            if (isWp && wpIt != wpMap.end() && wpIt->second.count(z.name)) {
                continue;
            }
            const bool isUpg =
                z.typeMask ? ((z.typeMask & kZoneBitUpgrade) != 0) : HasType(z, "upgrade");
            if (isUpg && upgIt != upgMap.end() && upgIt->second.count(z.name)) {
                continue;
            }
        }

        const bool isSupply = !z.loads.empty() || !z.crafts.empty();
        constexpr uint32_t kMajorInfraMask =
            kZoneBitFuel | kZoneBitRefuel | kZoneBitGarage | kZoneBitWatchpoint |
            kZoneBitUpgrade | kZoneBitGateway | kZoneBitGatewayWinch;
        const bool isMajorInfra =
            isSupply ||
            (z.typeMask ? ((z.typeMask & kMajorInfraMask) != 0)
                        : (HasType(z, "fuel") || HasType(z, "refuel") || HasType(z, "garage") ||
                           HasType(z, "watchpoint") || HasType(z, "upgrade") ||
                           HasType(z, "gateway") || HasType(z, "gateway_winch")));
        const bool isTrackedZone =
            std::find(logi.tracked.stageZoneIds.begin(), logi.tracked.stageZoneIds.end(), z.name) !=
            logi.tracked.stageZoneIds.end();
        if (isFullMap && !isMajorInfra && !isTrackedZone) continue;

        const float dx = z.x - camX;
        const float dz = z.z - camZ;
        const float distFromCam = std::sqrt(dx * dx + dz * dz);
        if (!isFullMap && distFromCam > effZoomMeters * 1.08f) continue;
        const ImVec2 p = WorldToMap(dx, dz, c, s, mpp, mirrorX, center);
        if (!VisibleInMap(p, center, half, useCircle, -4.0f)) continue;

        const ImU32 color = ZoneColor(z, cfg);
        const bool giver = (!z.task.empty() && cfg.showTaskGiver && !save.finished.count(z.task)) ||
                           (!z.contract.empty() && cfg.showContractGiver &&
                            !save.finished.count(z.contract));
        if (color == 0 && !giver) continue;

        float fade = isFullMap ? 0.90f
                               : std::clamp(1.15f - distFromCam / effZoomMeters, 0.35f, 1.0f);
        if ((focusJob || isRegional) && !isTrackedZone && !isMajorInfra) {
            fade *= isRegional ? 0.35f : 0.45f;
        }
        const float zoomShrink = isFullMap ? 0.86f : (isRegional ? 0.92f : 1.0f);
        const float r =
            4.6f * cfg.markerScale * zoomShrink * std::clamp(fade + 0.15f, 0.7f, 1.0f);
        if (color != 0) DrawShape(dl, p, r, FadeColor(color, fade), ShapeFor(z));
        if (giver && !isFullMap) {
            dl->AddCircle(p, r + 3.0f,
                          FadeColor(z.contract.empty() ? kColCyan : kColSlateBlue, fade), 14, 1.4f);
        }
    }

    // Tier 2: Non-tracked open quest pins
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
            const float rad = pin.sharesTrackedCargo ? 7.0f : (pin.status == QuestStatus::Active ? 6.4f : 5.4f);
            dl->AddCircleFilled(p, rad, IM_COL32(10, 14, 20, 175), 16);
            dl->AddCircle(p, rad, ringCol, 16,
                          (pin.sharesTrackedCargo || pin.status == QuestStatus::Active) ? 2.0f : 1.5f);
            if (pin.sharesTrackedCargo) {
                dl->AddCircle(p, rad + 2.5f, FadeColor(kColEmerald, 0.55f), 16, 1.1f);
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
                labels.push_back(MicroLabel{p, lbl, ringCol,
                                            pin.sharesTrackedCargo ? 85 : (pin.onRoute ? 70 : 50)});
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

    // Tier 2.5: Top 3 Quick Wins & On-Route road-following trip legs
    if (cfg.showQuestZones && !logi.quickWins.empty()) {
        const size_t shownLegs = std::min<size_t>(logi.quickWins.size(), isFullMap ? 2 : 3);
        const float dimAlpha = logi.route.hasBundled ? 0.36f : 0.72f;
        for (size_t qi = 0; qi < shownLegs; ++qi) {
            const TripSuggestion& qw = logi.quickWins[qi];
            if (qw.selected && hasRouteGuide) continue;
            const ImU32 qcol = TripBadgeColor(qw.badge);
            const ImVec2 dp = WorldToMap(qw.dropoffX - camX, qw.dropoffZ - camZ, c, s, mpp, mirrorX,
                                         center);
            bool ppVisible = false;
            ImVec2 pp{};
            if (qw.hasPickup) {
                pp = WorldToMap(qw.pickupX - camX, qw.pickupZ - camZ, c, s, mpp, mirrorX, center);
                if (qw.haulRoadPoints.size() >= 2) {
                    DrawClippedRoadPolyline(dl, qw.haulRoadPoints, camX, camZ, c, s, mpp, mirrorX,
                                            center, half - 4.0f, useCircle,
                                            FadeColor(qcol, dimAlpha), 1.6f, true, false);
                } else {
                    DrawDashedClippedLine(dl, pp, dp, center, half - 4.0f, useCircle,
                                          FadeColor(qcol, dimAlpha), 1.6f, 6.0f, 5.0f);
                }
                ppVisible = VisibleInMap(pp, center, half, useCircle, -5.0f);
                if (ppVisible) {
                    DrawShape(dl, pp, 4.8f * cfg.markerScale,
                              FadeColor(qcol, logi.route.hasBundled ? 0.55f : 1.0f),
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
                const ImU32 badgeCol = FadeColor(qcol, logi.route.hasBundled ? 0.55f : 1.0f);
                dl->AddRectFilled(rmin, rmax, IM_COL32(10, 15, 22, 220), 4.0f);
                dl->AddRect(rmin, rmax, badgeCol, 4.0f, 0, 1.6f);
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

    // Low-fuel edge pointer to nearest fuel station when route exceeds remaining fuel range
    if (logi.route.lowFuelForRoute && logi.nearestFuelDist < 1e29f) {
        const Zone* bestFuel = nullptr;
        float bestFd = 1e30f;
        for (const Zone& z : level.zones) {
            if (!HasType(z, "fuel") && !HasType(z, "refuel")) continue;
            const float d = std::hypot(z.x - gs.position.x, z.z - gs.position.z);
            if (d < bestFd) {
                bestFd = d;
                bestFuel = &z;
            }
        }
        if (bestFuel) {
            const ImVec2 fp = WorldToMap(bestFuel->x - camX, bestFuel->z - camZ, c, s, mpp, mirrorX,
                                         center);
            if (!VisibleInMap(fp, center, half, useCircle, -4.0f)) {
                DrawEdgeChevron(dl, center, fp, half, useCircle, kColFuelYellow);
            } else if (cfg.showMinimapLabels) {
                labels.push_back(MicroLabel{fp, "Fuel " + FormatDistCompact(bestFd, metric),
                                            kColFuelYellow, 105});
            }
        }
    }

    // Waypoints from save (drawn before Tier 3 tracked markers)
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
            DrawShape(dl, p, 5.2f * cfg.markerScale, col, MarkerShape::Flag);
        }
    }

    // Tier 3: Active Multi-Stop Route badges (Pickup -> Dropoff clearly numbered & labeled)
    if (hasRouteGuide) {
        const size_t firstIdx = static_cast<size_t>(logi.route.activeStopIndex);
        for (size_t i = firstIdx; i < logi.route.stops.size(); ++i) {
            const RouteStop& st = logi.route.stops[i];
            const bool isNext = (i == firstIdx);
            const ImU32 col = routeStopColor(st.kind);
            const ImVec2 p =
                WorldToMap(st.x - camX, st.z - camZ, c, s, mpp, mirrorX, center);
            if (!VisibleInMap(p, center, half, useCircle, -4.0f)) {
                if (isNext || i <= firstIdx + 2) {
                    DrawEdgeChevron(dl, center, p, half, useCircle, col);
                }
                continue;
            }
            const float rad = isNext ? 9.8f : 8.0f;
            if (isNext) {
                dl->AddCircleFilled(p, rad + 3.8f, FadeColor(col, 0.30f), 20);
            }
            dl->AddCircleFilled(p, rad, IM_COL32(12, 16, 24, 242), 20);
            dl->AddCircle(p, rad, col, 20, isNext ? 2.3f : 1.7f);
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%d", st.stepNumber);
            const float nsz = isNext ? szSmall : std::max(13.0f, szSmall - 3.0f);
            const ImVec2 ts = fSmall->CalcTextSizeA(nsz, 40.0f, 0.0f, numBuf);
            dl->AddText(fSmall, nsz, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f), col, numBuf);

            if (cfg.showMinimapLabels && (isNext || i == firstIdx + 1 || isFullMap)) {
                const char* verb = st.kind == RouteStopKind::Pickup
                                       ? "PICKUP "
                                       : (st.kind == RouteStopKind::Dropoff
                                              ? "DROP "
                                              : (st.kind == RouteStopKind::Accept ? "ACCEPT "
                                                                                  : "VISIT "));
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
            dl->AddCircleFilled(p, 11.0f, FadeColor(kColAmber, 0.25f), 20);
            dl->AddCircleFilled(p, 8.2f, IM_COL32(16, 20, 28, 235), 20);
            dl->AddCircle(p, 9.0f, kColAmber, 20, 2.0f);
            char numBuf[8];
            std::snprintf(numBuf, sizeof(numBuf), "%d", number++);
            const ImVec2 ts = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, numBuf);
            dl->AddText(fSmall, szSmall, ImVec2(p.x - ts.x * 0.5f, p.y - ts.y * 0.5f),
                        kColAmber, numBuf);
            if (cfg.showMinimapLabels) {
                labels.push_back(MicroLabel{p, Shorten(strings.ZoneName(*z), 16), kColAmber, 100});
            }
        }
    }

    // Non-overlapping micro-labels (max 5 in cruising, up to 8 in full-map tactical)
    if (cfg.showMinimapLabels && !labels.empty()) {
        std::sort(labels.begin(), labels.end(), [](const MicroLabel& a, const MicroLabel& b) {
            return a.priority > b.priority;
        });
        std::vector<Rect2D> placed;
        placed.push_back(Rect2D{playerScreenPos.x - 16.0f, playerScreenPos.y - 16.0f,
                                playerScreenPos.x + 16.0f, playerScreenPos.y + 16.0f});
        const float lblSize = std::max(14.0f, szSmall - 2.0f);
        const int maxLabels = isFullMap ? 8 : (isRegional ? 6 : 5);
        int count = 0;
        for (const MicroLabel& lb : labels) {
            if (count >= maxLabels) break;
            const ImVec2 ts = fSmall->CalcTextSizeA(lblSize, 220.0f, 0.0f, lb.text.c_str());
            const float bw = ts.x + 17.0f;
            const float bh = ts.y + 4.0f;
            ImVec2 candPos(lb.anchor.x - bw * 0.5f, lb.anchor.y - 12.0f - bh);
            const float rimPad = 8.0f;
            const float rLim = std::max(16.0f, half - rimPad);
            if (useCircle) {
                const float dyTop = candPos.y - center.y;
                const float dyBot = candPos.y + bh - center.y;
                const float maxDy = std::max(std::fabs(dyTop), std::fabs(dyBot));
                if (maxDy >= rLim) continue;
                const float maxDx = std::sqrt(rLim * rLim - maxDy * maxDy);
                if (bw > maxDx * 2.0f) continue;
                candPos.x = std::clamp(candPos.x, center.x - maxDx, center.x + maxDx - bw);
            } else {
                candPos.x = std::clamp(candPos.x, pmin.x + rimPad, pmax.x - rimPad - bw);
                if (candPos.y < pmin.y + rimPad + (zoomStep > 0 ? 22.0f : 0.0f)) {
                    candPos.y = lb.anchor.y + 12.0f;
                }
                if (candPos.y < pmin.y + rimPad || candPos.y + bh > pmax.y - rimPad) continue;
            }
            const Rect2D r{candPos.x - 2.0f, candPos.y - 2.0f, candPos.x + bw + 2.0f,
                           candPos.y + bh + 2.0f};
            bool clash = false;
            for (const Rect2D& pr : placed) {
                if (r.Overlaps(pr)) {
                    clash = true;
                    break;
                }
            }
            if (clash) continue;
            placed.push_back(r);
            const ImVec2 bmax(candPos.x + bw, candPos.y + bh);
            dl->AddRectFilled(candPos, bmax, IM_COL32(10, 13, 18, 198), 4.0f);
            dl->AddRect(candPos, bmax, kColBorder, 4.0f, 0, 1.0f);
            dl->AddCircleFilled(ImVec2(candPos.x + 7.5f, candPos.y + bh * 0.5f), 2.8f, lb.accent,
                                10);
            dl->AddText(fSmall, lblSize, ImVec2(candPos.x + 13.0f, candPos.y + 2.0f),
                        kColTextPrimary, lb.text.c_str());
            ++count;
        }
    }

    // Player chevron (drawn at truck's exact map position in Full-Map Tactical mode)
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
        dl->AddCircleFilled(playerScreenPos, 13.5f, FadeColor(kColCyan, 0.24f), 20);
        dl->AddCircle(playerScreenPos, 13.5f, FadeColor(kColCyan, 0.72f), 20, 1.4f);
    }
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

    // Zoom level pill badge (Regional / Full-Map Tactical)
    if (zoomStep > 0) {
        const char* zText = isFullMap ? "FULL MAP · 0" : "REGIONAL · 0";
        const float zSz = std::max(13.0f, szSmall - 3.0f);
        const ImVec2 zPos(pmin.x + 10.0f, pmin.y + 9.0f);
        DrawBadge(dl, fSmall, zSz, zPos, zText, IM_COL32(10, 14, 21, 218), kColCyan,
                  FadeColor(kColCyan, 0.55f));
    }

    // North pill badge
    ImVec2 northDir(mirrorX * s, c);
    const float nlen = std::sqrt(northDir.x * northDir.x + northDir.y * northDir.y);
    if (nlen > 1e-4f) {
        northDir.x /= nlen;
        northDir.y /= nlen;
        const float nSize = std::max(14.0f, szSmall - 2.0f);
        const float nRad = std::max(9.0f, nSize * 0.58f);
        const ImVec2 np = useCircle
                              ? ImVec2(center.x + northDir.x * (half - nRad - 7.0f),
                                       center.y + northDir.y * (half - nRad - 7.0f))
                              : ImVec2(pmax.x - nRad - 9.0f, pmin.y + nRad + 9.0f);
        const ImVec2 ts = fSmall->CalcTextSizeA(nSize, 40.0f, 0.0f, "N");
        dl->AddCircleFilled(np, nRad, IM_COL32(10, 13, 18, 224), 16);
        dl->AddCircle(np, nRad, kColBorderStrong, 16, 1.0f);
        dl->AddText(fSmall, nSize, ImVec2(np.x - ts.x * 0.5f, np.y - ts.y * 0.5f),
                    kColTextPrimary, "N");
    }

    // Scale bar
    {
        float scaleMeters = 50.0f;
        if (effZoomMeters >= 850.0f) scaleMeters = 500.0f;
        else if (effZoomMeters >= 320.0f) scaleMeters = 200.0f;
        else if (effZoomMeters >= 150.0f) scaleMeters = 100.0f;
        const float barPx = scaleMeters / mpp;
        if (barPx >= 24.0f && barPx <= half * 0.75f) {
            std::string sstr = FormatDist(scaleMeters, metric);
            const float bSize = std::max(14.0f, szSmall - 2.0f);
            const float pillH = bSize + 7.5f;
            const ImVec2 ts = fSmall->CalcTextSizeA(bSize, 80.0f, 0.0f, sstr.c_str());
            const float bx = center.x - half + 12.0f;
            const float by = center.y + half - pillH - 8.0f;
            const float pillW = std::max(barPx, ts.x) + 12.0f;
            const bool northAtBottom = useCircle && northDir.y > 0.65f;
            const ImVec2 smin = useCircle
                                    ? ImVec2(center.x - pillW * 0.5f,
                                             northAtBottom ? (center.y + half - pillH - 28.0f)
                                                           : (center.y + half - pillH - 10.0f))
                                    : ImVec2(bx, by);
            const ImVec2 smax(smin.x + pillW, smin.y + pillH);
            dl->AddRectFilled(smin, smax, IM_COL32(10, 13, 18, 178), 4.0f);
            const float lx = smin.x + (pillW - barPx) * 0.5f;
            const float ly = smax.y - 3.0f;
            dl->AddLine(ImVec2(lx, ly), ImVec2(lx + barPx, ly), kColTextPrimary, 1.4f);
            dl->AddLine(ImVec2(lx, ly - 3.0f), ImVec2(lx, ly), kColTextPrimary, 1.2f);
            dl->AddLine(ImVec2(lx + barPx, ly - 3.0f), ImVec2(lx + barPx, ly), kColTextPrimary,
                        1.2f);
            dl->AddText(fSmall, bSize,
                        ImVec2(smin.x + (pillW - ts.x) * 0.5f, smin.y + 1.0f),
                        kColTextSecondary, sstr.c_str());
        }
    }

    dl->PopClipRect();

    // Thin frameless outer ring
    if (useCircle) {
        dl->AddCircle(center, half, kColBorderStrong, 72, 1.5f);
        dl->AddCircle(center, half - 1.5f, IM_COL32(8, 11, 16, 155), 72, 1.0f);
    } else {
        dl->AddRect(pmin, pmax, isFullMap ? FadeColor(kColCyan, 0.58f) : kColBorderStrong, 10.0f,
                    0, 1.5f);
    }

    // Unified Option-D Floating Capsule (Speed · Level + Tilt Icon + Fuel Icon)
    float stackY = onBottom ? pmin.y - 7.0f : pmax.y + 7.0f;
    if (cfg.showMinimapHud || cfg.showInstruments) {
        const float hudH = std::max(29.0f, szSmall + 10.0f);
        const ImVec2 hmin(pmin.x, onBottom ? (stackY - hudH) : stackY);
        const ImVec2 hmax(pmax.x, hmin.y + hudH);
        const float pillRad = hudH * 0.5f;
        dl->AddRectFilled(ImVec2(hmin.x, hmin.y + 2.0f), ImVec2(hmax.x, hmax.y + 2.0f),
                          IM_COL32(0, 0, 0, 75), pillRad);
        dl->AddRectFilled(hmin, hmax, kColBgHud, pillRad);
        dl->AddRect(hmin, hmax, kColBorder, pillRad, 0, 1.0f);

        const float cyMid = hmin.y + hudH * 0.5f;
        const float ty = hmin.y + (hudH - szSmall) * 0.5f;
        float rightCursor = hmax.x - 12.0f;

        if (cfg.showInstruments) {
            // Fuel icon + range/litres
            if (gs.fuelValid && gs.fuelMax > 1.0f) {
                const float frac = std::clamp(gs.fuelCur / gs.fuelMax, 0.0f, 1.0f);
                const bool lowFuel =
                    (gs.fuelRangeKm > 0.0f && logi.nearestFuelDist < 1e29f &&
                     gs.fuelRangeKm * 1000.0f < logi.nearestFuelDist * 1.3f) ||
                    (frac < 0.25f && logi.nearestFuelDist >= 1e29f);
                const ImU32 fuelIconCol =
                    frac < 0.16f ? kColDanger : (lowFuel || frac < 0.30f ? kColAmber : kColFuelYellow);
                const ImU32 fuelTxtCol = frac < 0.16f ? kColDanger : kColTextSecondary;

                char fBuf[32];
                if (metric) {
                    if (gs.fuelRangeKm > 0.0f) std::snprintf(fBuf, sizeof(fBuf), "~%.0fkm", gs.fuelRangeKm);
                    else std::snprintf(fBuf, sizeof(fBuf), "%.0fL", gs.fuelCur);
                } else {
                    if (gs.fuelRangeKm > 0.0f) {
                        std::snprintf(fBuf, sizeof(fBuf), "~%.0fmi", gs.fuelRangeKm * 0.621371f);
                    } else {
                        std::snprintf(fBuf, sizeof(fBuf), "%.0fg", gs.fuelCur * 0.264172f);
                    }
                }
                const ImVec2 fs = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, fBuf);
                rightCursor -= fs.x;
                dl->AddText(fSmall, szSmall, ImVec2(rightCursor, ty), fuelTxtCol, fBuf);
                rightCursor -= 17.0f;
                DrawIconFuel(dl, ImVec2(rightCursor + 5.0f, cyMid), 5.6f, fuelIconCol);
                rightCursor -= 9.0f;
            }

            // Tilt horizon icon + roll/grade
            const float absRoll = std::fabs(gs.rollDeg);
            const bool tiltDanger = absRoll >= 25.0f || std::fabs(gs.rollRateDegPerSec) > 35.0f;
            const bool tiltWarn = !tiltDanger && absRoll >= 16.0f;
            const ImU32 ringCol = tiltDanger ? kColDanger : (tiltWarn ? kColAmber : kColCyan);
            const ImU32 barCol = tiltDanger ? kColDanger : (tiltWarn ? kColAmber : kColEmerald);
            const ImU32 tiltTxtCol = tiltDanger ? kColDanger : kColTextSecondary;

            char tBuf[32];
            std::snprintf(tBuf, sizeof(tBuf), "%+.0f°/%+.0f%%", gs.rollDeg, gs.gradePct);
            const ImVec2 ts = fSmall->CalcTextSizeA(szSmall, 120.0f, 0.0f, tBuf);
            rightCursor -= ts.x;
            dl->AddText(fSmall, szSmall, ImVec2(rightCursor, ty), tiltTxtCol, tBuf);
            rightCursor -= 16.0f;
            DrawIconTilt(dl, ImVec2(rightCursor + 6.5f, cyMid), 6.2f, ringCol, barCol, gs.rollDeg,
                         gs.pitchDeg);
            rightCursor -= 8.0f;
        } else if (logi.tracked.hasTargetZone) {
            const std::string dStr = FormatDist(logi.tracked.targetDist, metric);
            const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, dStr.c_str());
            rightCursor -= ds.x;
            dl->AddText(fSmall, szSmall, ImVec2(rightCursor, ty), kColTextSecondary, dStr.c_str());
            rightCursor -= 15.0f;
            DrawIconTarget(dl, ImVec2(rightCursor + 6.0f, cyMid), 5.8f, kColAmber);
            rightCursor -= 8.0f;
        }

        // Left: Speed · Map Name
        const std::string spdStr = FormatSpeed(gs.speedKmh, metric);
        const ImVec2 spSz = fSmall->CalcTextSizeA(szSmall, 120.0f, 0.0f, spdStr.c_str());
        float lx = hmin.x + 13.0f;
        dl->AddText(fSmall, szSmall, ImVec2(lx, ty), kColTextPrimary, spdStr.c_str());
        lx += spSz.x;

        const float remW = rightCursor - lx - 6.0f;
        if (remW > 34.0f) {
            const char* dot = " · ";
            const float dotW = fSmall->CalcTextSizeA(szSmall, 40.0f, 0.0f, dot).x;
            dl->AddText(fSmall, szSmall, ImVec2(lx, ty), kColTextMuted, dot);
            lx += dotW;
            const std::string mapFit = FitText(fSmall, szSmall, strings.LevelName(level.id), remW - dotW);
            dl->AddText(fSmall, szSmall, ImVec2(lx, ty), kColTextSecondary, mapFit.c_str());
        }

        stackY = onBottom ? (hmin.y - 5.0f) : (hmax.y + 5.0f);
    }

    if (cfg.showPositionCoords && cfg.showMinimapHud) {
        char coordBuf[48];
        std::snprintf(coordBuf, sizeof(coordBuf), "X %.0f   Z %.0f", gs.position.x,
                      gs.position.z);
        const float csz = std::max(13.5f, szSmall - 3.0f);
        const ImVec2 cs = fSmall->CalcTextSizeA(csz, 200.0f, 0.0f, coordBuf);
        const float cy = onBottom ? (stackY - csz - 2.0f) : stackY;
        DrawShadowText(dl, fSmall, csz, ImVec2(center.x - cs.x * 0.5f, cy), kColTextMuted,
                       coordBuf);
    }
}

ImU32 StatusBadgeColor(QuestStatus st, bool sharesCargo, bool onRoute) {
    if (st == QuestStatus::Tracked) return kColAmber;
    if (sharesCargo) return kColEmerald;
    if (onRoute) return kColCyan;
    if (st == QuestStatus::Active) return kColAmber;
    if (st == QuestStatus::Contract) return kColSlateBlue;
    return kColTextMuted;
}

const char* StatusBadgeLabel(QuestStatus st, bool sharesCargo, bool onRoute) {
    if (st == QuestStatus::Tracked) return "TRACKED";
    if (sharesCargo) return "MATCH";
    if (onRoute) return "ON ROUTE";
    if (st == QuestStatus::Active) return "ACTIVE";
    if (st == QuestStatus::Contract) return "CONTRACT";
    if (st == QuestStatus::Discovered) return "TASK";
    return "ACCEPT";
}

ImU32 InfraColor(const std::string& infra) {
    if (infra == "BRIDGE" || infra == "ROADBLOCK") return kColWarn;
    if (infra.rfind("UNLOCKS", 0) == 0) return kColViolet;
    return kColTextSecondary;
}

float DrawTelemetryStrip(ImDrawList* dl, float x, float y, float width, const GameState& gs,
                         const SaveState& save, const LevelInfo* level, const StringTable& strings,
                         const MapLogistics& logi, const UiFonts& fonts) {
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const bool metric = save.metricSystem;

    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;

    char right[64]{};
    ImU32 rightCol = kColTextMuted;
    if (!gs.valid) {
        std::snprintf(right, sizeof(right), "%s",
                      gs.error.empty() ? "Waiting..." : gs.error.c_str());
        rightCol = kColWarn;
    } else if (level && level->loaded) {
        if (logi.nearestFuelDist < 1e29f && logi.nearestGarageDist < 1e29f) {
            std::snprintf(right, sizeof(right), "Fuel %s · Gar %s",
                          FormatDistCompact(logi.nearestFuelDist, metric).c_str(),
                          FormatDistCompact(logi.nearestGarageDist, metric).c_str());
        } else if (logi.nearestFuelDist < 1e29f) {
            std::snprintf(right, sizeof(right), "Fuel %s",
                          FormatDistCompact(logi.nearestFuelDist, metric).c_str());
        } else if (logi.nearestGarageDist < 1e29f) {
            std::snprintf(right, sizeof(right), "Gar %s",
                          FormatDistCompact(logi.nearestGarageDist, metric).c_str());
        }
    }

    const std::string rightFit =
        right[0] ? FitText(fSmall, szSmall, right, width * 0.48f) : std::string{};
    const float rightW =
        rightFit.empty() ? 0.0f : fSmall->CalcTextSizeA(szSmall, 220.0f, 0.0f, rightFit.c_str()).x;
    if (!rightFit.empty()) {
        DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - rightW, y), rightCol, rightFit.c_str());
    }

    const std::string levelName =
        gs.levelId.empty() ? std::string("No Level") : strings.LevelName(gs.levelId);
    const std::string fullLeft = levelName + " · " + FormatSpeed(gs.speedKmh, metric);
    const float availLeft = (rx - lx) - (rightW > 0.0f ? rightW + 10.0f : 0.0f);
    DrawShadowText(dl, fSmall, szSmall, ImVec2(lx, y), kColTextSecondary,
                   FitText(fSmall, szSmall, fullLeft, availLeft).c_str());

    const float nextY = y + szSmall + 5.0f;
    DrawStealthDivider(dl, lx, rx, nextY);
    return nextY + 7.0f;
}

float DrawHeroNextStepBar(ImDrawList* dl, float x, float y, float width, const SaveState& save,
                            const MapLogistics& logi, const UiFonts& fonts) {
    if (!logi.route.active || logi.route.activeStopIndex < 0 ||
        logi.route.activeStopIndex >= static_cast<int>(logi.route.stops.size())) {
        return y;
    }
    const RouteStop& st = logi.route.stops[static_cast<size_t>(logi.route.activeStopIndex)];
    const bool metric = save.metricSystem;
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float bsz = std::max(13.0f, szSmall - 3.0f);

    ImU32 scol = kColAmber;
    if (st.kind == RouteStopKind::Pickup) scol = kColEmerald;
    else if (st.kind == RouteStopKind::Accept) scol = kColCyan;
    else if (st.kind == RouteStopKind::Visit) scol = kColSlateBlue;

    // Build concise primary cargo count ("2/2 Metal Beams") for glanceable speed reading.
    std::string cargoSub;
    if (!st.items.empty()) {
        const RouteStopItem& it = st.items[0];
        if (!it.cargoId.empty() && logi.tracked.hasTracked) {
            for (const TrackedCargoRow& r : logi.tracked.cargoRows) {
                if (r.cargoId == it.cargoId && r.aim > 0) {
                    const int have = std::min(r.aim, r.cur + r.onTruckPacked + r.onTruckLoose);
                    cargoSub = std::to_string(have) + "/" + std::to_string(r.aim) + " " +
                               r.cargoName;
                    break;
                }
            }
        }
        if (cargoSub.empty()) cargoSub = st.detail;
    }

    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;
    const float pillH = cargoSub.empty() ? (szReg + 10.0f) : (szReg + szSmall + 12.0f);
    const ImVec2 pmin(lx, y);
    const ImVec2 pmax(rx, y + pillH);
    dl->AddRectFilled(pmin, pmax, IM_COL32(12, 18, 28, 210), 6.0f);
    dl->AddRect(pmin, pmax, FadeColor(scol, 0.72f), 6.0f, 0, 1.2f);
    dl->AddRectFilled(ImVec2(lx, y + 3.0f), ImVec2(lx + 3.0f, pmax.y - 3.0f), scol, 1.5f);

    const float ix = lx + 15.0f;
    const float ty = y + 4.0f;
    DrawBearingArrow(dl, ImVec2(ix, ty + szReg * 0.5f), 5.6f, st.relAngleFromPlayer, scol);

    const std::string dStr = FormatDistCompact(st.distFromPlayer, metric);
    const ImVec2 ds = fReg->CalcTextSizeA(szReg, 110.0f, 0.0f, dStr.c_str());
    float rightEdge = rx - 8.0f - ds.x;
    dl->AddText(fReg, szReg, ImVec2(rightEdge, ty), kColTextPrimary, dStr.c_str());

    if (logi.route.locked) {
        const float lw = fSmall->CalcTextSizeA(bsz, 80.0f, 0.0f, "LOCKED").x + 11.0f;
        rightEdge -= lw + 6.0f;
        DrawBadge(dl, fSmall, bsz, ImVec2(rightEdge, ty + 2.0f), "LOCKED",
                  FadeColor(kColWarn, 0.22f), kColWarn, FadeColor(kColWarn, 0.70f));
    }

    const float headX = ix + 12.0f;
    DrawShadowText(dl, fReg, szReg, ImVec2(headX, ty), scol,
                   FitText(fReg, szReg, st.headline, std::max(40.0f, rightEdge - headX - 6.0f))
                       .c_str());
    if (!cargoSub.empty()) {
        DrawShadowText(dl, fSmall, szSmall, ImVec2(headX, ty + szReg + 1.0f), kColTextPrimary,
                       FitText(fSmall, szSmall, cargoSub, rx - 8.0f - headX).c_str());
    }
    return y + pillH + 6.0f;
}

float DrawOffRouteBanner(ImDrawList* dl, float x, float y, float width, const GameState& gs,
                         const SaveState& save, const Config& cfg, const MapLogistics& logi,
                         const UiFonts& fonts) {
    if (!logi.route.isOffRoute) return y;
    ImFont* fSmall = fonts.small ? fonts.small : ImGui::GetFont();
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;
    const float bh = szSmall + 8.0f;
    const ImVec2 pmin(lx, y);
    const ImVec2 pmax(rx, y + bh);
    dl->AddRectFilled(pmin, pmax, FadeColor(kColWarn, 0.18f), 5.0f);
    dl->AddRect(pmin, pmax, FadeColor(kColWarn, 0.75f), 5.0f, 0, 1.1f);
    const float backAng = RelativeBearingRad(gs, cfg, logi.route.backToRouteX - gs.position.x,
                                             logi.route.backToRouteZ - gs.position.z);
    DrawBearingArrow(dl, ImVec2(lx + 12.0f, y + bh * 0.5f), 5.2f, backAng, kColWarn);
    const std::string msg =
        "OFF ROUTE · " + FormatDistCompact(logi.route.offRouteMeters, save.metricSystem) +
        " back to road";
    DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 24.0f, y + 4.0f), kColWarn,
                   FitText(fSmall, szSmall, msg, rx - 8.0f - (lx + 24.0f)).c_str());
    return y + bh + 6.0f;
}

float DrawTrackedJobCard(ImDrawList* dl, float x, float y, float width, const SaveState& save,
                         const MapLogistics& logi, const UiFonts& fonts) {
    if (!logi.tracked.hasTracked) return y;
    const TrackedJobSummary& tj = logi.tracked;
    const bool metric = save.metricSystem;

    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szBold = fBold->FontSize > 0 ? fBold->FontSize : 26.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;

    float cy = y;
    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;

    if (tj.lockedContractMismatch && !tj.lockedContractTitle.empty()) {
        const std::string mmsg = "LOCKED ON: " + tj.lockedContractTitle + " (Alt+L unlock)";
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx, cy), kColWarn,
                       FitText(fSmall, szSmall, mmsg, rx - lx).c_str());
        cy += szSmall + 4.0f;
    }

    // Eyebrow: Colored Target Icon + Neutral "TRACKED MISSION" + Neutral Pills + Stage
    char stBuf[64]{};
    ImVec2 ss(0.0f, 0.0f);
    if (tj.stageCount > 0) {
        if (tj.blockersTotal > 0) {
            std::snprintf(stBuf, sizeof(stBuf), "STG %d/%d · REQ %d/%d", tj.stageIndex + 1,
                          tj.stageCount, tj.blockersDone, tj.blockersTotal);
        } else {
            std::snprintf(stBuf, sizeof(stBuf), "STG %d/%d", tj.stageIndex + 1, tj.stageCount);
        }
        ss = fSmall->CalcTextSizeA(szSmall, 180.0f, 0.0f, stBuf);
        DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - ss.x, cy + 1.0f), kColTextMuted, stBuf);
    }

    DrawIconTarget(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f + 1.0f), 6.2f,
                   tj.onCurrentMap ? kColAmber : kColWarn);
    const float ebX = lx + 18.0f;
    const float eyebrowMaxX = rx - (tj.stageCount > 0 ? ss.x + 6.0f : 0.0f);
    const float bsz = std::max(13.5f, szSmall - 2.5f);
    const char* kindLbl =
        tj.kind == "contract" ? "CONTRACT" : (tj.kind == "contest" ? "CONTEST" : "TASK");
    const ImVec2 kindTextSz = fSmall->CalcTextSizeA(bsz, 200.0f, 0.0f, kindLbl);
    const float kindBadgeW = kindTextSz.x + 11.0f;
    const ImVec2 ewFull = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, "TRACKED MISSION");
    const char* eyebrowLbl =
        (ebX + ewFull.x + 6.0f + kindBadgeW <= eyebrowMaxX) ? "TRACKED MISSION" : "TRACKED";
    const ImVec2 ewSz = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, eyebrowLbl);
    DrawShadowText(dl, fSmall, szSmall, ImVec2(ebX, cy + 1.0f), kColTextMuted, eyebrowLbl);

    float badgeX = ebX + ewSz.x + 6.0f;
    if (badgeX + kindBadgeW <= eyebrowMaxX) {
        const ImVec2 bSz = DrawBadge(dl, fSmall, bsz, ImVec2(badgeX, cy + 0.5f), kindLbl,
                                     kColBgPill, kColTextSecondary, kColBorder);
        badgeX += bSz.x + 4.0f;
    }

    const std::string slotsBadge = FormatSlotsTag(tj.totalRemainingSlots, tj.hasLogs, true);
    if (!slotsBadge.empty()) {
        const ImVec2 slotTextSz = fSmall->CalcTextSizeA(bsz, 200.0f, 0.0f, slotsBadge.c_str());
        if (badgeX + slotTextSz.x + 11.0f <= eyebrowMaxX) {
            DrawBadge(dl, fSmall, bsz, ImVec2(badgeX, cy + 0.5f), slotsBadge.c_str(), kColBgPill,
                      kColTextSecondary, kColBorder);
        }
    }
    cy += szSmall + 4.0f;

    // Mission Title
    DrawShadowText(dl, fBold, szBold, ImVec2(lx, cy), kColTextPrimary,
                   FitText(fBold, szBold, tj.title, rx - lx).c_str());
    cy += szBold + 4.0f;

    // Destination or Off-Map switch notice
    if (!tj.onCurrentMap && !tj.mapName.empty()) {
        DrawIconPortal(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 6.0f, kColWarn);
        const std::string msg =
            FitText(fSmall, szSmall, "Switch map -> " + tj.mapName, rx - (lx + 18.0f));
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn, msg.c_str());
        cy += szSmall + 6.0f;
    } else if (tj.hasTargetZone) {
        DrawBearingArrow(dl, ImVec2(lx + 6.5f, cy + szReg * 0.5f), 6.0f, tj.targetRelAngle,
                         kColAmber);
        const std::string dStr = FormatDist(tj.targetDist, metric);
        const ImVec2 ds = fReg->CalcTextSizeA(szReg, 120.0f, 0.0f, dStr.c_str());
        DrawShadowText(dl, fReg, szReg, ImVec2(rx - ds.x, cy), kColTextPrimary, dStr.c_str());
        DrawShadowText(
            dl, fReg, szReg, ImVec2(lx + 18.0f, cy), kColTextSecondary,
            FitText(fReg, szReg, tj.targetZoneName, rx - ds.x - (lx + 18.0f) - 6.0f).c_str());
        cy += szReg + 5.0f;
    }

    if (tj.readyNow) {
        const std::string dest = tj.readyZoneName.empty() ? tj.targetZoneName : tj.readyZoneName;
        std::string line = "READY TO DELIVER";
        if (!dest.empty()) line += " -> " + dest;
        if (tj.readyDist > 0.0f) line += " · " + FormatDist(tj.readyDist, metric);
        DrawIconCheck(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 6.2f, kColEmerald);
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColEmerald,
                       FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 5.0f;
    } else if (logi.otherReadyJobs > 0) {
        const std::string line = std::to_string(logi.otherReadyJobs) +
                                 (logi.otherReadyJobs == 1 ? " other job ready" : " other jobs ready");
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextSecondary,
                       line.c_str());
        cy += szSmall + 4.0f;
    }

    if (!tj.cargoRows.empty() || !tj.fallbackSummary.empty()) {
        DrawStealthDivider(dl, lx, rx, cy);
        cy += 7.0f;
    }

    // Collapse completed rows into one compact check line; expand only active requirements.
    int doneCount = 0;
    std::string doneSummary;
    for (const TrackedCargoRow& row : tj.cargoRows) {
        const bool isDone = row.completed || (row.cur >= row.aim && row.aim > 0);
        if (!isDone) continue;
        ++doneCount;
        if (doneSummary.size() < 48) {
            if (!doneSummary.empty()) doneSummary += ", ";
            doneSummary += Shorten(row.cargoName, 14) + " " + std::to_string(row.cur) + "/" +
                           std::to_string(row.aim);
        }
    }
    if (doneCount > 0) {
        DrawIconCheck(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 5.6f, kColEmerald);
        const std::string line = std::to_string(doneCount) + " done: " + doneSummary;
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 5.0f;
    }

    for (const TrackedCargoRow& row : tj.cargoRows) {
        const bool done = row.completed || (row.cur >= row.aim && row.aim > 0);
        if (done) continue;

        if (row.kind != TrackedRowKind::Cargo) {
            const bool isTrailer = (row.kind == TrackedRowKind::Trailer);
            const bool isRepair = (row.kind == TrackedRowKind::Repair);
            const bool hitched = isTrailer && row.onTruckPacked > 0;
            const char* statusTag = isTrailer ? (hitched ? "HITCHED" : "TOW") : "0/1";
            const ImU32 statusCol = hitched ? kColEmerald : kColAmber;
            const ImVec2 cs = fReg->CalcTextSizeA(szReg, 140.0f, 0.0f, statusTag);
            DrawShadowText(dl, fReg, szReg, ImVec2(rx - cs.x, cy), statusCol, statusTag);

            if (isTrailer || isRepair) {
                DrawIconTruck(dl, ImVec2(lx + 6.5f, cy + szReg * 0.5f), 6.2f, statusCol);
            } else {
                DrawIconTarget(dl, ImVec2(lx + 6.5f, cy + szReg * 0.5f), 6.0f, kColSlateBlue);
            }
            std::string label = row.cargoName;
            if (!row.dropoffZoneName.empty() && label.find(" -> ") == std::string::npos) {
                label += " -> " + row.dropoffZoneName;
            }
            DrawShadowText(dl, fReg, szReg, ImVec2(lx + 18.0f, cy), kColTextPrimary,
                           FitText(fReg, szReg, label, rx - cs.x - (lx + 18.0f) - 8.0f).c_str());
            cy += szReg + 2.0f;
            if (isTrailer && !hitched) {
                if (row.hasLocalSource) {
                    const std::string sLine =
                        row.sourceZoneName + " · " + FormatDistCompact(row.sourceDist, metric);
                    DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextSecondary,
                                   FitText(fSmall, szSmall, sLine, rx - (lx + 18.0f)).c_str());
                    cy += szSmall + 4.0f;
                } else if (!row.remoteMapName.empty()) {
                    const std::string gLine =
                        row.hasGateway
                            ? ("Via " + row.gatewayZoneName + " · " +
                               FormatDistCompact(row.gatewayDist, metric) + " -> " +
                               row.remoteMapName)
                            : ("On " + row.remoteMapName);
                    DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                                   FitText(fSmall, szSmall, gLine, rx - (lx + 18.0f)).c_str());
                    cy += szSmall + 4.0f;
                }
            }
            continue;
        }

        char cntBuf[40];
        const int onTruck = row.onTruckPacked + row.onTruckLoose;
        if (onTruck > 0) {
            std::snprintf(cntBuf, sizeof(cntBuf), "%d/%d  +%d", row.cur, row.aim, onTruck);
        } else if (tj.cargoUnknown) {
            std::snprintf(cntBuf, sizeof(cntBuf), "%d/%d  +?", row.cur, row.aim);
        } else {
            std::snprintf(cntBuf, sizeof(cntBuf), "%d/%d", row.cur, row.aim);
        }
        const ImVec2 cs = fReg->CalcTextSizeA(szReg, 160.0f, 0.0f, cntBuf);
        DrawShadowText(dl, fReg, szReg, ImVec2(rx - cs.x, cy),
                       onTruck > 0 ? kColSlateBlue : kColTextSecondary, cntBuf);

        const ImU32 iconCol = row.hasLocalSource ? kColEmerald : kColWarn;
        DrawIconCube(dl, ImVec2(lx + 6.5f, cy + szReg * 0.5f), 6.2f, iconCol);

        const std::string slotSuffix = FormatUnitSlotTag(row.slots);
        const float nameMaxW = rx - cs.x - (lx + 18.0f) - 8.0f;
        const float slotW = fSmall->CalcTextSizeA(szSmall, 80.0f, 0.0f, slotSuffix.c_str()).x;
        std::string displayName = row.cargoName;
        if (!row.dropoffZoneName.empty() && displayName.find(" -> ") == std::string::npos) {
            displayName += " -> " + row.dropoffZoneName;
        }
        const std::string fittedCargo = FitText(fReg, szReg, displayName, nameMaxW - slotW - 5.0f);
        DrawShadowText(dl, fReg, szReg, ImVec2(lx + 18.0f, cy), kColTextPrimary,
                       fittedCargo.c_str());
        const float cargoW = fReg->CalcTextSizeA(szReg, 300.0f, 0.0f, fittedCargo.c_str()).x;
        DrawShadowText(dl, fSmall, szSmall,
                       ImVec2(lx + 18.0f + cargoW + 5.0f, cy + (szReg - szSmall) * 0.6f),
                       kColTextMuted, slotSuffix.c_str());
        cy += szReg + 3.0f;

        // Three-stage bar: delivered (green), on/near truck (blue), still needed (empty).
        const float barW = rx - lx;
        const float deliveredFrac =
            row.aim > 0 ? std::clamp(static_cast<float>(row.cur) / row.aim, 0.0f, 1.0f) : 0.0f;
        const int haveUnits = row.onTruckPacked + row.onTruckLoose;
        const int haveShown = std::min(haveUnits, std::max(0, row.aim - row.cur));
        const float haveFrac =
            row.aim > 0 ? std::clamp(static_cast<float>(haveShown) / row.aim, 0.0f, 1.0f) : 0.0f;
        dl->AddRectFilled(ImVec2(lx, cy), ImVec2(rx, cy + 3.0f), IM_COL32(255, 255, 255, 44),
                          1.5f);
        if (deliveredFrac > 0.0f) {
            dl->AddRectFilled(ImVec2(lx, cy), ImVec2(lx + barW * deliveredFrac, cy + 3.0f),
                              kColEmerald, 1.5f);
        }
        if (haveFrac > 0.0f) {
            const float x0 = lx + barW * deliveredFrac;
            const float x1 = lx + barW * std::min(1.0f, deliveredFrac + haveFrac);
            dl->AddRectFilled(ImVec2(x0, cy), ImVec2(x1, cy + 3.0f), kColSlateBlue, 1.5f);
        }
        cy += 6.0f;

        // Source & cross-job / future-demand pill
        float rightBadgeReserve = 0.0f;
        if (row.otherJobsCount > 0 || row.futureStageNeeded > 0) {
            char othBuf[48];
            if (row.otherJobsCount > 0 && row.futureStageNeeded > 0) {
                std::snprintf(othBuf, sizeof(othBuf), "+%d NOW · +%d LATER",
                              row.otherJobsTotalNeeded, row.futureStageNeeded);
            } else if (row.otherJobsCount > 0) {
                std::snprintf(othBuf, sizeof(othBuf), "+%d JOB%s (%d)", row.otherJobsCount,
                              row.otherJobsCount == 1 ? "" : "S", row.otherJobsTotalNeeded);
            } else {
                std::snprintf(othBuf, sizeof(othBuf), "+%d LATER", row.futureStageNeeded);
            }
            const ImVec2 ts = fSmall->CalcTextSizeA(bsz, 175.0f, 0.0f, othBuf);
            const ImVec2 obSz = DrawBadge(dl, fSmall, bsz, ImVec2(rx - ts.x - 11.0f, cy - 0.5f),
                                          othBuf, kColBgPill,
                                          row.futureStageNeeded > 0 ? kColCyan : kColTextSecondary,
                                          kColBorder);
            rightBadgeReserve = obSz.x + 6.0f;
        }

        if (row.hasLocalSource) {
            dl->AddCircleFilled(ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 2.8f, kColEmerald, 10);
            std::string srcStr = (row.sourceIsCraft ? "Craft: " : "") + row.sourceZoneName +
                                 " · " + FormatDistCompact(row.sourceDist, metric);
            if (row.sourceStock > 0) {
                srcStr += " [" + std::to_string(row.sourceStock) + " left]";
            } else if (row.sourceIsCraft && !row.craftRecipeHint.empty()) {
                srcStr += " (" + row.craftRecipeHint + ")";
            }
            const float srcMaxW = rx - rightBadgeReserve - (lx + 16.0f) - 2.0f;
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 16.0f, cy), kColTextSecondary,
                           FitText(fSmall, szSmall, srcStr, srcMaxW).c_str());
            cy += szSmall + 6.0f;
        } else {
            if (!row.unlockQuestTitle.empty()) {
                dl->AddCircleFilled(ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 2.8f, kColCyan, 10);
                const float ulMaxW = rx - rightBadgeReserve - (lx + 16.0f) - 2.0f;
                const std::string ul =
                    FitText(fSmall, szSmall, "Unlock via: " + row.unlockQuestTitle, ulMaxW);
                DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 16.0f, cy), kColTextSecondary,
                               ul.c_str());
                cy += szSmall + (row.remoteMapName.empty() ? 6.0f : 3.0f);
                rightBadgeReserve = 0.0f;
            }
            if (!row.remoteMapName.empty()) {
                DrawIconPortal(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 5.6f, kColSlateBlue);
                std::string gw = row.hasGateway
                                     ? ("Via " + row.gatewayZoneName + " · " +
                                        FormatDistCompact(row.gatewayDist, metric) + " -> " +
                                        row.remoteMapName)
                                     : ("Bring from " + row.remoteMapName);
                DrawShadowText(
                    dl, fSmall, szSmall, ImVec2(lx + 16.0f, cy), kColTextSecondary,
                    FitText(fSmall, szSmall, gw, rx - rightBadgeReserve - (lx + 16.0f) - 2.0f)
                        .c_str());
                cy += szSmall + 6.0f;
            } else if (row.unlockQuestTitle.empty()) {
                dl->AddCircleFilled(ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 2.8f, kColWarn, 10);
                DrawShadowText(
                    dl, fSmall, szSmall, ImVec2(lx + 16.0f, cy), kColTextSecondary,
                    FitText(fSmall, szSmall, "No local pickup (off-map)",
                            rx - rightBadgeReserve - (lx + 16.0f) - 2.0f)
                        .c_str());
                cy += szSmall + 6.0f;
            }
        }
    }

    if (tj.capacityKnown || tj.trailerAttached || tj.cargoUnknown) {
        std::string cap;
        if (tj.capacityKnown) {
            if (tj.trailerAttached && tj.trailerCapacitySlots > 0) {
                cap = "Bed " + std::to_string(tj.truckCapacitySlots) + "s + Trl " +
                      std::to_string(tj.trailerCapacitySlots) + "s = " +
                      std::to_string(tj.capacitySlots) + "s · " +
                      std::to_string(tj.occupiedSlots) + " used";
            } else if (tj.trailerAttached) {
                cap = "Rig " + std::to_string(tj.capacitySlots) + "s (w/ trailer) · " +
                      std::to_string(tj.occupiedSlots) + " used";
            } else {
                cap = "Bed " + std::to_string(tj.capacitySlots) + "s · " +
                      std::to_string(tj.occupiedSlots) + " used";
            }
            if (tj.overpackSlots > 0) {
                cap += " · OVERPACK +" + std::to_string(tj.overpackSlots) + "s";
            } else if (tj.runCount > 1) {
                cap += " · Run 1/" + std::to_string(tj.runCount);
            } else if (tj.totalRemainingSlots > 0) {
                cap += " · Fits";
            }
        } else if (tj.trailerAttached) {
            cap = "TRAILER ATTACHED · CAPACITY PENDING";
        }
        if (tj.cargoUnknown) {
            if (!cap.empty()) cap += " · ";
            cap += "CARGO ?";
        }
        if (!cap.empty()) {
            const ImU32 capCol =
                (tj.overpackSlots > 0 || tj.cargoUnknown) ? kColWarn : kColTextMuted;
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx, cy), capCol,
                           FitText(fSmall, szSmall, cap, rx - lx).c_str());
            cy += szSmall + 4.0f;
        }
    }
    if (!logi.route.capacityNotice.empty()) {
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx, cy),
                       logi.route.capacityShrankWhileLocked ? kColWarn : kColCyan,
                       FitText(fSmall, szSmall, logi.route.capacityNotice, rx - lx).c_str());
        cy += szSmall + 4.0f;
    }

    if (tj.cargoRows.empty() && !tj.fallbackSummary.empty()) {
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx, cy), kColTextSecondary,
                       FitText(fSmall, szSmall, tj.fallbackSummary, rx - lx).c_str());
        cy += szSmall + 5.0f;
    }

    return cy + 4.0f;
}

float DrawRoutePlanCard(ImDrawList* dl, float x, float y, float width, const SaveState& save,
                        const MapLogistics& logi, const UiFonts& fonts, bool tier2Open) {
    const RoutePlan& rp = logi.route;
    // Show whenever user bundled stops OR tracked mission has a multi-step pickup -> dropoff route
    if (!rp.active || (!rp.locked && !rp.hasBundled && rp.stops.size() < 2)) return y;

    const bool metric = save.metricSystem;
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float bsz = std::max(13.0f, szSmall - 3.0f);

    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;
    float cy = y;

    if (cy > 36.0f) {
        DrawStealthDivider(dl, lx, rx, cy);
        cy += 8.0f;
    }

    int completedCount = 0;
    int pendingCount = 0;
    float remainingMeters = 0.0f;
    bool firstRem = true;
    for (const RouteStop& st : rp.stops) {
        if (st.completed) {
            ++completedCount;
            continue;
        }
        ++pendingCount;
        if (firstRem) {
            remainingMeters += st.distFromPlayer;
            firstRem = false;
        } else {
            remainingMeters += st.distFromPrev;
        }
    }
    const float hdrMeters = (remainingMeters > 0.5f) ? remainingMeters : rp.totalMeters;
    char metaBuf[48];
    if (rp.hasBundled && rp.slotBudget > 0) {
        std::snprintf(metaBuf, sizeof(metaBuf), "%s · %d/%ds",
                      FormatDistCompact(hdrMeters, metric).c_str(), rp.peakSlots, rp.slotBudget);
    } else if (rp.hasBundled) {
        std::snprintf(metaBuf, sizeof(metaBuf), "%s · %ds",
                      FormatDistCompact(hdrMeters, metric).c_str(), rp.peakSlots);
    } else {
        std::snprintf(metaBuf, sizeof(metaBuf), "%s",
                      FormatDistCompact(hdrMeters, metric).c_str());
    }
    const ImVec2 ms = fSmall->CalcTextSizeA(szSmall, 160.0f, 0.0f, metaBuf);
    DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - ms.x, cy + 1.0f),
                   (rp.hasBundled && rp.slotBudget > 0 && rp.peakSlots > rp.slotBudget)
                       ? kColWarn
                       : kColTextSecondary,
                   metaBuf);

    DrawIconRoute(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f + 1.0f), 6.2f,
                  rp.hasBundled ? kColEmerald : kColCyan);
    const char* titleLbl = rp.locked ? "ROUTE PLAN · LOCKED"
                            : rp.autoBundled ? "ROUTE PLAN · AUTO"
                                            : (rp.hasBundled ? "ROUTE PLAN" : "NEXT STEPS");
    const ImVec2 tlSz = fSmall->CalcTextSizeA(szSmall, 180.0f, 0.0f, titleLbl);
    DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy + 1.0f),
                   rp.locked ? kColWarn : (rp.hasBundled ? kColEmerald : kColCyan), titleLbl);

    float bx = lx + 18.0f + tlSz.x + 6.0f;
    if (rp.hasBundled && rp.savedMeters >= 50.0f) {
        const std::string savStr = "SAVED " + FormatDistCompact(rp.savedMeters, metric);
        const float sw = fSmall->CalcTextSizeA(bsz, 120.0f, 0.0f, savStr.c_str()).x + 11.0f;
        if (bx + sw <= rx - ms.x - 6.0f) {
            DrawBadge(dl, fSmall, bsz, ImVec2(bx, cy + 0.5f), savStr.c_str(),
                      FadeColor(kColEmerald, 0.24f), kColEmerald, FadeColor(kColEmerald, 0.65f));
            bx += sw + 4.0f;
        }
    } else {
        char stpBuf[24];
        std::snprintf(stpBuf, sizeof(stpBuf), "%d STOP%s", pendingCount,
                      pendingCount == 1 ? "" : "S");
        const float bw = fSmall->CalcTextSizeA(bsz, 90.0f, 0.0f, stpBuf).x + 11.0f;
        if (bx + bw <= rx - ms.x - 6.0f) {
            DrawBadge(dl, fSmall, bsz, ImVec2(bx, cy + 0.5f), stpBuf, kColBgPill, kColTextSecondary,
                      kColBorder);
        }
    }
    cy += szSmall + 5.0f;

    if (rp.lowFuelForRoute) {
        DrawIconFuel(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 5.2f, kColWarn);
        std::string fmsg = "Low fuel for full route";
        if (logi.nearestFuelDist < 1e29f) {
            fmsg += " · Fuel " + FormatDistCompact(logi.nearestFuelDist, metric);
        }
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                       FitText(fSmall, szSmall, fmsg, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 4.0f;
    }

    auto stopColor = [](RouteStopKind kind) -> ImU32 {
        switch (kind) {
            case RouteStopKind::Pickup: return kColEmerald;
            case RouteStopKind::Dropoff: return kColAmber;
            case RouteStopKind::Accept: return kColCyan;
            case RouteStopKind::Visit: return kColSlateBlue;
        }
        return kColAmber;
    };

    if (completedCount > 0) {
        DrawIconCheck(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 5.4f, kColEmerald);
        const std::string line =
            std::to_string(completedCount) +
            (completedCount == 1 ? " stop completed (Alt+R undo)" : " stops completed (Alt+R undo)");
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 4.0f;
    }

    const size_t maxShown = (tier2Open && !rp.locked) ? 5 : 2;
    size_t shown = 0;
    for (size_t i = 0; i < rp.stops.size() && shown < maxShown; ++i) {
        const RouteStop& st = rp.stops[i];
        if (st.completed) continue;
        const bool isActive = (static_cast<int>(i) == rp.activeStopIndex);
        const ImU32 scol = stopColor(st.kind);

        if (shown > 0) {
            DrawStealthDivider(dl, lx + 18.0f, rx, cy);
            cy += 4.0f;
        }

        const ImVec2 icPos(lx + 6.5f, cy + szReg * 0.5f);
        if (isActive) {
            DrawBearingArrow(dl, icPos, 5.8f, st.relAngleFromPlayer, scol);
        } else {
            dl->AddCircleFilled(icPos, 3.2f, scol, 10);
        }

        const std::string dStr = FormatDistCompact(st.distFromPlayer, metric);
        const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 90.0f, 0.0f, dStr.c_str());
        DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - ds.x, cy + (szReg - szSmall) * 0.5f),
                       isActive ? kColTextPrimary : kColTextSecondary, dStr.c_str());

        char numBuf[8];
        std::snprintf(numBuf, sizeof(numBuf), "%d", st.stepNumber);
        const ImVec2 nSz = DrawBadge(dl, fSmall, bsz, ImVec2(lx + 18.0f, cy + 1.5f), numBuf,
                                     isActive ? FadeColor(scol, 0.25f) : kColBgPill, scol,
                                     FadeColor(scol, 0.65f));
        const float hx = lx + 18.0f + nSz.x + 5.0f;
        DrawShadowText(dl, isActive ? fReg : fSmall, isActive ? szReg : szSmall,
                       ImVec2(hx, isActive ? cy : cy + (szReg - szSmall) * 0.5f),
                       isActive ? kColTextPrimary : kColTextSecondary,
                       FitText(isActive ? fReg : fSmall, isActive ? szReg : szSmall, st.headline,
                               rx - ds.x - hx - 6.0f)
                           .c_str());
        cy += szReg + 1.0f;

        if (!st.detail.empty()) {
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy),
                           isActive ? scol : kColTextMuted,
                           FitText(fSmall, szSmall, st.detail, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 4.0f;
        }
        if (isActive && !st.reason.empty()) {
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                           FitText(fSmall, szSmall, st.reason, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 3.0f;
        }
        if (!st.completed && st.legPoints.empty() && st.distFromPrev > 60.0f) {
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                           FitText(fSmall, szSmall, "no road route - off-road segment",
                                   rx - (lx + 18.0f))
                               .c_str());
            cy += szSmall + 3.0f;
        }
        if (st.overpackSlots > 0) {
            const std::string op = "+" + std::to_string(st.overpackSlots) +
                                   "s overpack (loose on top)";
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                           FitText(fSmall, szSmall, op, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 3.0f;
        }
        ++shown;
    }

    if (rp.overpackCandidates > 0 && rp.slotBudget > 0) {
        std::string op = "OVERPACK +" + std::to_string(rp.overpackCandidates) +
                         (rp.overpackCandidates == 1 ? " job" : " jobs");
        if (rp.overpackTripMeters > 50.0f) {
            op += " · saves " + FormatDistCompact(rp.overpackTripMeters, metric);
        }
        op += " · Alt+O";
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                       FitText(fSmall, szSmall, op, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 2.0f;
    }

    for (size_t i = 0; i < rp.reloadNeeded.size() && i < 2; ++i) {
        const ReloadHint& rh = rp.reloadNeeded[i];
        const std::string line = "RELOAD: " + rh.zoneName + " · " + std::to_string(rh.count) +
                                 " " + rh.cargoName;
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColWarn,
                       FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 2.0f;
    }

    if (static_cast<size_t>(pendingCount) > shown) {
        char moreBuf[32];
        const size_t extra = static_cast<size_t>(pendingCount) - shown;
        std::snprintf(moreBuf, sizeof(moreBuf), "+%zu more stop%s", extra, extra == 1 ? "" : "s");
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted, moreBuf);
        cy += szSmall + 2.0f;
    }

    if (rp.hasBundled) {
        const float hsz = std::max(14.0f, szSmall - 2.5f);
        const float maxHintW = rx - (lx + 18.0f);
        DrawShadowText(dl, fSmall, hsz, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, hsz,
                               "Alt+1..4 add · Alt+A auto · Alt+L lock · Alt+C clear", maxHintW)
                           .c_str());
        cy += hsz + 2.0f;
        DrawShadowText(dl, fSmall, hsz, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, hsz, "Alt+N loaded · Alt+S slots · Alt+O overpack", maxHintW)
                           .c_str());
        cy += hsz + 4.0f;
    }

    return cy + 2.0f;
}

float DrawNearbyPanel(ImDrawList* dl, float x, float y, float width, float maxY,
                      const SaveState& save, const MapLogistics& logi, const UiFonts& fonts) {
    const bool haveWh = logi.warehouseAlert.active;
    const bool haveGw = logi.gatewayAlert.active;
    const bool haveNearby = !logi.nearbyItems.empty();
    if (!haveWh && !haveGw && !haveNearby && !logi.hasNearbyUpgrade && !logi.onboardHold &&
        logi.quickWins.empty()) {
        return y;
    }

    const bool metric = save.metricSystem;
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float bsz = std::max(13.5f, szSmall - 2.5f);

    const float lx = x + 6.0f;
    const float rx = x + width - 6.0f;
    float cy = y;

    // 1. Warehouse / Supply Proximity Callout
    if (haveWh && cy + (szSmall + 4.0f) * 3.0f <= maxY) {
        if (cy > 36.0f) {
            DrawStealthDivider(dl, lx, rx, cy);
            cy += 8.0f;
        }
        const WarehouseAlert& wa = logi.warehouseAlert;
        const size_t shownMatches = std::min<size_t>(wa.matches.size(), 4);

        DrawIconCube(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 6.0f, kColEmerald);
        const std::string hdr = "SUPPLY NEARBY · " + wa.zoneName + " (" +
                                FormatDistCompact(wa.dist, metric) + ")";
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, szSmall, hdr, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 3.0f;

        std::string supList = "Stocks: ";
        for (size_t i = 0; i < wa.suppliedCargoNames.size(); ++i) {
            if (i > 0) supList += ", ";
            supList += wa.suppliedCargoNames[i];
        }
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextSecondary,
                       FitText(fSmall, szSmall, supList, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 5.0f;

        for (size_t i = 0; i < shownMatches; ++i) {
            if (cy + szSmall + 4.0f > maxY) break;
            const WarehouseMatchJob& m = wa.matches[i];
            const ImU32 arrowCol = m.status == QuestStatus::Tracked ? kColAmber : kColEmerald;
            DrawBearingArrow(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 4.8f, m.dropoffRelAngle,
                             arrowCol);
            const std::string dstr = FormatDistCompact(m.dropoffDist, metric);
            const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 80.0f, 0.0f, dstr.c_str());
            DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - ds.x, cy), kColTextSecondary,
                           dstr.c_str());
            const std::string rowStr = m.cargoName + " x" + std::to_string(m.countNeeded) + " " +
                                       FormatUnitSlotTag(m.slots) + " -> " + m.questTitle;
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextPrimary,
                           FitText(fSmall, szSmall, rowStr, rx - ds.x - (lx + 18.0f) - 6.0f)
                               .c_str());
            cy += szSmall + 4.0f;
        }
        if (!wa.futureNeeds.empty() && cy + szSmall + 4.0f <= maxY) {
            std::string fut = "Future stages: ";
            const size_t fn = std::min<size_t>(wa.futureNeeds.size(), 3);
            for (size_t i = 0; i < fn; ++i) {
                if (i > 0) fut += ", ";
                fut += Shorten(wa.futureNeeds[i].cargoName, 14) + " x" +
                       std::to_string(wa.futureNeeds[i].futureCount);
            }
            dl->AddCircleFilled(ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 2.8f, kColCyan, 10);
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColCyan,
                           FitText(fSmall, szSmall, fut, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 4.0f;
        }
        cy += 4.0f;
    }

    // 2. Gateway "Don't Go Empty-Handed" Proximity Callout
    if (haveGw && cy + (szSmall + 4.0f) * 3.0f <= maxY) {
        if (cy > 36.0f) {
            DrawStealthDivider(dl, lx, rx, cy);
            cy += 8.0f;
        }
        const GatewayAlert& ga = logi.gatewayAlert;
        const size_t shown = std::min<size_t>(ga.needs.size(), 4);

        DrawIconPortal(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 6.0f, kColSlateBlue);
        const std::string hdr =
            "GATEWAY -> " + ga.destMapName + " (" + FormatDistCompact(ga.dist, metric) + ")";
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                       FitText(fSmall, szSmall, hdr, rx - (lx + 18.0f)).c_str());
        cy += szSmall + 3.0f;

        DrawShadowText(
            dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextSecondary,
            FitText(fSmall, szSmall, "Needed ahead (not stocked there):", rx - (lx + 18.0f))
                .c_str());
        cy += szSmall + 5.0f;

        for (size_t i = 0; i < shown; ++i) {
            if (cy + szSmall + 4.0f > maxY) break;
            const GatewayNeed& gn = ga.needs[i];
            const char* tag = gn.availableHere ? "HERE" : "OTHER MAP";
            const ImVec2 ts = fSmall->CalcTextSizeA(bsz, 120.0f, 0.0f, tag);
            const ImVec2 bSz = DrawBadge(dl, fSmall, bsz, ImVec2(rx - ts.x - 11.0f, cy - 0.5f), tag,
                                         kColBgPill,
                                         gn.availableHere ? kColTextPrimary : kColTextMuted,
                                         kColBorder);
            dl->AddCircleFilled(ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 2.8f,
                                gn.availableHere ? kColEmerald : kColWarn, 10);
            const std::string itemLbl = gn.cargoName + " x" + std::to_string(gn.totalNeeded);
            const std::string fitted = FitLabeledTag(fSmall, szSmall, itemLbl,
                                                     FormatUnitSlotTag(gn.slots),
                                                     rx - bSz.x - (lx + 16.0f) - 6.0f);
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 16.0f, cy),
                           gn.availableHere ? kColTextPrimary : kColTextSecondary, fitted.c_str());
            cy += szSmall + 4.0f;
        }
        cy += 4.0f;
    }

    // 3. Quick Wins & On Route / Along Route & Nearby (Stealth Floating)
    if ((!logi.quickWins.empty() || haveNearby || logi.hasNearbyUpgrade || logi.onboardHold) &&
        cy + szSmall + szReg + 22.0f <= maxY) {
        if (cy > 36.0f) {
            DrawStealthDivider(dl, lx, rx, cy);
            cy += 8.0f;
        }
        const bool useQuickWins = !logi.quickWins.empty();
        const size_t n = useQuickWins ? logi.quickWins.size() : logi.nearbyItems.size();

        char cntBuf[56];
        if (logi.onboardHold) {
            std::snprintf(cntBuf, sizeof(cntBuf), "DELIVER FIRST · F12");
        } else if (useQuickWins) {
            std::snprintf(cntBuf, sizeof(cntBuf), "Alt+1..4 · Alt+A · F12");
        } else {
            std::snprintf(cntBuf, sizeof(cntBuf), "%zu OPEN · F12", logi.allOpenQuests.size());
        }
        const ImVec2 cs = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, cntBuf);
        DrawShadowText(dl, fSmall, szSmall, ImVec2(rx - cs.x, cy + 1.0f), kColTextMuted, cntBuf);

        DrawIconRoute(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f + 1.0f), 6.2f,
                      logi.onboardHold ? kColEmerald : kColCyan);
        const char* hdrLbl = logi.onboardHold
                                 ? "ONBOARD CARGO"
                                 : (useQuickWins ? "QUICK WINS & ON ROUTE"
                                                 : "ALONG ROUTE & NEARBY");
        DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy + 1.0f),
                       logi.onboardHold ? kColEmerald : kColTextMuted,
                       FitText(fSmall, szSmall, hdrLbl, rx - cs.x - (lx + 18.0f) - 6.0f).c_str());
        cy += szSmall + 6.0f;

        if (!save.cargoTelemetryValid && useQuickWins) {
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColAmber,
                           "CARGO TELEMETRY N/A · F6 probe for details");
            cy += szSmall + 4.0f;
        }

        if (logi.onboardHold) {
            const std::string hold = logi.onboardSummary + " · deliver first";
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextPrimary,
                           FitText(fSmall, szSmall, hold, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 5.0f;
        }

        if (useQuickWins) {
            const float rowEst = szReg + szSmall + 13.0f;
            for (size_t i = 0; i < n; ++i) {
                if (cy + rowEst > maxY) break;
                if (i > 0) {
                    DrawStealthDivider(dl, lx + 18.0f, rx, cy);
                    cy += 5.0f;
                }
                const TripSuggestion& qw = logi.quickWins[i];
                const ImU32 bcol = qw.selected ? kColEmerald : TripBadgeColor(qw.badge);
                const ImVec2 icPos(lx + 6.5f, cy + szReg * 0.5f);
                if (qw.selected || qw.badge == TripBadgeKind::GrabHere ||
                    qw.badge == TripBadgeKind::SameCargo) {
                    DrawIconCheck(dl, icPos, 6.0f, kColEmerald);
                } else if (!qw.hasPickup && qw.actionHint.find("Deliver") != std::string::npos) {
                    DrawIconTruck(dl, icPos, 6.0f, kColWarn);
                } else {
                    DrawBearingArrow(dl, icPos, 5.2f,
                                     qw.hasPickup ? qw.pickupRelAngle : qw.dropoffRelAngle, bcol);
                }

                const float dispMeters =
                    qw.totalTripMeters > 0.0f ? qw.totalTripMeters : qw.dropoffDist;
                const std::string dstr = FormatDist(dispMeters, metric);
                const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, dstr.c_str());
                DrawShadowText(dl, fSmall, szSmall,
                               ImVec2(rx - ds.x, cy + (szReg - szSmall) * 0.5f), kColTextSecondary,
                               dstr.c_str());

                float titleX = lx + 18.0f;
                char rankBuf[16];
                if (qw.selected) std::snprintf(rankBuf, sizeof(rankBuf), "IN #%d", qw.rank);
                else std::snprintf(rankBuf, sizeof(rankBuf), "#%d", qw.rank);
                const ImVec2 rSz = DrawBadge(
                    dl, fSmall, bsz, ImVec2(titleX, cy + 1.5f), rankBuf,
                    qw.selected ? FadeColor(kColEmerald, 0.28f) : kColBgPill,
                    qw.selected ? kColEmerald : kColTextSecondary,
                    qw.selected ? FadeColor(kColEmerald, 0.75f) : kColBorder);
                titleX += rSz.x + 4.0f;

                // Title first, then compact neutral status pill if space permits (matches Mockup D)
                const char* bLbl = TripBadgeLabel(qw);
                const float bLblW = fSmall->CalcTextSizeA(bsz, 120.0f, 0.0f, bLbl).x + 15.0f;
                const float maxTitleW = rx - ds.x - titleX - 8.0f;
                const std::string fittedTitle =
                    FitText(fReg, szReg, qw.questTitle,
                            maxTitleW > bLblW + 70.0f ? (maxTitleW - bLblW) : maxTitleW);
                DrawShadowText(dl, fReg, szReg, ImVec2(titleX, cy), kColTextPrimary,
                               fittedTitle.c_str());
                const float drawnTitleW =
                    fReg->CalcTextSizeA(szReg, 400.0f, 0.0f, fittedTitle.c_str()).x;
                if (titleX + drawnTitleW + 6.0f + bLblW <= rx - ds.x - 4.0f) {
                    DrawBadge(dl, fSmall, bsz, ImVec2(titleX + drawnTitleW + 6.0f, cy + 1.5f),
                              bLbl, kColBgPill, kColTextSecondary, kColBorder);
                }
                cy += szReg + 2.0f;

                std::string sub;
                const std::string sTag = FormatSlotsTag(qw.slots, qw.hasLogs, false);
                if (qw.hasPickup && qw.isVehicleRecovery) {
                    sub = Shorten(qw.actionHint.empty() ? ("Tow " + qw.pickupZoneName)
                                                        : qw.actionHint,
                                  18) +
                          " (" + FormatDistCompact(qw.pickupDist, metric) + ") -> " +
                          Shorten(qw.dropoffZoneName, 14) + " (" +
                          FormatDistCompact(qw.haulDist > 0.0f ? qw.haulDist : qw.dropoffDist,
                                            metric) +
                          ")";
                    if (!qw.giverZoneId.empty()) sub += " (accept)";
                    if (qw.isBackhaul) sub += " [BACKHAUL]";
                    if (qw.completesQuest) sub += " [1-TRIP]";
                } else if (qw.hasPickup) {
                    sub = Shorten(qw.cargoName, 15) + " x" + std::to_string(qw.countNeeded);
                    if (!sTag.empty()) sub += " [" + sTag + "]";
                    sub += " · ";
                    if (!qw.giverZoneId.empty() && qw.pickupSpawnsOnAccept) {
                        sub += "Accept -> ";
                    }
                    sub += Shorten(qw.pickupZoneName, 13) + " (" +
                           FormatDistCompact(qw.pickupDist, metric) + ") -> " +
                           Shorten(qw.dropoffZoneName, 12) + " (" +
                           FormatDistCompact(qw.haulDist > 0.0f ? qw.haulDist : qw.dropoffDist,
                                             metric) +
                           ")";
                    if (!qw.giverZoneId.empty() && !qw.pickupSpawnsOnAccept) {
                        sub += " (accept)";
                    } else if (qw.giverZoneId.empty() && qw.pickupSpawnsOnAccept &&
                               qw.status == QuestStatus::Contract) {
                        sub += " (start contract)";
                    }
                    if (qw.clearsTrackedDetour) sub += " [FIX ROUTE]";
                    else if (qw.unlocksTrackedCargo) sub += " [UNLOCKS CARGO]";
                    else if (qw.samePickupWarehouse) sub += " [CO-LOAD]";
                    else if (qw.sameDropoff) sub += " [SAME DROP]";
                    else if (qw.isBackhaul) sub += " [BACKHAUL]";
                    if (qw.completesQuest) sub += " [1-TRIP]";
                } else {
                    if (qw.dropoffZoneName.empty() ||
                        qw.actionHint.find(qw.dropoffZoneName) != std::string::npos) {
                        sub = qw.actionHint;
                    } else {
                        sub = qw.actionHint + " -> " + Shorten(qw.dropoffZoneName, 16);
                    }
                    if (qw.onRoute && qw.detourMeters > 2.0f) {
                        sub += " · +" + FormatDistCompact(qw.detourMeters, metric) + " detour";
                    }
                }
                DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                               FitText(fSmall, szSmall, sub, rx - (lx + 18.0f)).c_str());
                cy += szSmall + 5.0f;
            }
        } else {
            const float rowEst = szReg + szSmall + 13.0f;
            for (size_t i = 0; i < n; ++i) {
                if (cy + rowEst > maxY) break;
                if (i > 0) {
                    DrawStealthDivider(dl, lx + 18.0f, rx, cy);
                    cy += 5.0f;
                }
                const OpenPin& p = logi.nearbyItems[i];
                const ImU32 bcol = StatusBadgeColor(p.status, p.sharesTrackedCargo, p.onRoute);
                const char* blbl = StatusBadgeLabel(p.status, p.sharesTrackedCargo, p.onRoute);
                const ImVec2 icPos(lx + 6.5f, cy + szReg * 0.5f);
                if (p.sharesTrackedCargo) {
                    DrawIconCheck(dl, icPos, 6.0f, kColEmerald);
                } else if (p.cargos.empty() && p.nonCargoSummary.find("Deliver") != std::string::npos) {
                    DrawIconTruck(dl, icPos, 6.0f, kColWarn);
                } else {
                    DrawBearingArrow(dl, icPos, 5.2f, p.relAngleRad, bcol);
                }

                const std::string dstr = FormatDist(p.dist, metric);
                const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, dstr.c_str());
                DrawShadowText(dl, fSmall, szSmall,
                               ImVec2(rx - ds.x, cy + (szReg - szSmall) * 0.5f), kColTextSecondary,
                               dstr.c_str());

                const float titleX = lx + 18.0f;
                const float bLblW = fSmall->CalcTextSizeA(bsz, 120.0f, 0.0f, blbl).x + 15.0f;
                const float maxTitleW = rx - ds.x - titleX - 8.0f;
                const std::string fittedTitle =
                    FitText(fReg, szReg, p.questTitle,
                            maxTitleW > bLblW + 70.0f ? (maxTitleW - bLblW) : maxTitleW);
                DrawShadowText(dl, fReg, szReg, ImVec2(titleX, cy), kColTextPrimary,
                               fittedTitle.c_str());
                const float drawnTitleW =
                    fReg->CalcTextSizeA(szReg, 400.0f, 0.0f, fittedTitle.c_str()).x;
                if (titleX + drawnTitleW + 6.0f + bLblW <= rx - ds.x - 4.0f) {
                    DrawBadge(dl, fSmall, bsz, ImVec2(titleX + drawnTitleW + 6.0f, cy + 1.5f),
                              blbl, kColBgPill, kColTextSecondary, kColBorder);
                }
                cy += szReg + 2.0f;

                std::string sub;
                for (size_t ci = 0; ci < p.cargos.size(); ++ci) {
                    if (ci > 0) sub += ", ";
                    sub += p.cargos[ci].cargoName + " x" + std::to_string(p.cargos[ci].remaining);
                }
                if (sub.empty()) sub = p.nonCargoSummary;
                const std::string sTag = FormatSlotsTag(p.totalSlots, p.hasLogs, false);
                if (!sTag.empty()) sub += " [" + sTag + "]";
                if (p.onRoute && p.detourMeters > 2.0f) {
                    sub += " · +" + FormatDistCompact(p.detourMeters, metric) + " detour";
                }
                DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextMuted,
                               FitText(fSmall, szSmall, sub, rx - (lx + 18.0f)).c_str());
                cy += szSmall + 5.0f;
            }
        }

        if (logi.hasNearbyUpgrade && cy + szSmall + 10.0f <= maxY) {
            DrawStealthDivider(dl, lx, rx, cy);
            cy += 5.0f;
            DrawShape(dl, ImVec2(lx + 6.5f, cy + szSmall * 0.5f), 5.2f, kColFuelYellow,
                      MarkerShape::Star);
            const std::string ustr =
                "Upgrade nearby · " + FormatDist(logi.nearbyUpgradeDist, metric);
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, cy), kColTextSecondary,
                           FitText(fSmall, szSmall, ustr, rx - (lx + 18.0f)).c_str());
            cy += szSmall + 4.0f;
        }
    }
    return cy;
}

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

const char* VehicleKindBadge(const std::string& kind) {
    if (kind == "fuel_trailer") return "FUEL TRAILER";
    if (kind == "service_trailer") return "SERVICE TRAILER";
    if (kind == "truck") return "WORLD TRUCK";
    if (kind == "trailer") return "TRAILER";
    return "VEHICLE";
}

ImU32 VehicleKindColor(const std::string& kind) {
    if (kind == "fuel_trailer") return kColFuelYellow;
    if (kind == "service_trailer") return kColEmerald;
    if (kind == "truck") return kColCyan;
    return kColTextSecondary;
}

void DrawMissionColumn(ImDrawList* dl, const std::vector<const MissionBoardEntry*>& items,
                       size_t begin, size_t end, float x0, float x1, float yTop, float yMax,
                       const SaveState& save, const StringTable& strings, ImFont* fReg,
                       ImFont* fSmall, float szReg, float szSmall, float bsz) {
    (void)strings;
    float ry = yTop;
    bool haveSection = false;
    int section = -1;
    for (size_t i = begin; i < end; ++i) {
        const MissionBoardEntry& e = *items[i];
        const int sec = LifecycleSectionId(e.lifecycle);
        if (!haveSection || sec != section) {
            if (ry + szSmall + 10.0f > yMax) break;
            section = sec;
            haveSection = true;
            ry += 4.0f;
            dl->AddText(fSmall, szSmall, ImVec2(x0, ry), LifecycleColor(e.lifecycle),
                        LifecycleSectionTitle(e.lifecycle));
            ry += szSmall + 4.0f;
        }
        if (ry + szReg + szSmall + 12.0f > yMax) break;

        const ImU32 lc = LifecycleColor(e.lifecycle);
        float tx = x0;
        float rowAdvance = szReg + 1.0f;
        const ImVec2 bs = DrawBadge(dl, fSmall, bsz, ImVec2(tx, ry + 1.0f),
                                    LifecycleBadgeText(e.lifecycle, e.discoveredOnMap),
                                    kColBgPill, lc, FadeColor(lc, 0.5f));
        rowAdvance = std::max(rowAdvance, 1.0f + bs.y + 2.5f);
        tx += bs.x + 5.0f;
        if (!e.infraTag.empty()) {
            const ImU32 ic = InfraColor(e.infraTag);
            const ImVec2 is = DrawBadge(dl, fSmall, bsz, ImVec2(tx, ry + 1.0f),
                                        e.infraTag.c_str(), kColBgPill, ic, FadeColor(ic, 0.45f));
            rowAdvance = std::max(rowAdvance, 1.0f + is.y + 2.5f);
            tx += is.x + 5.0f;
        }

        std::string rightTxt;
        if (e.nearestDistMeters < 1e29f) {
            rightTxt = FormatDist(e.nearestDistMeters, save.metricSystem);
        }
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
        ry += rowAdvance;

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
                    detail += "  " + std::to_string(e.totalRemainingSlots) + " slots left";
                } else if (e.hasLogs) {
                    detail += "  logs";
                }
            } else if (!e.progressSummary.empty()) {
                detail = e.progressSummary;
            }
            if (e.transitiveUnlocksQuests > 0) {
                if (!detail.empty()) detail += "  ";
                detail += "UNLOCKS " + std::to_string(e.transitiveUnlocksQuests) + " JOBS";
                dcol = kColViolet;
            } else if (!e.unlockedFacilityLabels.empty()) {
                if (!detail.empty()) detail += "  ";
                detail += "OPENS " + e.unlockedFacilityLabels.front();
                dcol = kColViolet;
            }
        }
        if (!detail.empty()) {
            dl->AddText(fSmall, szSmall, ImVec2(x0 + 6.0f, ry), dcol,
                        FitText(fSmall, szSmall, detail, x1 - (x0 + 6.0f)).c_str());
            ry += szSmall + 2.0f;
        }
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
        if (ry + szReg + szSmall + 12.0f > yMax) break;
        const ImU32 vc = VehicleKindColor(v.kind);
        const ImVec2 bs = DrawBadge(dl, fSmall, bsz, ImVec2(x0, ry + 1.0f),
                                    VehicleKindBadge(v.kind), kColBgPill, vc, FadeColor(vc, 0.5f));
        float rightW = 0.0f;
        std::string rightTxt;
        if (v.distMeters < 1e29f) rightTxt = FormatDist(v.distMeters, save.metricSystem);
        if (v.fuelLitres > 0.0f) {
            if (!rightTxt.empty()) rightTxt += "  ";
            rightTxt += std::to_string(static_cast<int>(v.fuelLitres)) + " L";
        }
        if (!rightTxt.empty()) {
            const ImVec2 rs = fSmall->CalcTextSizeA(szSmall, 200.0f, 0.0f, rightTxt.c_str());
            rightW = rs.x + 8.0f;
            dl->AddText(fSmall, szSmall, ImVec2(x1 - rs.x, ry + (szReg - szSmall) * 0.5f),
                        kColTextSecondary, rightTxt.c_str());
        }
        dl->AddText(fReg, szReg, ImVec2(x0 + bs.x + 6.0f, ry), kColTextPrimary,
                    FitText(fReg, szReg, v.displayName, x1 - rightW - (x0 + bs.x + 6.0f)).c_str());
        ry += std::max(szReg + 1.0f, 1.0f + bs.y + 2.5f);
        std::string detail;
        if (!v.task.empty()) {
            detail = "Task: " + strings.QuestName(v.task, PrettifyName(v.task));
        }
        if (!detail.empty()) {
            dl->AddText(fSmall, szSmall, ImVec2(x0 + bs.x + 6.0f, ry), kColTextMuted,
                        FitText(fSmall, szSmall, detail, x1 - (x0 + bs.x + 6.0f)).c_str());
            ry += szSmall + 2.0f;
        }
        ry += 5.0f;
    }
}

void DrawLogisticsBoard(ImDrawList* dl, const LevelInfo& level, const SaveState& save,
                        const StringTable& strings, const MapLogistics& logi,
                        const Config& cfg, const UiFonts& fonts, int boardPage) {
    ImFont* fReg = fonts.regular ? fonts.regular : ImGui::GetFont();
    ImFont* fBold = fonts.bold ? fonts.bold : fReg;
    ImFont* fSmall = fonts.small ? fonts.small : fReg;
    const float szReg = fReg->FontSize > 0 ? fReg->FontSize : 22.0f;
    const float szBold = fBold->FontSize > 0 ? fBold->FontSize : 26.0f;
    const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float bsz = std::max(14.0f, szSmall - 2.5f);
    const bool metric = save.metricSystem;

    const ImGuiIO& io = ImGui::GetIO();
    const float bw = std::min(1080.0f, io.DisplaySize.x - 80.0f);
    const float bh = std::min(580.0f, io.DisplaySize.y - 100.0f);
    const ImVec2 pmin((io.DisplaySize.x - bw) * 0.5f, (io.DisplaySize.y - bh) * 0.5f);
    const ImVec2 pmax(pmin.x + bw, pmin.y + bh);

    dl->AddRectFilled(ImVec2(0, 0), io.DisplaySize, IM_COL32(4, 6, 10, 125));
    DrawCardFrame(dl, pmin, pmax, kColAmber, IM_COL32(10, 14, 21, 244));

    const float pad = 16.0f;
    float y = pmin.y + 10.0f;
    char statsBuf[80];
    std::snprintf(statsBuf, sizeof(statsBuf), "WT %d/%d  |  UPG %d/%d  |  TASKS %d/%d  |  F12 close",
                  logi.watchpointsDone, logi.watchpointsTotal, logi.upgradesDone,
                  logi.upgradesTotal, logi.tasksDone, logi.tasksTotal);
    const ImVec2 chs = fSmall->CalcTextSizeA(szSmall, 440.0f, 0.0f, statsBuf);
    dl->AddText(fSmall, szSmall, ImVec2(pmax.x - pad - chs.x, y + (szBold - szSmall) * 0.5f),
                kColTextSecondary, statsBuf);

    const int tab = std::clamp(cfg.boardTab, 0, 2);
    static constexpr const char* kTabTitles[3] = {
        "MAP CARGO MANIFEST & OPEN JOBS", "MISSION PROGRESSION", "WORLD VEHICLES & TRAILERS"};
    const std::string header = strings.LevelName(level.id) + "  |  " + kTabTitles[tab];
    dl->AddText(fBold, szBold, ImVec2(pmin.x + pad, y), kColTextPrimary,
                FitText(fBold, szBold, header, (pmax.x - pad - chs.x - 12.0f) - (pmin.x + pad))
                    .c_str());
    y += szBold + 6.0f;
    dl->AddLine(ImVec2(pmin.x + pad, y), ImVec2(pmax.x - pad, y), kColBorder, 1.0f);
    y += 6.0f;

    const float tabSz = std::max(14.0f, szSmall - 2.5f);
    const float tabBarY = y;
    const float bodyTopY = tabBarY + tabSz + 10.0f;
    const float bodyMaxY = pmax.y - 12.0f;
    const float bodyH = std::max(120.0f, bodyMaxY - bodyTopY);

    const float manifestRowH = szReg + szSmall + 5.0f;
    const size_t manifestBannerReserve =
        logi.loadPlan.valid ? (logi.loadPlan.overCapacity ? 3 : 2) : 1;
    const size_t manifestLeftPerPage =
        std::max<size_t>(3, static_cast<size_t>(bodyH / (manifestRowH + 2.0f)) - manifestBannerReserve);

    int totalPages = 1;
    int curPage = 0;
    if (tab == 0) {
        const size_t rightPerPage = std::max<size_t>(3, static_cast<size_t>(bodyH / (szReg + szSmall + 7.0f)) - 1);
        const int leftPages = static_cast<int>(
            std::max<size_t>(1, (logi.cargoDemand.size() + manifestLeftPerPage - 1) /
                                    manifestLeftPerPage));
        const int rightPages =
            static_cast<int>(std::max<size_t>(1, (logi.allOpenQuests.size() + rightPerPage - 1) / rightPerPage));
        totalPages = std::max(leftPages, rightPages);
        curPage = std::clamp(boardPage, 0, totalPages - 1);
    } else if (tab == 1) {
        const size_t perCol = std::max<size_t>(3, static_cast<size_t>(bodyH / (szReg + szSmall + 20.0f)));
        const size_t perPage = perCol * 2;
        totalPages =
            static_cast<int>(std::max<size_t>(1, (logi.progression.missions.size() + perPage - 1) / perPage));
        curPage = std::clamp(boardPage, 0, totalPages - 1);
    } else {
        const size_t perPage = std::max<size_t>(4, static_cast<size_t>(bodyH / (szReg + szSmall + 16.0f)));
        totalPages =
            static_cast<int>(std::max<size_t>(1, (logi.progression.vehicles.size() + perPage - 1) / perPage));
        curPage = std::clamp(boardPage, 0, totalPages - 1);
    }

    // Tab bar: [ / ] or / cycles Manifest -> Missions -> Vehicles; PgUp/PgDn pages.
    {
        char tabLabels[3][64];
        std::snprintf(tabLabels[0], sizeof(tabLabels[0]), "MANIFEST");
        std::snprintf(tabLabels[1], sizeof(tabLabels[1]), "MISSIONS %zu",
                      logi.progression.missions.size());
        std::snprintf(tabLabels[2], sizeof(tabLabels[2]), "VEHICLES %zu",
                      logi.progression.vehicles.size());
        static constexpr ImU32 kTabAccents[3] = {kColAmber, kColEmerald, kColCyan};
        float tx = pmin.x + pad;
        for (int i = 0; i < 3; ++i) {
            const bool sel = (i == tab);
            const ImU32 accent = kTabAccents[i];
            const ImVec2 tb = DrawBadge(
                dl, fSmall, tabSz, ImVec2(tx, tabBarY), tabLabels[i],
                sel ? FadeColor(accent, 0.22f) : kColBgPill,
                sel ? accent : kColTextMuted, sel ? FadeColor(accent, 0.75f) : kColBorder);
            tx += tb.x + 7.0f;
        }
        char hintBuf[96];
        std::snprintf(hintBuf, sizeof(hintBuf), "Page %d/%d · [ ] or / tab · PgUp/PgDn · F12 close",
                      curPage + 1, totalPages);
        const ImVec2 hs = fSmall->CalcTextSizeA(tabSz, 480.0f, 0.0f, hintBuf);
        dl->AddText(fSmall, tabSz, ImVec2(pmax.x - pad - hs.x, tabBarY + 2.0f), kColTextMuted,
                    hintBuf);
        y = bodyTopY;
        dl->AddLine(ImVec2(pmin.x + pad, y - 4.0f), ImVec2(pmax.x - pad, y - 4.0f), kColBorder,
                    1.0f);
    }

    if (tab == 0) {
    const float leftW = bw * 0.54f;
    const float splitX = pmin.x + leftW;
    dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, pmax.y - 12.0f), kColBorder, 1.0f);

    // Left column: Total Cargo Demand
    {
        float ly = y;
        const float lx = pmin.x + pad;
        const float lrx = splitX - 12.0f;
        dl->AddText(fSmall, szSmall, ImVec2(lx, ly), kColAmber,
                    "CARGO NEEDED  (this map · other maps · total)");
        ly += szSmall + 6.0f;

        if (curPage == 0 && logi.loadPlan.valid) {
            std::string bulkHdr = "BEST BULK @ " + logi.loadPlan.zoneName + " (" +
                                  FormatDist(logi.loadPlan.dist, metric) + ")";
            if (logi.loadPlan.units > 0) {
                bulkHdr += " · " + std::to_string(logi.loadPlan.units) + "u";
            }
            if (logi.loadPlan.slots > 0 || logi.loadPlan.requiredSlots > 0) {
                const int shown = logi.loadPlan.overCapacity ? logi.loadPlan.requiredSlots
                                                             : logi.loadPlan.slots;
                bulkHdr += " · " + std::to_string(shown);
                if (logi.loadPlan.slotBudget > 0) {
                    bulkHdr += "/" + std::to_string(logi.loadPlan.slotBudget);
                }
                bulkHdr += "s";
                if (logi.loadPlan.hasLogs) bulkHdr += "+LOG";
                if (logi.loadPlan.overpack && logi.loadPlan.slotBudget > 0 &&
                    logi.loadPlan.slots > logi.loadPlan.slotBudget) {
                    bulkHdr += " (overpack)";
                }
            } else if (logi.loadPlan.hasLogs) {
                bulkHdr += " · LOG CARRIER";
            }
            dl->AddText(fSmall, szSmall, ImVec2(lx, ly),
                        logi.loadPlan.overCapacity ? kColWarn : kColEmerald,
                        FitText(fSmall, szSmall, bulkHdr, lrx - lx).c_str());
            ly += szSmall + 2.0f;

            std::string loadItems = "Load: ";
            for (size_t i = 0; i < logi.loadPlan.items.size(); ++i) {
                if (i > 0) loadItems += " + ";
                loadItems += std::to_string(logi.loadPlan.items[i].take) + " " +
                             logi.loadPlan.items[i].cargoName;
                if (logi.loadPlan.items[i].slotsPerUnit < 0) loadItems += " [LOG]";
                if (logi.loadPlan.items[i].forLater) loadItems += " (later)";
            }
            dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColTextPrimary,
                        FitText(fSmall, szSmall, loadItems, lrx - (lx + 8.0f)).c_str());
            ly += szSmall + 4.0f;

            if (logi.loadPlan.overCapacity) {
                std::string warn = "NEEDS TRAILER";
                if (!logi.loadPlan.trailerName.empty()) {
                    warn += " · " + logi.loadPlan.trailerName;
                    if (logi.loadPlan.trailerDist > 0.0f && logi.loadPlan.trailerDist < 1e29f) {
                        warn += " (" + FormatDist(logi.loadPlan.trailerDist, metric) + ")";
                    }
                }
                dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColWarn,
                            FitText(fSmall, szSmall, warn, lrx - (lx + 8.0f)).c_str());
                ly += szSmall + 4.0f;
            }
        }

        if (logi.cargoDemand.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, ly), kColTextMuted,
                        "No cargo deliveries in this region.");
        } else {
            const float rowH = manifestRowH;
            const size_t lStart = static_cast<size_t>(curPage) * manifestLeftPerPage;
            const size_t lEnd = std::min(logi.cargoDemand.size(), lStart + manifestLeftPerPage);
            for (size_t ci = lStart; ci < lEnd; ++ci) {
                const CargoDemandRow& cr = logi.cargoDemand[ci];
                if (ly + rowH > pmax.y - 12.0f) break;
                const bool hasTracked = cr.trackedNeeded > 0;
                const int here = cr.totalNeeded + cr.futureStageNeeded;
                const int other = cr.regionFutureNeeded;
                const int tot = here + other;
                const bool futureOnly = (cr.totalNeeded == 0 && cr.futureStageNeeded > 0);
                const bool otherOnly = (here == 0 && other > 0);

                std::string qstr;
                if (here > 0 && other > 0) {
                    if (cr.totalNeeded > 0 && cr.futureStageNeeded > 0) {
                        qstr = std::to_string(here) + " here (" + std::to_string(cr.totalNeeded) +
                               "+" + std::to_string(cr.futureStageNeeded) + ") · " +
                               std::to_string(other) + " other · " + std::to_string(tot) + " tot";
                    } else if (cr.totalNeeded == 0) {
                        qstr = std::to_string(here) + " later · " + std::to_string(other) +
                               " other · " + std::to_string(tot) + " tot";
                    } else {
                        qstr = std::to_string(here) + " here · " + std::to_string(other) +
                               " other · " + std::to_string(tot) + " tot";
                    }
                } else if (here > 0) {
                    if (cr.totalNeeded == 0) {
                        qstr = std::to_string(here) + " later (this map)";
                    } else if (cr.futureStageNeeded > 0) {
                        qstr = std::to_string(here) + " here (" + std::to_string(cr.totalNeeded) +
                               " now + " + std::to_string(cr.futureStageNeeded) + " later)";
                    } else {
                        qstr = std::to_string(here) + " here (" + std::to_string(cr.jobCount) +
                               (cr.jobCount == 1 ? " job)" : " jobs)");
                    }
                } else {
                    qstr = "0 here · " + std::to_string(other) + " other · " +
                           std::to_string(tot) + " tot";
                }
                if (cr.onTruck > 0) qstr += " · have " + std::to_string(cr.onTruck);

                const ImVec2 qs = fSmall->CalcTextSizeA(szSmall, 340.0f, 0.0f, qstr.c_str());
                dl->AddText(fSmall, szSmall,
                            ImVec2(lrx - qs.x, ly + (szReg - szSmall) * 0.5f),
                            hasTracked ? kColAmber
                                       : ((futureOnly || otherOnly) ? kColCyan : kColTextSecondary),
                            qstr.c_str());

                const std::string ctitle = FitLabeledTag(
                    fReg, szReg, cr.cargoName, FormatUnitSlotTag(cr.slots), lrx - qs.x - lx - 8.0f);
                dl->AddText(fReg, szReg, ImVec2(lx, ly),
                            cr.covered && !otherOnly
                                ? kColEmerald
                                : (hasTracked ? kColAmber
                                              : ((futureOnly || otherOnly) ? kColTextSecondary
                                                                           : kColTextPrimary)),
                            ctitle.c_str());
                ly += szReg + 1.0f;

                const float subMaxW = lrx - (lx + 8.0f);
                const std::string otherSuffix =
                    cr.otherMapsSummary.empty() ? std::string()
                                                : " · Other: " + cr.otherMapsSummary;
                const std::string laterSuffix =
                    cr.futureStageZoneName.empty()
                        ? std::string()
                        : " · later: " + cr.futureStageZoneName +
                              (cr.futureStageNumber > 0
                                   ? " (st " + std::to_string(cr.futureStageNumber) + ")"
                                   : std::string());
                if (cr.hasLocalSource) {
                    std::string sstr = (cr.sourceIsCraft ? "Craft: " : "Bulk: ") +
                                       cr.sourceZoneName + " (" +
                                       FormatDist(cr.sourceDist, metric) + ")";
                    if (cr.sourceStock < 0) sstr += " [UNLIM]";
                    else sstr += " [" + std::to_string(cr.sourceStock) + "]";
                    sstr += !otherSuffix.empty() ? otherSuffix : laterSuffix;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColEmerald,
                                FitText(fSmall, szSmall, sstr, subMaxW).c_str());
                } else if (cr.localSpawnUnits > 0 && !cr.unlockQuestTitle.empty()) {
                    std::string ustr = "Spawns: " + cr.localSpawnSummary + " (" +
                                       std::to_string(cr.localSpawnUnits) + ") · Bulk: ";
                    if (!cr.unlockZoneName.empty()) ustr += cr.unlockZoneName + " via ";
                    ustr += cr.unlockQuestTitle;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColCyan,
                                FitText(fSmall, szSmall, ustr, subMaxW).c_str());
                } else if (cr.localSpawnUnits > 0) {
                    std::string spStr = "Mission spawn on map: " + cr.localSpawnSummary + " (" +
                                        std::to_string(cr.localSpawnUnits) + ")" + otherSuffix;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColCyan,
                                FitText(fSmall, szSmall, spStr, subMaxW).c_str());
                } else if (!cr.unlockQuestTitle.empty()) {
                    std::string ustr = "Unlock bulk: ";
                    if (!cr.unlockZoneName.empty()) ustr += cr.unlockZoneName + " via ";
                    ustr += cr.unlockQuestTitle;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColCyan,
                                FitText(fSmall, szSmall, ustr, subMaxW).c_str());
                } else if (!cr.remoteMapName.empty()) {
                    std::string rstr = "Bulk: " + cr.remoteMapName + " (" + cr.remoteZoneName +
                                       ")";
                    if (cr.remoteStock < 0) rstr += " [UNLIM]";
                    else rstr += " [" + std::to_string(cr.remoteStock) + "]";
                    rstr += otherSuffix;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColWarn,
                                FitText(fSmall, szSmall, rstr, subMaxW).c_str());
                } else if (cr.hasRegionSpawn) {
                    std::string rsStr = "Mission spawn on other map";
                    if (!cr.otherMapsSummary.empty()) rsStr += " (" + cr.otherMapsSummary + ")";
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColCyan,
                                FitText(fSmall, szSmall, rsStr, subMaxW).c_str());
                } else {
                    std::string fbStr = "Off-map (bring via gateway)" + otherSuffix;
                    dl->AddText(fSmall, szSmall, ImVec2(lx + 8.0f, ly), kColWarn,
                                FitText(fSmall, szSmall, fbStr, subMaxW).c_str());
                }
                ly += szSmall + 4.0f;
            }
        }
    }

    // Right column: Open Quests on This Map
    {
        float ry = y;
        const float rx0 = splitX + 14.0f;
        const float rx1 = pmax.x - pad;
        char hdr[48];
        std::snprintf(hdr, sizeof(hdr), "OPEN JOBS ON MAP (%zu)", logi.allOpenQuests.size());
        dl->AddText(fSmall, szSmall, ImVec2(rx0, ry), kColCyan, hdr);
        ry += szSmall + 6.0f;

        const float rowH = std::max(szReg, bsz + 5.0f) + szSmall + 7.0f;
        const size_t rightPerPage = std::max<size_t>(3, static_cast<size_t>(bodyH / (rowH + 1.0f)) - 1);
        const size_t rStart = static_cast<size_t>(curPage) * rightPerPage;
        const size_t rEnd = std::min(logi.allOpenQuests.size(), rStart + rightPerPage);
        for (size_t qi = rStart; qi < rEnd; ++qi) {
            const OpenQuestSummary& oq = logi.allOpenQuests[qi];
            if (ry + rowH > pmax.y - 12.0f) break;
            const ImU32 bcol = StatusBadgeColor(oq.status, oq.sharesTrackedCargo, oq.onRoute);
            const char* blbl = StatusBadgeLabel(oq.status, oq.sharesTrackedCargo, oq.onRoute);
            float tx = rx0;
            float rowAdvance = szReg + 1.0f;
            const ImVec2 bSz = DrawBadge(dl, fSmall, bsz, ImVec2(tx, ry + 1.5f), blbl, kColBgPill,
                                         bcol, FadeColor(bcol, 0.55f));
            rowAdvance = std::max(rowAdvance, 1.5f + bSz.y + 2.5f);
            tx += bSz.x + 5.0f;
            if (!oq.infraTag.empty()) {
                const ImU32 icol = InfraColor(oq.infraTag);
                const ImVec2 iSz =
                    DrawBadge(dl, fSmall, bsz, ImVec2(tx, ry + 1.5f), oq.infraTag.c_str(),
                              kColBgPill, icol, FadeColor(icol, 0.45f));
                rowAdvance = std::max(rowAdvance, 1.5f + iSz.y + 2.5f);
                tx += iSz.x + 6.0f;
            }

            const std::string dstr = FormatDist(oq.minDist, metric);
            const ImVec2 ds = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, dstr.c_str());
            dl->AddText(fSmall, szSmall, ImVec2(rx1 - ds.x, ry + (szReg - szSmall) * 0.5f),
                        kColTextSecondary, dstr.c_str());

            dl->AddText(fReg, szReg, ImVec2(tx, ry), kColTextPrimary,
                        FitText(fReg, szReg, oq.title, rx1 - ds.x - tx - 8.0f).c_str());
            ry += rowAdvance;

            char rew[32]{};
            float rewW = 0.0f;
            if (oq.rewardMoney > 0) std::snprintf(rew, sizeof(rew), "$%d", oq.rewardMoney);
            if (rew[0]) {
                const ImVec2 rws = fSmall->CalcTextSizeA(szSmall, 100.0f, 0.0f, rew);
                rewW = rws.x + 8.0f;
                dl->AddText(fSmall, szSmall, ImVec2(rx1 - rws.x, ry), kColAmber, rew);
            }
            std::string nsum = oq.needsSummary;
            const std::string sTag = FormatSlotsTag(oq.totalSlots, oq.hasLogs, false);
            if (!sTag.empty()) nsum += " [" + sTag + "]";
            dl->AddText(fSmall, szSmall, ImVec2(rx0 + 8.0f, ry), kColTextMuted,
                        FitText(fSmall, szSmall, nsum, rx1 - rewW - (rx0 + 8.0f)).c_str());
            ry += szSmall + 5.0f;
        }
    }
    } else if (tab == 1) {
        // Mission progression: lifecycle states, live progress, blockers, and unlock value.
        const float lx = pmin.x + pad;
        const float splitX = pmin.x + bw * 0.5f;
        const float lrx = splitX - 12.0f;
        const float rx0 = splitX + 14.0f;
        const float rx1 = pmax.x - pad;
        const float yTop = y + 2.0f;
        const float yMax = pmax.y - 12.0f;
        dl->AddLine(ImVec2(splitX, y), ImVec2(splitX, yMax), kColBorder, 1.0f);

        const auto& missions = logi.progression.missions;
        if (missions.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, yTop + 4.0f), kColTextMuted,
                        "No open missions on this map.");
        } else {
            const size_t perCol = std::max<size_t>(3, static_cast<size_t>(bodyH / (szReg + szSmall + 20.0f)));
            const size_t perPage = perCol * 2;
            const size_t mStart = std::min(missions.size(), static_cast<size_t>(curPage) * perPage);
            const size_t mEnd = std::min(missions.size(), mStart + perPage);
            std::vector<const MissionBoardEntry*> items;
            items.reserve(mEnd - mStart);
            for (size_t mi = mStart; mi < mEnd; ++mi) items.push_back(&missions[mi]);
            const size_t mid = (items.size() + 1) / 2;
            DrawMissionColumn(dl, items, 0, mid, lx, lrx, yTop, yMax, save, strings, fReg,
                              fSmall, szReg, szSmall, bsz);
            DrawMissionColumn(dl, items, mid, items.size(), rx0, rx1, yTop, yMax, save, strings,
                              fReg, fSmall, szReg, szSmall, bsz);
        }
    } else {
        // World vehicles & free fuel/service trailers, nearest first.
        const float lx = pmin.x + pad;
        const float rx1 = pmax.x - pad;
        const auto& vehicles = logi.progression.vehicles;
        if (vehicles.empty()) {
            dl->AddText(fReg, szReg, ImVec2(lx, y + 4.0f), kColTextMuted,
                        "No world vehicles indexed for this map.");
        } else {
            const size_t perPage = std::max<size_t>(4, static_cast<size_t>(bodyH / (szReg + szSmall + 16.0f)));
            const size_t vStart = std::min(vehicles.size(), static_cast<size_t>(curPage) * perPage);
            const size_t vEnd = std::min(vehicles.size(), vStart + perPage);
            DrawVehicleColumn(dl, vehicles, vStart, vEnd, lx, rx1, y + 2.0f,
                              pmax.y - 12.0f, save, strings, fReg, fSmall, szReg, szSmall, bsz);
        }
    }
}

void DrawToastPill(ImDrawList* dl, const UiToast& toast, const Config& cfg, const UiFonts& fonts) {
    if (toast.remainingSec <= 0.0f || toast.text.empty()) return;
    ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
    const float sz = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
    const float fade = std::clamp(toast.remainingSec / 0.55f, 0.0f, 1.0f);

    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 ts = fSmall->CalcTextSizeA(sz, 520.0f, 0.0f, toast.text.c_str());
    const float bw = ts.x + 34.0f;
    const float bh = sz + 12.0f;
    const float bx = (io.DisplaySize.x - bw) * 0.5f;
    const float by = std::max(24.0f, cfg.topClearance) + 4.0f;
    const ImVec2 pmin(bx, by);
    const ImVec2 pmax(bx + bw, by + bh);
    const ImU32 accent = toast.accent ? toast.accent : kColCyan;

    dl->AddRectFilled(ImVec2(pmin.x, pmin.y + 2.0f), ImVec2(pmax.x, pmax.y + 2.0f),
                      IM_COL32(0, 0, 0, static_cast<int>(90 * fade)), bh * 0.5f);
    dl->AddRectFilled(pmin, pmax, FadeColor(IM_COL32(10, 14, 21, 232), fade), bh * 0.5f);
    dl->AddRect(pmin, pmax, FadeColor(accent, 0.72f * fade), bh * 0.5f, 0, 1.3f);
    dl->AddCircleFilled(ImVec2(pmin.x + 13.0f, pmin.y + bh * 0.5f), 4.0f, FadeColor(accent, fade),
                        12);
    dl->AddText(fSmall, sz, ImVec2(pmin.x + 23.0f, pmin.y + (bh - sz) * 0.5f),
                FadeColor(kColTextPrimary, fade), toast.text.c_str());
}

}  // namespace

void ApplyUiTheme() {
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.WindowBorderSize = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;
}

void DrawOverlay(const GameState& gs, const SaveState& save, const Config& cfg,
                 const LevelInfo* level, ImTextureID mapTex, const StringTable& strings,
                 const UiFonts& fonts, const std::vector<LevelInfo>& siblings,
                 RoutePlannerState* planner, OverlayFeedback* feedback, const UiToast* toast,
                 const std::vector<WorldVehicleEntry>* worldVehicles,
                 const MapLogistics* precomputedLogi, int boardPage) {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (!dl) return;

    const bool haveLevel = level && level->loaded;
    const bool presetHidden = (cfg.hudPreset == 3);
    const bool showMinimap = !presetHidden && cfg.minimapEnabled;
    const bool showStatus = !presetHidden && cfg.hudPreset == 0 && cfg.showStatus;
    const bool showQuest = !presetHidden && cfg.hudPreset <= 1 && cfg.showQuestPanel;
    const bool showNearby = !presetHidden && cfg.hudPreset == 0 && cfg.showNearbyNeeds;

    if (!showMinimap && !showStatus && !showQuest && !showNearby && !cfg.showLogisticsBoard) {
        if (toast && toast->remainingSec > 0.0f) DrawToastPill(dl, *toast, cfg, fonts);
        return;
    }

    // Maintain planner state across level transitions and live mission completions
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
            if (!qid.empty() && save.finished.count(qid)) {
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

    // Export visible Quick Win keys + active pickup info for Alt+1..4 / Alt+N manual hotkeys
    // (no speed/proximity dwell auto-completion: pickups complete on live cargo or Alt+N).
    if (feedback) {
        feedback->quickWinKeys.clear();
        feedback->quickWinTitles.clear();
        feedback->activePickupKey.clear();
        feedback->activePickupZone.clear();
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

    const bool minimapDrawn = showMinimap && gs.valid && haveLevel && mapTex;
    if (minimapDrawn) {
        DrawMinimap(dl, gs, save, cfg, *level, mapTex, strings, logi, fonts);
    }

    const ImGuiIO& io = ImGui::GetIO();
    const float uiScale = std::clamp(io.DisplaySize.y / 1080.0f, 0.85f, 1.50f);
    const bool minimapLeft = minimapDrawn && (cfg.minimapCorner == 1 || cfg.minimapCorner == 3);
    const float panelX = minimapLeft
                             ? static_cast<float>(cfg.minimapSize) + cfg.minimapMargin + 14.0f * uiScale
                             : 18.0f * uiScale;
    const float panelWidth = 362.0f * uiScale;
    const float stackTop = std::max(20.0f * uiScale, cfg.topClearance);
    // Keep clear of SnowRunner's native bottom-left gear/damage/fuel cluster (~250px at 1080p).
    const float stackMaxY =
        std::max(stackTop + 260.0f * uiScale, io.DisplaySize.y - 250.0f * uiScale);
    float panelY = stackTop;

    // Tier 2 Stopped/Planning Drawer auto-expands after >=1.5s stationary (<3 km/h) when
    // unlocked, and collapses above 5 km/h or under Alt+L plan lock.
    static std::string s_tier2Level;
    static bool s_stoppedOpen = false;
    static float s_belowThreshSec = 0.0f;
    const float dt = std::clamp(io.DeltaTime, 0.0f, 0.25f);
    if (!haveLevel || level->id != s_tier2Level) {
        s_tier2Level = haveLevel ? level->id : std::string{};
        s_stoppedOpen = false;
        s_belowThreshSec = 0.0f;
    }
    if (!gs.valid || logi.route.locked || gs.speedKmh > 5.0f) {
        s_stoppedOpen = false;
        s_belowThreshSec = 0.0f;
    } else if (gs.speedKmh < 3.0f) {
        s_belowThreshSec += dt;
        if (s_belowThreshSec >= 1.5f) s_stoppedOpen = true;
    }
    const bool tier2Open =
        showNearby && haveLevel && gs.valid && !logi.route.locked && s_stoppedOpen;

    // Render left-hand floating HUD into channel 1 and place the smooth feathered
    // radial scrim dynamically beneath its exact vertical span in channel 0.
    ImDrawListSplitter splitter;
    splitter.Split(dl, 2);
    splitter.SetCurrentChannel(dl, 1);

    // When the minimap capsule is already showing speed + map name, skip duplicate
    // top-left telemetry unless the truck state is waiting/invalid.
    const bool needTopStatus =
        showStatus && (!minimapDrawn || (!cfg.showMinimapHud && !cfg.showInstruments) || !gs.valid);
    if (needTopStatus) {
        panelY = DrawTelemetryStrip(dl, panelX, panelY, panelWidth, gs, save, level, strings, logi,
                                    fonts);
    }
    if (showQuest) {
        if (haveLevel && gs.valid) {
            panelY = DrawHeroNextStepBar(dl, panelX, panelY, panelWidth, save, logi, fonts);
            panelY = DrawOffRouteBanner(dl, panelX, panelY, panelWidth, gs, save, cfg, logi, fonts);
        }
        panelY = DrawTrackedJobCard(dl, panelX, panelY, panelWidth, save, logi, fonts);
        if (haveLevel && gs.valid) {
            panelY = DrawRoutePlanCard(dl, panelX, panelY, panelWidth, save, logi, fonts, tier2Open);
        }
    }
    if (tier2Open && panelY + 48.0f < stackMaxY) {
        panelY = DrawNearbyPanel(dl, panelX, panelY, panelWidth, stackMaxY, save, logi, fonts);
    } else if (showQuest && panelY + 26.0f < stackMaxY &&
               (logi.onboardHold || logi.hasNearbyUpgrade)) {
        ImFont* fSmall = fonts.small ? fonts.small : (fonts.regular ? fonts.regular : ImGui::GetFont());
        const float szSmall = fSmall->FontSize > 0 ? fSmall->FontSize : 19.0f;
        const float lx = panelX + 6.0f;
        const float rx = panelX + panelWidth - 6.0f;
        if (panelY > stackTop + 8.0f) {
            DrawStealthDivider(dl, lx, rx, panelY);
            panelY += 8.0f;
        }
        if (logi.onboardHold && !logi.onboardSummary.empty()) {
            DrawIconCube(dl, ImVec2(lx + 6.5f, panelY + szSmall * 0.5f), 5.8f, kColEmerald);
            const std::string line = "CARGO: " + logi.onboardSummary;
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, panelY), kColEmerald,
                           FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
            panelY += szSmall + 6.0f;
        } else if (logi.hasNearbyUpgrade) {
            DrawShape(dl, ImVec2(lx + 6.5f, panelY + szSmall * 0.5f), 5.0f, kColFuelYellow,
                      MarkerShape::Star);
            const std::string line =
                "Upgrade nearby · " + FormatDist(logi.nearbyUpgradeDist, save.metricSystem);
            DrawShadowText(dl, fSmall, szSmall, ImVec2(lx + 18.0f, panelY), kColTextSecondary,
                           FitText(fSmall, szSmall, line, rx - (lx + 18.0f)).c_str());
            panelY += szSmall + 6.0f;
        }
    }

    const float stackH = panelY - stackTop;
    if (stackH > 4.0f) {
        splitter.SetCurrentChannel(dl, 0);
        const float scrimX = minimapLeft ? (panelX + panelWidth * 0.42f) : (panelX + 40.0f);
        const float scrimY = stackTop + stackH * 0.44f;
        const float radX = minimapLeft ? (panelWidth * 0.98f) : (panelWidth + 230.0f * uiScale);
        const float radY = std::max(260.0f * uiScale, stackH * 0.98f);
        DrawStealthScrim(dl, ImVec2(scrimX, scrimY), radX, radY,
                         static_cast<int>(218 * std::clamp(cfg.opacity, 0.35f, 1.0f)));
    }
    splitter.Merge(dl);

    if (cfg.showLogisticsBoard && haveLevel && gs.valid) {
        DrawLogisticsBoard(dl, *level, save, strings, logi, cfg, fonts, boardPage);
    }

    if (toast && toast->remainingSec > 0.0f) {
        DrawToastPill(dl, *toast, cfg, fonts);
    }
}

// SPDX-License-Identifier: MIT
// Pure C++20 HUD telemetry, smoothing, animation engines & explicit HudRuntimeState.
// Decoupled from core domain types (types.h) so HUD iterations never trigger full
// rebuilds of game/logistics/pathfinding translation units, and all HUD runtime state
// can be cleanly inspected, reset on DX11/save reload, and deterministically unit-tested.
#pragma once

#include "hud_motion.h"
#include "road_graph.h"
#include "types.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

// Frame-rate-independent exponential smoothing factor (identical response at 30, 60, 144, 240 FPS).
inline float ExpSmoothAlpha(float dtSec, float rateHz) noexcept {
    if (!std::isfinite(dtSec) || dtSec <= 0.0f || !std::isfinite(rateHz) || rateHz <= 0.0f) {
        return 1.0f;
    }
    const float clampedDt = std::min(dtSec, 0.25f);
    return std::clamp(1.0f - std::exp(-clampedDt * rateHz), 0.0f, 1.0f);
}

// Directional roll/pitch stability evaluation for the HUD tilt gauge.
// Predicts roll 0.40s ahead ONLY when angular velocity is worsening tilt (moving away
// from upright), avoiding false red flashes while counter-steering/winching back level,
// while catching fast side-slope tip-overs early and flagging steep nose/tail pitch hazards.
struct TiltStability {
    bool warn = false;
    bool danger = false;
    bool dynamicTipPredicted = false;
    bool pitchHazard = false;
    float predictedRollDeg = 0.0f;
};

inline TiltStability EvaluateTiltStability(float rollDeg, float rollRateDegPerSec,
                                           float pitchDeg) noexcept {
    TiltStability out;
    if (!std::isfinite(rollDeg)) rollDeg = 0.0f;
    if (!std::isfinite(rollRateDegPerSec)) rollRateDegPerSec = 0.0f;
    if (!std::isfinite(pitchDeg)) pitchDeg = 0.0f;
    constexpr float kLookaheadSec = 0.40f;
    const float absRoll = std::fabs(rollDeg);
    const float absPitch = std::fabs(pitchDeg);
    const float pred = rollDeg + rollRateDegPerSec * kLookaheadSec;
    out.predictedRollDeg = pred;
    const float absPred = std::fabs(pred);
    const bool worsening = (absPred > absRoll + 0.5f) &&
                           ((rollDeg * rollRateDegPerSec >= 0.0f) || absPred >= 25.0f);
    const bool staticRollDanger = absRoll >= 22.0f;
    const bool dynamicRollDanger =
        worsening && absPred >= 25.0f && std::fabs(rollRateDegPerSec) >= 12.0f;
    const bool pitchDanger = absPitch >= 30.0f;
    out.danger = staticRollDanger || dynamicRollDanger || pitchDanger;
    out.dynamicTipPredicted = dynamicRollDanger && !staticRollDanger;
    out.pitchHazard = pitchDanger || (!out.danger && absPitch >= 20.0f);
    if (!out.danger) {
        const bool staticRollWarn = absRoll >= 12.0f;
        const bool dynamicRollWarn =
            worsening && absPred >= 16.0f && std::fabs(rollRateDegPerSec) >= 10.0f;
        const bool pitchWarn = absPitch >= 20.0f;
        out.warn = staticRollWarn || dynamicRollWarn || pitchWarn;
    }
    return out;
}

// Smoothly attenuates a compass-tape cardinal label when an active primary pin
// (active route stop badge or dropped-cargo diamond) overlaps or nears its X coordinate.
inline float CompassLabelClearanceAlpha(float labelX, float pinX, float innerClearPx = 14.0f,
                                        float outerClearPx = 28.0f) noexcept {
    if (!std::isfinite(labelX) || !std::isfinite(pinX)) return 1.0f;
    const float dx = std::fabs(labelX - pinX);
    if (dx <= innerClearPx) return 0.0f;
    if (dx >= outerClearPx || outerClearPx <= innerClearPx) return 1.0f;
    const float t = (dx - innerClearPx) / (outerClearPx - innerClearPx);
    return t * t * (3.0f - 2.0f * t);
}

// --- Structured 4-Tier Minimap Icon Taxonomy & Zoom-Stable Sizing ---

enum class MinimapIconCategory : uint8_t {
    Ambient = 0,    // Tier 1: Unfocused dropoffs, inactive objectives, garage exits
    Logistics = 1,  // Tier 2A: Warehouses, craft yards, watchtowers, upgrades
    Service = 2,    // Tier 2B: Essential rig support — Fuel, Garage, Trailer Store, Gateway
    Mission = 3,    // Tier 3: Road blockers, open mission pins, quick-wins, loose crates, waypoints
    ActiveNav = 4,  // Tier 4: Active route numbered stops, spilled cargo beacon, urgent low-fuel
};

enum class MinimapZoneGlyph : uint8_t {
    None = 0,
    Fuel,
    Garage,
    TrailerStore,
    Gateway,
    Warehouse,
    CraftYard,
    Watchtower,
    Upgrade,
    Dropoff,
    Objective,
    GarageExit,
};

struct ClassifiedZoneIcon {
    MinimapIconCategory category = MinimapIconCategory::Ambient;
    MinimapZoneGlyph glyph = MinimapZoneGlyph::None;
    const char* shortTag = "";
    bool visible = false;
};

// Deterministically classifies a world Zone into one of the structured minimap categories
// with priority order: Essential Services > Cargo & Exploration > Ambient World Zones.
inline ClassifiedZoneIcon ClassifyZoneIcon(const Zone& z, const Config& cfg) noexcept {
    auto hasBit = [&](uint32_t bit, const char* name) -> bool {
        if (z.typeMask) return (z.typeMask & bit) != 0;
        for (const std::string& t : z.types) {
            if (t == name) return true;
        }
        return false;
    };
    if ((hasBit(kZoneBitFuel, "fuel") || hasBit(kZoneBitRefuel, "refuel")) && cfg.showFuel) {
        return {MinimapIconCategory::Service, MinimapZoneGlyph::Fuel, "Fuel", true};
    }
    if (hasBit(kZoneBitGarage, "garage") && cfg.showGarage) {
        return {MinimapIconCategory::Service, MinimapZoneGlyph::Garage, "Garage", true};
    }
    if ((hasBit(kZoneBitGateway, "gateway") || hasBit(kZoneBitGatewayWinch, "gateway_winch")) &&
        cfg.showGateway) {
        return {MinimapIconCategory::Service, MinimapZoneGlyph::Gateway, "Gateway", true};
    }
    if (hasBit(kZoneBitTrailer, "trailer") && cfg.showTrailer) {
        return {MinimapIconCategory::Service, MinimapZoneGlyph::TrailerStore, "Trailers", true};
    }
    if (!z.crafts.empty() && cfg.showPickup) {
        return {MinimapIconCategory::Logistics, MinimapZoneGlyph::CraftYard, "Craft", true};
    }
    if ((hasBit(kZoneBitPickup, "pickup") || hasBit(kZoneBitPickupManual, "pickup_manual") ||
         !z.loads.empty()) &&
        cfg.showPickup) {
        return {MinimapIconCategory::Logistics, MinimapZoneGlyph::Warehouse, "Warehouse", true};
    }
    if (hasBit(kZoneBitWatchpoint, "watchpoint") && cfg.showWatchpoint) {
        return {MinimapIconCategory::Logistics, MinimapZoneGlyph::Watchtower, "Watchtower", true};
    }
    if (hasBit(kZoneBitUpgrade, "upgrade") && cfg.showUpgrade) {
        return {MinimapIconCategory::Logistics, MinimapZoneGlyph::Upgrade, "Upgrade", true};
    }
    if (hasBit(kZoneBitDropoff, "dropoff") && cfg.showDropoff) {
        return {MinimapIconCategory::Ambient, MinimapZoneGlyph::Dropoff, "", true};
    }
    if ((hasBit(kZoneBitObjective, "objective") ||
         hasBit(kZoneBitObjectiveCargo, "objective_cargo")) &&
        cfg.showDropoff) {
        return {MinimapIconCategory::Ambient, MinimapZoneGlyph::Objective, "", true};
    }
    if (hasBit(kZoneBitGarageExit, "garage_exit") && cfg.showGarage) {
        return {MinimapIconCategory::Ambient, MinimapZoneGlyph::GarageExit, "", true};
    }
    return {};
}

// Zoom-stable screen-pixel icon radius per category.
// Deliberately independent of continuous effZoomMeters and distance-from-truck so icons
// NEVER wobble or shrink unpredictably while driving or using auto-zoom / manual +/- zoom.
inline float MinimapIconRadiusPx(MinimapIconCategory cat, int zoomStep,
                                 float markerScale) noexcept {
    const float ms = std::clamp(std::isfinite(markerScale) ? markerScale : 1.0f, 0.65f, 1.80f);
    const float stepMul = (zoomStep >= 2) ? 0.88f : 1.0f;
    float base = 4.2f;
    switch (cat) {
        case MinimapIconCategory::Ambient:   base = 4.2f; break;
        case MinimapIconCategory::Logistics: base = 7.0f; break;
        case MinimapIconCategory::Service:   base = 7.6f; break;
        case MinimapIconCategory::Mission:   base = 7.2f; break;
        case MinimapIconCategory::ActiveNav: base = 9.8f; break;
    }
    return base * ms * stepMul;
}

// Gentle outer-rim edge opacity fade (last 18% of minimap radius) without changing icon size.
inline float MinimapRimEdgeAlpha(float distFromCam, float effZoomMeters, bool isFullMap) noexcept {
    if (isFullMap || !std::isfinite(distFromCam) || !std::isfinite(effZoomMeters) ||
        effZoomMeters <= 1.0f) {
        return 1.0f;
    }
    const float frac = distFromCam / effZoomMeters;
    if (frac <= 0.82f) return 1.0f;
    const float t = std::clamp((frac - 0.82f) / 0.24f, 0.0f, 1.0f);
    return 1.0f - 0.52f * t;
}

// Builds a concise "passing by" landmark micro-label without repeating words already in zoneName.
inline std::string FormatPassByLandmarkLabel(const char* shortTag,
                                             const std::string& zoneName) {
    if (!shortTag || !*shortTag) return zoneName;
    if (zoneName.empty()) return std::string(shortTag);
    std::string loTag(shortTag);
    std::string loName(zoneName);
    for (char& ch : loTag) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    for (char& ch : loName) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    if (loName.find(loTag) != std::string::npos) return zoneName;
    if (loTag == "fuel" && loName.find("gas") != std::string::npos) return zoneName;
    if (loTag == "trailers" && loName.find("trailer") != std::string::npos) return zoneName;
    if (loTag == "gateway" &&
        (loName.find("tunnel") != std::string::npos || loName.find("portal") != std::string::npos)) {
        return zoneName;
    }
    return std::string(shortTag) + " · " + zoneName;
}

// Formats a Windows Virtual-Key code (from VXNQRQoL.ini) into a crisp keycap label
// so the in-game F12 Legend & Controls tab always reflects custom player keybinds.
inline std::string FormatVirtualKeyName(int vk) {
    if (vk <= 0) return "UNBOUND";
    if (vk >= 0x70 && vk <= 0x87) {
        return "F" + std::to_string(vk - 0x70 + 1);
    }
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) {
        return std::string(1, static_cast<char>(vk));
    }
    switch (vk) {
        case 0x08: return "BKSP";
        case 0x09: return "TAB";
        case 0x0D: return "ENTER";
        case 0x1B: return "ESC";
        case 0x20: return "SPACE";
        case 0x21: return "PGUP";
        case 0x22: return "PGDN";
        case 0x23: return "END";
        case 0x24: return "HOME";
        case 0x25: return "LEFT";
        case 0x26: return "UP";
        case 0x27: return "RIGHT";
        case 0x28: return "DOWN";
        case 0x2D: return "INS";
        case 0x2E: return "DEL";
        case 0x6A: return "NUM*";
        case 0x6B: return "NUM+";
        case 0x6D: return "NUM-";
        case 0x6F: return "NUM/";
        case 0xBA: return ";";
        case 0xBB: return "+";
        case 0xBC: return ",";
        case 0xBD: return "-";
        case 0xBE: return ".";
        case 0xBF: return "/";
        case 0xC0: return "`";
        case 0xDB: return "[";
        case 0xDC: return "\\";
        case 0xDD: return "]";
        case 0xDE: return "'";
        default: break;
    }
    char buf[16];
    std::snprintf(buf, sizeof(buf), "0x%02X", vk & 0xFF);
    return std::string(buf);
}

inline std::string FormatAltChordName(int vk) {
    if (vk <= 0) return "UNBOUND";
    return "ALT+" + FormatVirtualKeyName(vk);
}

// Smooth entrance slide + exit fade envelope + progress hairline for HUD confirmation toasts.
struct ToastVisual {
    float alpha = 0.0f;
    float offsetY = 0.0f;
    float progressFrac = 0.0f;
    float sheenT = 1.0f;
};

inline ToastVisual EvaluateToastVisual(float remainingSec, float totalDurationSec) noexcept {
    if (!std::isfinite(remainingSec) || remainingSec <= 0.0f) return {};
    const float total =
        (std::isfinite(totalDurationSec) && totalDurationSec > 0.25f) ? totalDurationSec : 2.4f;
    const float elapsed = std::max(0.0f, total - remainingSec);
    const float enterT = std::clamp(elapsed / 0.18f, 0.0f, 1.0f);
    const float inv = 1.0f - enterT;
    const float enterEase = 1.0f - inv * inv * inv;
    const float exitEase = std::clamp(remainingSec / 0.50f, 0.0f, 1.0f);
    const float progressFrac = std::clamp(remainingSec / total, 0.0f, 1.0f);
    const float sheenT = std::clamp(elapsed / 0.36f, 0.0f, 1.0f);
    return ToastVisual{std::clamp(enterEase * exitEase, 0.0f, 1.0f), (1.0f - enterEase) * -8.0f,
                       progressFrac, sheenT};
}

// Clamps an F12 Dispatch Board page index safely into [0, max(0, totalPages - 1)].
inline int ClampBoardPage(int requestedPage, int totalPages) noexcept {
    const int maxIdx = std::max(0, totalPages - 1);
    return std::clamp(requestedPage, 0, maxIdx);
}

// Directional peripheral tip-over halo intensities (0..1) computed from live roll, roll rate,
// and pitch. Fires strictly on the tipping side and suppresses red flashes while recovering
// upright, giving instant peripheral cockpit feedback without blocking the center trail.
struct TipEdgeHalo {
    float leftAlpha = 0.0f;
    float rightAlpha = 0.0f;
    float pitchAlpha = 0.0f;
    bool danger = false;
    bool dynamicTip = false;
};

inline TipEdgeHalo ComputeTipEdgeHalo(float rollDeg, float rollRateDegPerSec,
                                      float pitchDeg) noexcept {
    TipEdgeHalo h;
    if (!std::isfinite(rollDeg)) rollDeg = 0.0f;
    if (!std::isfinite(rollRateDegPerSec)) rollRateDegPerSec = 0.0f;
    if (!std::isfinite(pitchDeg)) pitchDeg = 0.0f;

    const TiltStability st = EvaluateTiltStability(rollDeg, rollRateDegPerSec, pitchDeg);
    h.danger = st.danger;
    h.dynamicTip = st.dynamicTipPredicted;

    const float absRoll = std::fabs(rollDeg);
    const float absPred = std::fabs(st.predictedRollDeg);
    float rollIntensity = 0.0f;
    if (st.dynamicTipPredicted) {
        rollIntensity = std::clamp(0.55f + (absPred - 25.0f) * 0.04f, 0.55f, 0.95f);
    } else if (absRoll >= 22.0f) {
        rollIntensity = std::clamp(0.55f + (absRoll - 22.0f) * 0.035f, 0.55f, 0.95f);
    } else if (st.warn && absRoll >= 15.0f) {
        rollIntensity = std::clamp(0.14f + (absRoll - 15.0f) * 0.045f, 0.14f, 0.45f);
    }
    if (rollIntensity > 0.0f) {
        const float dirSign = (std::fabs(rollDeg) >= 2.0f) ? rollDeg : st.predictedRollDeg;
        if (dirSign < 0.0f) h.leftAlpha = rollIntensity;
        else if (dirSign > 0.0f) h.rightAlpha = rollIntensity;
    }

    const float absPitch = std::fabs(pitchDeg);
    if (absPitch >= 24.0f) {
        h.pitchAlpha = std::clamp(0.22f + (absPitch - 24.0f) * 0.055f, 0.22f, 0.85f);
    }
    return h;
}

// Fast-attack / smooth-release temporal filter for directional tip-over halos.
// Responds nearly instantaneously when tipping (tau=0.09s) while fading out smoothly (tau=0.34s)
// so brief rock/root bumps never strobe or flash harshly on the screen edges.
struct TipEdgeHaloSmoother {
    std::string levelId;
    float leftAlpha = 0.0f;
    float rightAlpha = 0.0f;
    float pitchAlpha = 0.0f;
    bool dangerHold = false;
    bool initialized = false;

    void Reset() { *this = TipEdgeHaloSmoother{}; }

    TipEdgeHalo Update(const std::string& curLevelId, const TipEdgeHalo& raw, float dtSec) {
        const float safeDt =
            (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.25f) : 0.0f;
        if (!initialized || curLevelId != levelId) {
            levelId = curLevelId;
            leftAlpha = raw.leftAlpha;
            rightAlpha = raw.rightAlpha;
            pitchAlpha = raw.pitchAlpha;
            dangerHold = raw.danger;
            initialized = true;
        } else if (safeDt <= 0.0f) {
            leftAlpha = raw.leftAlpha;
            rightAlpha = raw.rightAlpha;
            pitchAlpha = raw.pitchAlpha;
            dangerHold = raw.danger;
        } else {
            auto smoothChannel = [&](float& cur, float target) {
                const float tau = (target > cur) ? 0.09f : 0.34f;
                const float alpha = 1.0f - std::exp(-safeDt / tau);
                cur += (target - cur) * alpha;
                if (cur < 0.008f && target < 0.008f) cur = 0.0f;
            };
            smoothChannel(leftAlpha, raw.leftAlpha);
            smoothChannel(rightAlpha, raw.rightAlpha);
            smoothChannel(pitchAlpha, raw.pitchAlpha);
            if (raw.danger) {
                dangerHold = true;
            } else if (std::max({leftAlpha, rightAlpha, pitchAlpha}) < 0.12f) {
                dangerHold = false;
            }
        }
        TipEdgeHalo out;
        out.leftAlpha = std::clamp(leftAlpha, 0.0f, 1.0f);
        out.rightAlpha = std::clamp(rightAlpha, 0.0f, 1.0f);
        out.pitchAlpha = std::clamp(pitchAlpha, 0.0f, 1.0f);
        out.danger =
            dangerHold && (out.leftAlpha > 0.01f || out.rightAlpha > 0.01f || out.pitchAlpha > 0.01f);
        return out;
    }
};

// Smooth hauling ETA estimator for the top-center Co-Driver Cue.
// Tracks a rolling EMA of effective driving speed while moving (>= 1.5 km/h) and freezes
// cleanly during mud pauses or winching so ETA never explodes to absurd durations.
struct RouteEtaEstimator {
    std::string levelId;
    float emaKmh = 18.0f;
    bool seeded = false;

    void Reset() {
        levelId.clear();
        emaKmh = 18.0f;
        seeded = false;
    }

    void Update(const std::string& curLevelId, float speedKmh, float dtSec) {
        if (curLevelId != levelId) {
            levelId = curLevelId;
            emaKmh = 18.0f;
            seeded = false;
        }
        if (!std::isfinite(speedKmh) || !std::isfinite(dtSec) || dtSec <= 0.0f) return;
        const float clampedSpd = std::clamp(speedKmh, 0.0f, 110.0f);
        if (clampedSpd < 1.5f) return;  // hold last rolling haul pace while stopped/winching
        const float effSpd = std::max(4.5f, clampedSpd);
        if (!seeded) {
            emaKmh = 0.5f * 18.0f + 0.5f * effSpd;
            seeded = true;
            return;
        }
        const float clampedDt = std::min(dtSec, 0.25f);
        const float alpha = std::clamp(1.0f - std::exp(-clampedDt * 0.28f), 0.0f, 1.0f);
        emaKmh += (effSpd - emaKmh) * alpha;
    }

    float EstimateSeconds(float distMeters) const noexcept {
        if (!std::isfinite(distMeters) || distMeters < 15.0f) return 0.0f;
        const float mps = std::max(4.5f, emaKmh) * (1000.0f / 3600.0f);
        return std::clamp(distMeters / mps, 5.0f, 3600.0f);
    }

    // Surface-aware ETA: weights upcoming tarmac (1.0x), dirt/gravel (1.38x time),
    // and mud/off-road stretches (2.85x time) against the player's rolling haul pace.
    float EstimateSurfaceSeconds(float tarmacMeters, float dirtMeters,
                                 float mudMeters) const noexcept {
        const float t = (std::isfinite(tarmacMeters) && tarmacMeters > 0.0f) ? tarmacMeters : 0.0f;
        const float d = (std::isfinite(dirtMeters) && dirtMeters > 0.0f) ? dirtMeters : 0.0f;
        const float m = (std::isfinite(mudMeters) && mudMeters > 0.0f) ? mudMeters : 0.0f;
        const float rawTotal = t + d + m;
        if (rawTotal < 15.0f) return 0.0f;
        const float baseKmh = std::max(4.5f, emaKmh);
        const float alreadySlowBlend = std::clamp((baseKmh - 8.0f) / 14.0f, 0.0f, 1.0f);
        const float dirtWeight = 1.0f + 0.38f * alreadySlowBlend;
        const float mudWeight = 1.0f + 1.85f * alreadySlowBlend;
        const float effMeters = t + d * dirtWeight + m * mudWeight;
        const float mps = baseKmh * (1000.0f / 3600.0f);
        return std::clamp(effMeters / mps, 5.0f, 3600.0f);
    }

    static std::string FormatCompact(float seconds) {
        if (!std::isfinite(seconds) || seconds <= 0.0f) return {};
        if (seconds < 15.0f) return "<15s";
        const int total = static_cast<int>(std::lround(seconds));
        if (total < 60) {
            const int rounded = std::max(15, ((total + 2) / 5) * 5);
            return std::to_string(rounded) + "s";
        }
        const int mins = total / 60;
        const int secs = ((total % 60) / 10) * 10;
        if (mins >= 10 || secs == 0) return std::to_string(mins) + "m";
        return std::to_string(mins) + "m " + std::to_string(secs) + "s";
    }
};

enum class MilestoneKind {
    MissionComplete,
    CargoDelivered,
    WatchpointFound,
    UpgradeFound
};

struct MilestoneBanner {
    MilestoneKind kind = MilestoneKind::MissionComplete;
    std::string kicker;
    std::string headline;
    std::string subline;
    float durationSec = 4.4f;
    float elapsedSec = 0.0f;
};

struct SessionHaulStats {
    int missionsCompleted = 0;
    int cargoUnitsDelivered = 0;
    int watchpointsFound = 0;
    int upgradesFound = 0;
    float distanceDrivenMeters = 0.0f;
};

// Detects live save transitions (quest completion, cargo deliveries, watchpoints, upgrades)
// and queues cinematic celebration banners while maintaining live session haul stats.
// Silently primes on first valid frame and on save-slot switches to prevent stale banner spam.
struct MilestoneCelebrationTracker {
    bool primed = false;
    int lastSlot = -2;
    std::string lastLevelId;
    bool hasLastPos = false;
    Vec3 lastPos{};

    std::set<std::string> knownFinishedLower;
    std::unordered_map<std::string, int> knownCargoCur;  // lower(questId)|cargoId|zone -> cur
    std::set<std::string> knownWatchpointsLower;         // lower(map)|lower(zone)
    std::set<std::string> knownUpgradesLower;            // lower(map)|lower(zone)
    std::unordered_map<std::string, int> deliveredDeltaScratch;

    SessionHaulStats session;
    std::vector<MilestoneBanner> queue;

    void Reset() { *this = MilestoneCelebrationTracker{}; }

    const MilestoneBanner* ActiveBanner() const {
        return queue.empty() ? nullptr : &queue.front();
    }

    static std::string LowerKey(const std::string& s) {
        std::string out = s;
        for (char& ch : out) {
            ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        }
        return out;
    }

    void PushBanner(MilestoneBanner b) {
        if (queue.size() >= 6) return;
        queue.push_back(std::move(b));
    }

    void SnapshotBaseline(const SaveState& save) {
        knownFinishedLower.clear();
        for (const std::string& qid : save.finished) {
            if (!qid.empty()) knownFinishedLower.insert(LowerKey(qid));
        }
        knownCargoCur.clear();
        for (const ObjectiveState& o : save.active) {
            if (o.id.empty()) continue;
            const std::string qLow = LowerKey(o.id);
            for (const CargoNeed& cn : o.cargos) {
                if (cn.cargo.empty()) continue;
                const std::string key = qLow + "|" + cn.cargo + "|" + cn.zone + "|" +
                                        std::to_string(cn.actionId);
                knownCargoCur[key] = std::max(0, cn.cur);
            }
        }
        knownWatchpointsLower.clear();
        for (const auto& [mid, zset] : save.discoveredWatchpoints) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty()) knownWatchpointsLower.insert(mLow + "|" + LowerKey(zn));
            }
        }
        knownUpgradesLower.clear();
        for (const auto& [mid, zset] : save.collectedUpgrades) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty()) knownUpgradesLower.insert(mLow + "|" + LowerKey(zn));
            }
        }
    }

    void Update(const SaveState& save, const LevelInfo* level, const GameState& gs,
                const StringTable& strings, float dtSec, int wpDone = 0, int wpTotal = 0,
                int upgDone = 0, int upgTotal = 0) {
        const float dt = std::clamp(std::isfinite(dtSec) ? dtSec : 0.0f, 0.0f, 0.25f);
        if (!queue.empty()) {
            queue.front().elapsedSec += dt;
            if (queue.front().elapsedSec >= queue.front().durationSec) {
                queue.erase(queue.begin());
            }
        }

        const std::string curLvl = (level && level->loaded) ? level->id : std::string{};
        if (gs.valid && !curLvl.empty()) {
            if (curLvl != lastLevelId) {
                lastLevelId = curLvl;
                hasLastPos = true;
                lastPos = gs.position;
            } else if (hasLastPos) {
                const float dx = gs.position.x - lastPos.x;
                const float dz = gs.position.z - lastPos.z;
                const float step = std::sqrt(dx * dx + dz * dz);
                if (step > 0.05f && step < 40.0f) {
                    session.distanceDrivenMeters += step;
                }
                lastPos = gs.position;
            } else {
                hasLastPos = true;
                lastPos = gs.position;
            }
        } else {
            hasLastPos = false;
        }

        if (!save.valid) return;
        if (!primed || save.slotIndex != lastSlot) {
            primed = true;
            lastSlot = save.slotIndex;
            SnapshotBaseline(save);
            return;
        }

        // 1. Newly completed missions / contracts
        for (const std::string& qid : save.finished) {
            if (qid.empty()) continue;
            const std::string qLow = LowerKey(qid);
            if (!knownFinishedLower.insert(qLow).second) continue;
            ++session.missionsCompleted;
            const Quest* q = (level && level->loaded) ? level->FindQuest(qid) : nullptr;
            MilestoneBanner b;
            b.kind = MilestoneKind::MissionComplete;
            b.kicker = (q && q->kind == "contract") ? "CONTRACT COMPLETE" : "MISSION COMPLETE";
            b.headline = strings.QuestName(qid, q ? q->name : std::string{});
            if (q && (q->money > 0 || q->exp > 0)) {
                if (q->money > 0) b.subline += "$" + std::to_string(q->money);
                if (q->money > 0 && q->exp > 0) b.subline += "  ·  ";
                if (q->exp > 0) b.subline += "+" + std::to_string(q->exp) + " XP";
            } else {
                b.subline = "Objective cleared";
            }
            b.durationSec = 4.8f;
            PushBanner(std::move(b));
        }

        // 2. Newly delivered cargo units (reuses deliveredDeltaScratch to avoid per-frame allocs)
        deliveredDeltaScratch.clear();
        for (const ObjectiveState& o : save.active) {
            if (o.id.empty()) continue;
            const std::string qLow = LowerKey(o.id);
            for (const CargoNeed& cn : o.cargos) {
                if (cn.cargo.empty()) continue;
                const std::string key = qLow + "|" + cn.cargo + "|" + cn.zone + "|" +
                                        std::to_string(cn.actionId);
                const int curVal = std::max(0, cn.cur);
                auto it = knownCargoCur.find(key);
                if (it != knownCargoCur.end()) {
                    if (curVal > it->second) {
                        deliveredDeltaScratch[cn.cargo] += (curVal - it->second);
                    }
                    it->second = curVal;
                } else {
                    knownCargoCur[key] = curVal;
                    if (curVal > 0) deliveredDeltaScratch[cn.cargo] += curVal;
                }
            }
        }
        if (!deliveredDeltaScratch.empty()) {
            int totalDelta = 0;
            std::string desc;
            for (const auto& [cid, cnt] : deliveredDeltaScratch) {
                totalDelta += cnt;
                if (!desc.empty()) desc += " + ";
                desc += "+" + std::to_string(cnt) + " " + strings.CargoName(cid);
            }
            session.cargoUnitsDelivered += totalDelta;
            MilestoneBanner b;
            b.kind = MilestoneKind::CargoDelivered;
            b.kicker = "CARGO DELIVERED";
            b.headline = desc;
            b.subline = "Session total: " + std::to_string(session.cargoUnitsDelivered) +
                        " units hauled";
            b.durationSec = 3.6f;
            PushBanner(std::move(b));
        }

        // 3. Newly discovered watchpoints
        int newWps = 0;
        for (const auto& [mid, zset] : save.discoveredWatchpoints) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty() && knownWatchpointsLower.insert(mLow + "|" + LowerKey(zn)).second) {
                    ++newWps;
                }
            }
        }
        if (newWps > 0) {
            session.watchpointsFound += newWps;
            MilestoneBanner b;
            b.kind = MilestoneKind::WatchpointFound;
            b.kicker = "WATCHPOINT DISCOVERED";
            b.headline = (level && level->loaded) ? strings.LevelName(level->id) : "Sector Mapped";
            b.subline = (wpTotal > 0)
                            ? (std::to_string(wpDone) + " / " + std::to_string(wpTotal) +
                               " watchpoints")
                            : "Fog cleared";
            b.durationSec = 4.0f;
            PushBanner(std::move(b));
        }

        // 4. Newly collected upgrades
        int newUpgs = 0;
        std::string lastUpgZone;
        for (const auto& [mid, zset] : save.collectedUpgrades) {
            const std::string mLow = LowerKey(mid);
            for (const std::string& zn : zset) {
                if (!zn.empty() && knownUpgradesLower.insert(mLow + "|" + LowerKey(zn)).second) {
                    ++newUpgs;
                    lastUpgZone = zn;
                }
            }
        }
        if (newUpgs > 0) {
            session.upgradesFound += newUpgs;
            MilestoneBanner b;
            b.kind = MilestoneKind::UpgradeFound;
            b.kicker = "UPGRADE UNLOCKED";
            b.headline =
                lastUpgZone.empty() ? "Vehicle Upgrade Found" : strings.ZoneIdName(lastUpgZone);
            b.subline = (upgTotal > 0)
                            ? (std::to_string(upgDone) + " / " + std::to_string(upgTotal) +
                               " map upgrades")
                            : "Installed in garage";
            b.durationSec = 4.2f;
            PushBanner(std::move(b));
        }
    }
};

// Pure, unit-testable Speed- and Yard-Arrival-Adaptive Minimap Zoom controller.
// Active only in Cruising mode (zoomStep == 0). Smoothly widens zoom on fast roads so upcoming
// forks appear earlier, tightens zoom when creeping into yards/mud/arrivals, and immediately
// yields whenever the player taps manual zoom +/- keys (resuming on map switch or zoom cycle).
struct AdaptiveMinimapZoom {
    std::string levelId;
    int lastZoomStep = 0;
    float lastBaseZoom = 0.0f;
    float smoothSpeedKmh = 0.0f;
    float currentZoom = 180.0f;
    bool initialized = false;
    bool manualOverride = false;

    void Reset() { *this = AdaptiveMinimapZoom{}; }

    float Update(const std::string& curLevelId, int zoomStep, float baseZoomMeters, float speedKmh,
                 float activeStopDistMeters, float dtSec) {
        const float safeBase =
            (std::isfinite(baseZoomMeters) && baseZoomMeters >= 40.0f) ? baseZoomMeters : 180.0f;
        const float safeSpeed =
            (std::isfinite(speedKmh) && speedKmh > 0.0f) ? std::min(speedKmh, 120.0f) : 0.0f;
        const float safeDt =
            (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.25f) : 0.0f;

        const bool levelChanged = !initialized || (curLevelId != levelId);
        const bool stepChanged = initialized && (zoomStep != lastZoomStep);

        if (levelChanged) {
            levelId = curLevelId;
            lastZoomStep = zoomStep;
            lastBaseZoom = safeBase;
            smoothSpeedKmh = safeSpeed;
            currentZoom = safeBase;
            initialized = true;
            manualOverride = false;
        } else if (stepChanged) {
            lastZoomStep = zoomStep;
            lastBaseZoom = safeBase;
            if (zoomStep == 0) {
                manualOverride = false;
                currentZoom = safeBase;
            }
        } else if (std::fabs(safeBase - lastBaseZoom) > 0.5f) {
            lastBaseZoom = safeBase;
            manualOverride = true;
            currentZoom = safeBase;
        }

        if (zoomStep != 0 || manualOverride) {
            currentZoom = safeBase;
            return safeBase;
        }

        if (safeDt > 0.0f) {
            const float sAlpha = 1.0f - std::exp(-safeDt / 1.4f);
            smoothSpeedKmh += (safeSpeed - smoothSpeedKmh) * sAlpha;
        } else {
            smoothSpeedKmh = safeSpeed;
        }

        const float minZoom = std::clamp(safeBase * 0.72f, 95.0f, safeBase);
        const float crawlZoom = std::clamp(safeBase * 0.78f, 105.0f, safeBase);
        const float maxZoom = std::clamp(safeBase * 1.55f, safeBase, 340.0f);

        float targetZoom = safeBase;
        if (smoothSpeedKmh <= 10.0f) {
            targetZoom = crawlZoom;
        } else if (smoothSpeedKmh <= 20.0f) {
            const float t = (smoothSpeedKmh - 10.0f) / 10.0f;
            targetZoom = crawlZoom + (safeBase - crawlZoom) * t;
        } else {
            const float t = std::clamp((smoothSpeedKmh - 20.0f) / 24.0f, 0.0f, 1.0f);
            targetZoom = safeBase + (maxZoom - safeBase) * t;
        }

        if (std::isfinite(activeStopDistMeters) && activeStopDistMeters >= 0.0f &&
            activeStopDistMeters <= 75.0f && smoothSpeedKmh < 18.0f) {
            const float proxT = std::clamp(1.0f - activeStopDistMeters / 75.0f, 0.0f, 1.0f);
            const float yardTarget = safeBase + (minZoom - safeBase) * proxT;
            targetZoom = std::min(targetZoom, yardTarget);
        }

        if (safeDt <= 0.0f) {
            currentZoom = targetZoom;
        } else {
            const float tau = (targetZoom > currentZoom) ? 1.1f : 1.7f;
            const float zAlpha = 1.0f - std::exp(-safeDt / tau);
            currentZoom += (targetZoom - currentZoom) * zAlpha;
        }
        currentZoom = std::clamp(currentZoom, minZoom, maxZoom);
        return currentZoom;
    }
};

// Frame-rate-independent critically damped spring animator for minimap diameter transitions
// across Cruising (0) -> Regional (1) -> Full Map (2) zoom modes.
struct MinimapSizeAnimator {
    std::string levelId;
    float currentSize = 0.0f;
    hud_motion::SpringScalar spring;
    bool initialized = false;

    void Reset() { *this = MinimapSizeAnimator{}; }

    float Update(const std::string& curLevel, float targetSize, float dtSec) noexcept {
        const float clampedTarget =
            std::clamp(std::isfinite(targetSize) ? targetSize : 280.0f, 140.0f, 560.0f);
        if (!initialized || curLevel != levelId) {
            levelId = curLevel;
            spring.Snap(clampedTarget);
            currentSize = clampedTarget;
            initialized = true;
            return currentSize;
        }
        if (!std::isfinite(dtSec) || dtSec <= 0.001f) {
            spring.Snap(clampedTarget);
            currentSize = clampedTarget;
            return currentSize;
        }
        currentSize = spring.Step(clampedTarget, dtSec, 441.0f, 42.0f, 0.05f, 0.25f);
        return currentSize;
    }
};

struct LabelRect2D {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    bool Overlaps(const LabelRect2D& o) const noexcept {
        return x0 < o.x1 && x1 > o.x0 && y0 < o.y1 && y1 > o.y0;
    }
};

struct CircularLabelPlacement {
    bool ok = false;
    float x = 0.0f;
    float y = 0.0f;
};

// Smart circular minimap micro-label placement: tries above the anchor, then flips below the
// anchor (so upcoming stops straight ahead near the top rim never vanish), and finally tries a
// bounded inward chord nudge while strictly honoring the circular rim and collision boxes.
inline CircularLabelPlacement PlaceCircularLabelRect(float anchorX, float anchorY, float bw,
                                                     float bh, float centerX, float centerY,
                                                     float rLim,
                                                     const std::vector<LabelRect2D>& placed) {
    if (rLim <= 8.0f || bw <= 0.0f || bh <= 0.0f) return {};
    const float aboveY = anchorY - 12.0f - bh;
    const float belowY = anchorY + 12.0f;
    const float inwardY = (anchorY < centerY)
                              ? std::min(centerY - rLim + 2.0f, anchorY + 24.0f)
                              : std::max(centerY + rLim - bh - 2.0f, anchorY - 24.0f - bh);
    const float candYs[3] = {aboveY, belowY, inwardY};
    for (int ci = 0; ci < 3; ++ci) {
        const float cy = candYs[ci];
        if (ci == 2 && std::fabs((cy + bh * 0.5f) - anchorY) > 40.0f + bh) continue;
        const float dyTop = cy - centerY;
        const float dyBot = cy + bh - centerY;
        const float maxDy = std::max(std::fabs(dyTop), std::fabs(dyBot));
        if (maxDy >= rLim) continue;
        const float maxDx = std::sqrt(rLim * rLim - maxDy * maxDy);
        if (bw > maxDx * 2.0f) continue;
        const float cx = std::clamp(anchorX - bw * 0.5f, centerX - maxDx, centerX + maxDx - bw);
        const LabelRect2D padded{cx - 2.0f, cy - 2.0f, cx + bw + 2.0f, cy + bh + 2.0f};
        bool clash = false;
        for (const LabelRect2D& pr : placed) {
            if (padded.Overlaps(pr)) {
                clash = true;
                break;
            }
        }
        if (!clash) return CircularLabelPlacement{true, cx, cy};
    }
    return {};
}

// Lightweight spatial/key cache for RouteSurfaceProfile so 60-240 Hz HUD frames do not
// re-sample the .rnav grid every frame while the truck moves < 8m along the same stop leg.
struct SurfaceProfileCache {
    static constexpr float kRecomputeMoveMeters = 8.0f;

    std::string levelId;
    std::string stopKey;
    size_t pointCount = 0;
    uint64_t activeBlockerMask = 0;
    uint64_t builtBlockerMask = 0;
    float lastX = 0.0f;
    float lastZ = 0.0f;
    bool valid = false;
    RouteSurfaceProfile profile{};
    uint64_t hits = 0;
    uint64_t recomputes = 0;

    void Reset() { *this = SurfaceProfileCache{}; }

    bool IsCacheFresh(const std::string& curLevel, const std::string& curStopKey,
                      size_t curPointCount, uint64_t curActiveMask, uint64_t curBuiltMask,
                      float px, float pz) const noexcept {
        if (!valid) return false;
        if (curLevel != levelId || curStopKey != stopKey || curPointCount != pointCount ||
            curActiveMask != activeBlockerMask || curBuiltMask != builtBlockerMask) {
            return false;
        }
        return std::hypot(px - lastX, pz - lastZ) < kRecomputeMoveMeters;
    }

    template <typename Fn>
    const RouteSurfaceProfile& GetOrCompute(const std::string& curLevel,
                                            const std::string& curStopKey, size_t curPointCount,
                                            uint64_t curActiveMask, uint64_t curBuiltMask,
                                            float px, float pz, Fn&& computeFn) {
        if (IsCacheFresh(curLevel, curStopKey, curPointCount, curActiveMask, curBuiltMask, px,
                         pz)) {
            ++hits;
            return profile;
        }
        levelId = curLevel;
        stopKey = curStopKey;
        pointCount = curPointCount;
        activeBlockerMask = curActiveMask;
        builtBlockerMask = curBuiltMask;
        lastX = px;
        lastZ = pz;
        profile = computeFn();
        valid = true;
        ++recomputes;
        return profile;
    }
};

// --- Terrain-Memory Breadcrumb Trail (Speed & Camber-Tilt Heat Trail) ---

enum class BreadcrumbHazard : uint8_t {
    Clean = 0,      // Smooth roll & normal pace
    SlowMud = 1,    // Bogged down (< 8.5 km/h while progressing)
    SteepTilt = 2,  // Recorded camber roll >= 15 deg along this segment
};

inline BreadcrumbHazard ClassifyBreadcrumbHazard(float minSpeedKmh, float maxAbsRollDeg) noexcept {
    if (std::isfinite(maxAbsRollDeg) && maxAbsRollDeg >= 15.0f) {
        return BreadcrumbHazard::SteepTilt;
    }
    if (std::isfinite(minSpeedKmh) && minSpeedKmh < 8.5f) {
        return BreadcrumbHazard::SlowMud;
    }
    return BreadcrumbHazard::Clean;
}

struct BreadcrumbSample {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float minSpeedKmh = 20.0f;
    float maxAbsRollDeg = 0.0f;
    BreadcrumbHazard hazard = BreadcrumbHazard::Clean;
};

// Records a 160-point terrain-memory breadcrumb trail behind the truck.
// Accumulates peak camber roll and lowest moving speed BETWEEN 10m drops so brief tip-over
// ruts or mud bogs mid-segment are remembered accurately on return hauls.
struct TerrainBreadcrumbTrail {
    static constexpr size_t kMaxSamples = 160;
    static constexpr float kDropSpacingMeters = 10.0f;
    static constexpr float kTeleportResetMeters = 120.0f;

    std::string levelId;
    std::vector<BreadcrumbSample> samples;
    float pendingMinSpeedKmh = 999.0f;
    float pendingMaxAbsRollDeg = 0.0f;
    bool hasPendingMovingSpeed = false;

    void Reset() {
        levelId.clear();
        samples.clear();
        pendingMinSpeedKmh = 999.0f;
        pendingMaxAbsRollDeg = 0.0f;
        hasPendingMovingSpeed = false;
    }

    void ClearPending() {
        pendingMinSpeedKmh = 999.0f;
        pendingMaxAbsRollDeg = 0.0f;
        hasPendingMovingSpeed = false;
    }

    void Update(const std::string& curLevelId, const GameState& gs) {
        if (curLevelId != levelId) {
            levelId = curLevelId;
            samples.clear();
            ClearPending();
        }
        if (!gs.valid) return;

        const float absRoll = std::isfinite(gs.rollDeg) ? std::fabs(gs.rollDeg) : 0.0f;
        const float spd = std::isfinite(gs.speedKmh) ? std::max(0.0f, gs.speedKmh) : 0.0f;

        if (!samples.empty()) {
            const BreadcrumbSample& last = samples.back();
            const float d = std::hypot(gs.position.x - last.x, gs.position.z - last.z);
            if (d >= kTeleportResetMeters) {
                samples.clear();
                ClearPending();
            } else {
                pendingMaxAbsRollDeg = std::max(pendingMaxAbsRollDeg, absRoll);
                if (spd >= 1.0f) {
                    pendingMinSpeedKmh = std::min(pendingMinSpeedKmh, spd);
                    hasPendingMovingSpeed = true;
                }
                if (d < kDropSpacingMeters) {
                    return;
                }
            }
        }

        const float recRoll = std::max(pendingMaxAbsRollDeg, absRoll);
        const float recSpeed =
            hasPendingMovingSpeed ? pendingMinSpeedKmh : (spd >= 1.0f ? spd : 20.0f);

        BreadcrumbSample s;
        s.x = gs.position.x;
        s.y = gs.position.y;
        s.z = gs.position.z;
        s.minSpeedKmh = recSpeed;
        s.maxAbsRollDeg = recRoll;
        s.hazard = samples.empty() ? BreadcrumbHazard::Clean
                                   : ClassifyBreadcrumbHazard(recSpeed, recRoll);
        samples.push_back(s);
        if (samples.size() > kMaxSamples) {
            samples.erase(samples.begin());
        }
        ClearPending();
    }
};

// --- Spilled / Dropped Cargo Detector ---

struct DroppedCargoAlert {
    bool active = false;
    std::string cargoId;
    std::string cargoName;
    int lostCount = 0;
    float worldX = 0.0f;
    float worldZ = 0.0f;
    bool hasExactWorldPos = false;
    float distMeters = 0.0f;
    float relAngleRad = 0.0f;
    float ageSec = 0.0f;
};

// Watches live carried cargo transitions to detect when cargo tips off the truck/trailer
// mid-haul (outside dropoff zones) and guides the driver right back to the spilled crate.
struct CargoLossDetector {
    static constexpr float kTeleportIgnoreMeters = 80.0f;
    static constexpr float kWorldCrateMatchRadius = 145.0f;
    static constexpr float kAutoDismissDistMeters = 260.0f;
    static constexpr float kAutoDismissAgeSec = 90.0f;
    static constexpr float kLooseCarryQualifySec = 4.0f;
    static constexpr float kLooseCloseLoadMeters = 6.5f;
    static constexpr float kLooseCloseLoadMaxKmh = 12.0f;

    bool primed = false;
    int lastSlot = -2;
    std::string lastLevelId;
    bool hasLastPos = false;
    Vec3 lastPos{};
    std::unordered_map<std::string, int> lastCarriedTotals;  // cargoId -> qualified packed + loose
    std::unordered_map<std::string, int> curCarriedScratch;  // reused across frames (0 malloc)
    std::unordered_map<std::string, float> looseDwellSec;    // continuous time loose crate stayed near truck
    std::unordered_map<std::string, bool> looseQualified;    // true once loose crate proved to be riding on rig
    int lastTotalDeliveredCur = 0;
    DroppedCargoAlert alert;

    void Reset() { *this = CargoLossDetector{}; }

    static int SumDeliveredProgress(const SaveState& save) {
        int sum = 0;
        for (const ObjectiveState& obj : save.active) {
            for (const CargoNeed& cn : obj.cargos) {
                sum += std::max(0, cn.cur);
            }
        }
        return sum;
    }

    void FillQualifiedCarriedSnapshot(const SaveState& save, float speedKmh, float dtSec,
                                      std::unordered_map<std::string, int>& out) {
        out.clear();
        const float spd = std::isfinite(speedKmh) ? std::max(0.0f, speedKmh) : 0.0f;
        for (const auto& [cid, cc] : save.carriedCargos) {
            const int packed = std::max(0, cc.packedCount);
            const int loose = std::max(0, cc.looseCount);
            int qualifiedLoose = 0;
            if (loose > 0) {
                float& dwell = looseDwellSec[cid];
                dwell += dtSec;
                bool& qual = looseQualified[cid];
                // Loose cargo is proven to be riding on the truck if:
                //  - We already have packed cargo of this type (or previously qualified it), OR
                //  - It is right on/next to the bed (<= 6.5m) while slow/loading (< 12 km/h), OR
                //  - It stayed continuously within detection radius for >= 4.0s (not a roadside pass-by).
                if (packed > 0 ||
                    (cc.minDistMeters <= kLooseCloseLoadMeters && spd < kLooseCloseLoadMaxKmh) ||
                    dwell >= kLooseCarryQualifySec) {
                    qual = true;
                }
                if (qual) qualifiedLoose = loose;
            } else {
                looseDwellSec.erase(cid);
                if (packed == 0) {
                    looseQualified.erase(cid);
                } else {
                    // Packed cargo stays qualified if it unpacks/tips off the bed on the next tick.
                    looseQualified[cid] = true;
                }
            }
            const int tot = packed + qualifiedLoose;
            if (tot > 0) out[cid] = tot;
        }
        // Prune dwell entries for cargos no longer present near the truck.
        for (auto it = looseDwellSec.begin(); it != looseDwellSec.end();) {
            const auto cit = save.carriedCargos.find(it->first);
            if (cit == save.carriedCargos.end() || cit->second.looseCount <= 0) {
                if (cit == save.carriedCargos.end() || cit->second.packedCount <= 0) {
                    looseQualified.erase(it->first);
                }
                it = looseDwellSec.erase(it);
            } else {
                ++it;
            }
        }
    }

    static float ComputeRelAngleRad(const GameState& gs, float targetX, float targetZ) {
        const float dx = targetX - gs.position.x;
        const float dz = targetZ - gs.position.z;
        const float flen = std::hypot(gs.forward.x, gs.forward.z);
        if (flen < 1e-4f || std::hypot(dx, dz) < 1e-3f) return 0.0f;
        const float fx = gs.forward.x / flen;
        const float fz = gs.forward.z / flen;
        const float rx = -fz;
        const float rz = fx;
        const float fwdComp = dx * fx + dz * fz;
        const float rightComp = dx * rx + dz * rz;
        return std::atan2(rightComp, fwdComp);
    }

    void Update(const std::string& curLevelId, const GameState& gs, const SaveState& save,
                const StringTable& strings, bool nearDropoffZone, float dtSec) {
        const float safeDt =
            (std::isfinite(dtSec) && dtSec > 0.0f) ? std::min(dtSec, 0.25f) : 0.0f;

        if (!gs.valid || !save.valid || curLevelId.empty()) {
            return;
        }

        const int curDelivered = SumDeliveredProgress(save);

        if (!primed || curLevelId != lastLevelId || save.slotIndex != lastSlot) {
            primed = true;
            lastLevelId = curLevelId;
            lastSlot = save.slotIndex;
            lastPos = gs.position;
            hasLastPos = true;
            looseDwellSec.clear();
            looseQualified.clear();
            FillQualifiedCarriedSnapshot(save, gs.speedKmh, safeDt, curCarriedScratch);
            lastCarriedTotals = curCarriedScratch;
            lastTotalDeliveredCur = curDelivered;
            alert = DroppedCargoAlert{};
            return;
        }

        FillQualifiedCarriedSnapshot(save, gs.speedKmh, safeDt, curCarriedScratch);

        const float jumpDist =
            hasLastPos ? std::hypot(gs.position.x - lastPos.x, gs.position.z - lastPos.z) : 0.0f;
        const bool teleported = (jumpDist >= kTeleportIgnoreMeters);
        const bool deliveredIncreased = (curDelivered > lastTotalDeliveredCur);

        if (teleported) {
            alert = DroppedCargoAlert{};
            looseDwellSec.clear();
            looseQualified.clear();
        } else if (!nearDropoffZone && !deliveredIncreased) {
            std::string lostId;
            int lostDelta = 0;
            for (const auto& [cid, prevCnt] : lastCarriedTotals) {
                const auto it = curCarriedScratch.find(cid);
                const int nowCnt = (it == curCarriedScratch.end()) ? 0 : it->second;
                if (nowCnt < prevCnt) {
                    const int delta = prevCnt - nowCnt;
                    if (delta > lostDelta) {
                        lostDelta = delta;
                        lostId = cid;
                    }
                }
            }

            if (!lostId.empty()) {
                bool foundWorld = false;
                float bestX = lastPos.x;
                float bestZ = lastPos.z;
                float bestD = kWorldCrateMatchRadius;
                if (save.worldCargoPositionsValid) {
                    if (const auto wIt = save.worldCargoPositions.find(lostId);
                        wIt != save.worldCargoPositions.end()) {
                        for (const Vec3& wp : wIt->second) {
                            const float d = std::hypot(wp.x - gs.position.x, wp.z - gs.position.z);
                            if (d < bestD) {
                                bestD = d;
                                bestX = wp.x;
                                bestZ = wp.z;
                                foundWorld = true;
                            }
                        }
                    }
                }
                const bool likelySpill =
                    foundWorld || gs.speedKmh >= 3.0f ||
                    (std::isfinite(gs.rollDeg) && std::fabs(gs.rollDeg) >= 12.0f);
                if (likelySpill) {
                    const bool sameActive = alert.active && alert.cargoId == lostId;
                    alert.active = true;
                    alert.cargoId = lostId;
                    alert.cargoName = strings.CargoName(lostId);
                    alert.lostCount = sameActive ? (alert.lostCount + lostDelta) : lostDelta;
                    alert.worldX = bestX;
                    alert.worldZ = bestZ;
                    alert.hasExactWorldPos = foundWorld;
                    alert.ageSec = 0.0f;
                }
            }
        }

        if (alert.active) {
            alert.ageSec += safeDt;

            const int prevCnt = lastCarriedTotals.count(alert.cargoId)
                                    ? lastCarriedTotals[alert.cargoId]
                                    : 0;
            const int nowCnt =
                curCarriedScratch.count(alert.cargoId) ? curCarriedScratch.at(alert.cargoId) : 0;
            if (nowCnt > prevCnt) {
                alert.lostCount = std::max(0, alert.lostCount - (nowCnt - prevCnt));
                if (alert.lostCount <= 0) {
                    alert = DroppedCargoAlert{};
                }
            }
        }

        if (alert.active) {
            if (save.worldCargoPositionsValid) {
                if (const auto wIt = save.worldCargoPositions.find(alert.cargoId);
                    wIt != save.worldCargoPositions.end()) {
                    float bestD = 35.0f;
                    for (const Vec3& wp : wIt->second) {
                        const float d = std::hypot(wp.x - alert.worldX, wp.z - alert.worldZ);
                        if (d < bestD) {
                            bestD = d;
                            alert.worldX = wp.x;
                            alert.worldZ = wp.z;
                            alert.hasExactWorldPos = true;
                        }
                    }
                }
            }
            alert.distMeters =
                std::hypot(alert.worldX - gs.position.x, alert.worldZ - gs.position.z);
            alert.relAngleRad = ComputeRelAngleRad(gs, alert.worldX, alert.worldZ);
            if (alert.distMeters > kAutoDismissDistMeters || alert.ageSec >= kAutoDismissAgeSec) {
                alert = DroppedCargoAlert{};
            }
        }

        lastPos = gs.position;
        hasLastPos = true;
        lastCarriedTotals = curCarriedScratch;
        lastTotalDeliveredCur = curDelivered;
    }
};

// --- Unified Explicit HUD Runtime State (replaces all hidden static/thread_local UI state) ---

struct HudPolylineSegScratch {
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float len = 0.0f;
    uint32_t segCol = 0;
    float widthBoost = 0.0f;
};

struct HudMapVertScratch {
    float x = 0.0f;
    float y = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

struct HudZoneDrawScratch {
    size_t zoneIdx = 0;
    float px = 0.0f;
    float py = 0.0f;
    float distFromCam = 0.0f;
    float alpha = 1.0f;
    MinimapIconCategory category = MinimapIconCategory::Ambient;
    MinimapZoneGlyph glyph = MinimapZoneGlyph::None;
    const char* shortTag = "";
    bool hasGiver = false;
    bool giverIsContract = false;
    bool isTrackedZone = false;
};

struct HudRuntimeState {
    struct MinimapState {
        MinimapSizeAnimator sizeAnim;
        AdaptiveMinimapZoom adaptiveZoom;
        TerrainBreadcrumbTrail trail;
        std::string lastLevelId;
        bool lastRotate = true;
        int lastZoomStep = 0;
        float lastValidRotAng = 3.14159265358979323846f;
        float smoothAng = 0.0f;
        bool haveSmooth = false;

        std::string bezelLevel;
        float smoothRoll = 0.0f;
        float smoothPitch = 0.0f;
        float smoothFuelFrac = 1.0f;
        hud_motion::SpringScalar rollSpring;
        hud_motion::SpringScalar pitchSpring;
        hud_motion::SpringScalar fuelSpring;
        bool bezelInit = false;

        std::string routeRevealKey;
        float routeRevealSec = 10.0f;
        hud_motion::OdometerState speedOdo;
    } minimap;

    struct CompassState {
        std::string compassLevel;
        float smoothNorthRad = 0.0f;
        bool compassInit = false;

        RouteEtaEstimator eta;
        std::string lastStopKey;
        std::string pillLevel;
        float stopPulse = 0.0f;
        float pillW = 0.0f;
        hud_motion::OlaScalar pillWidthOla;
        hud_motion::OdometerState distOdo;
        std::string curVerbStr;
        std::string curZoneStr;
        std::string prevVerbStr;
        std::string prevZoneStr;
        float stopSwapSec = 1.0f;

        float smoothArrowRad = 0.0f;
        std::string arrowStopKey;
    } compass;

    struct CargoBayState {
        float bayAlpha = 0.0f;
        std::string bayLevel;
        float bayW = 0.0f;
        hud_motion::OlaScalar bayWidthOla;
        int lastCarriedUnits = -1;
        float loadPulseSec = 1.0f;
        std::unordered_map<std::string, float> ringAnim;
    } cargoBay;

    struct DrawerState {
        std::string tier2Level;
        bool stoppedOpen = false;
        bool manualPeek = false;  // opened via Home/gamepad; stays open at speed until closed
        float belowThreshSec = 0.0f;
        float drawerAnim = 0.0f;
        float drawerOpenSec = 0.0f;
        hud_motion::SpringScalar drawerSpring;
    } drawer;

    struct BoardState {
        bool wasOpen = false;
        hud_motion::SpringScalar openSpring;
        int lastTab = -1;
        float tabElapsedSec = 1.0f;
        hud_motion::SpringScalar tabPillX;
        hud_motion::SpringScalar tabPillW;
        bool tabPillInit = false;
    } board;

    struct ToastStackState {
        std::string activeText;
        uint32_t activeAccent = 0;
        float lastRemaining = 0.0f;
        std::string ghostText;
        uint32_t ghostAccent = 0;
        float ghostFadeSec = 0.0f;
    } toastStack;

    MilestoneCelebrationTracker milestones;
    TipEdgeHaloSmoother haloSmoother;
    CargoLossDetector cargoLoss;
    SurfaceProfileCache surfCache;

    // Per-frame reusable scratch buffers (eliminates hot-path heap allocs in 60-240 Hz HUD frames)
    struct FrameScratch {
        std::vector<Vec2> trimmedLeg;
        std::vector<HudPolylineSegScratch> clippedSegs;
        std::vector<DashInterval> dashSegs;
        std::vector<HudMapVertScratch> mapPolyA;
        std::vector<HudMapVertScratch> mapPolyB;
        std::vector<LabelRect2D> placedLabels;
        std::vector<HudZoneDrawScratch> visibleZones;
        std::vector<size_t> activeCargoRowIdx;
        std::vector<size_t> pendingStopIdx;
    } scratch;

    void Reset() {
        minimap = MinimapState{};
        compass = CompassState{};
        cargoBay = CargoBayState{};
        drawer = DrawerState{};
        board = BoardState{};
        toastStack = ToastStackState{};
        milestones.Reset();
        haloSmoother.Reset();
        cargoLoss.Reset();
        surfCache.Reset();
        scratch.trimmedLeg.clear();
        scratch.clippedSegs.clear();
        scratch.dashSegs.clear();
        scratch.mapPolyA.clear();
        scratch.mapPolyB.clear();
        scratch.placedLabels.clear();
        scratch.visibleZones.clear();
        scratch.activeCargoRowIdx.clear();
        scratch.pendingStopIdx.clear();
    }
};

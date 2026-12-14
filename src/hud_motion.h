// SPDX-License-Identifier: MIT
// Pure C++20 header-only zero-allocation motion & spring choreography engine for the in-game HUD.
// Combines analytical damped springs (Motion), C1 cubic Hermite retargeting (Ola),
// eased timelines & staggers (Anime/Shifty/TweenJS), and rolling odometer digits (AffectUI).
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace hud_motion {

inline constexpr float kTwoPi = 6.28318530717958647692f;

inline float Clamp01(float t) noexcept {
    if (!std::isfinite(t)) return 0.0f;
    return std::clamp(t, 0.0f, 1.0f);
}

inline float EaseOutCubic(float t) noexcept {
    const float x = Clamp01(t);
    const float inv = 1.0f - x;
    return 1.0f - inv * inv * inv;
}

inline float EaseOutQuart(float t) noexcept {
    const float x = Clamp01(t);
    const float inv = 1.0f - x;
    const float inv2 = inv * inv;
    return 1.0f - inv2 * inv2;
}

inline float EaseInOutCubic(float t) noexcept {
    const float x = Clamp01(t);
    if (x < 0.5f) return 4.0f * x * x * x;
    const float inv = -2.0f * x + 2.0f;
    return 1.0f - (inv * inv * inv) * 0.5f;
}

inline float EaseOutExpo(float t) noexcept {
    const float x = Clamp01(t);
    if (x >= 1.0f) return 1.0f;
    return 1.0f - std::pow(2.0f, -10.0f * x);
}

inline float EaseOutBack(float t, float overshoot = 1.70158f) noexcept {
    const float x = Clamp01(t);
    const float c1 = std::isfinite(overshoot) ? overshoot : 1.70158f;
    const float c3 = c1 + 1.0f;
    const float u = x - 1.0f;
    return 1.0f + c3 * u * u * u + c1 * u * u;
}

inline float StaggerProgress(float elapsedSec, size_t index, float delaySec,
                             float durationSec) noexcept {
    if (!std::isfinite(durationSec) || durationSec <= 0.0f) return 1.0f;
    if (!std::isfinite(elapsedSec) || elapsedSec <= 0.0f) return 0.0f;
    const float safeDelay = std::isfinite(delaySec) ? std::max(0.0f, delaySec) : 0.0f;
    const float u = (elapsedSec - static_cast<float>(index) * safeDelay) / durationSec;
    return EaseOutCubic(u);
}

// Analytical closed-form damped harmonic oscillator (mass = 1.0f).
// 100% frame-rate-independent across 30 / 60 / 144 / 240 FPS and completely allocation-free.
struct SpringScalar {
    float value = 0.0f;
    float velocity = 0.0f;
    bool initialized = false;

    void Reset() noexcept { *this = SpringScalar{}; }

    void Snap(float target) noexcept {
        value = std::isfinite(target) ? target : 0.0f;
        velocity = 0.0f;
        initialized = true;
    }

    bool IsSettled(float target, float posEps = 0.05f, float velEps = 0.25f) const noexcept {
        if (!initialized || !std::isfinite(target)) return false;
        return std::fabs(value - target) <= posEps && std::fabs(velocity) <= velEps;
    }

    float Step(float target, float dtSec, float stiffness = 260.0f, float damping = 32.0f,
               float snapPosEps = 0.05f, float snapVelEps = 0.25f) noexcept {
        if (!std::isfinite(target)) {
            target = initialized ? value : 0.0f;
        }
        if (!initialized || !std::isfinite(dtSec) || dtSec <= 0.001f) {
            Snap(target);
            return value;
        }

        const float dt = std::min(dtSec, 0.25f);
        const float k = std::isfinite(stiffness) ? std::max(1.0f, stiffness) : 260.0f;
        const float c = std::isfinite(damping) ? std::max(0.1f, damping) : 32.0f;
        const float w0 = std::sqrt(k);
        const float zeta = c / (2.0f * w0);
        const float x0 = value - target;
        const float v0 = std::isfinite(velocity) ? velocity : 0.0f;

        float x = 0.0f;
        float v = 0.0f;
        if (std::fabs(zeta - 1.0f) < 1e-4f) {
            // Critically damped
            const float e = std::exp(-w0 * dt);
            const float c1 = x0;
            const float c2 = v0 + w0 * x0;
            x = (c1 + c2 * dt) * e;
            v = (c2 - w0 * (c1 + c2 * dt)) * e;
        } else if (zeta < 1.0f) {
            // Underdamped oscillatory spring
            const float wd = w0 * std::sqrt(1.0f - zeta * zeta);
            const float e = std::exp(-zeta * w0 * dt);
            const float c1 = x0;
            const float c2 = (v0 + zeta * w0 * x0) / wd;
            const float cs = std::cos(wd * dt);
            const float sn = std::sin(wd * dt);
            x = e * (c1 * cs + c2 * sn);
            v = e * ((c2 * wd - c1 * zeta * w0) * cs - (c1 * wd + c2 * zeta * w0) * sn);
        } else {
            // Overdamped exponential settle
            const float s = w0 * std::sqrt(zeta * zeta - 1.0f);
            const float r1 = -zeta * w0 + s;
            const float r2 = -zeta * w0 - s;
            const float denom = r1 - r2;
            if (std::fabs(denom) < 1e-6f) {
                const float e = std::exp(-w0 * dt);
                x = (x0 + (v0 + w0 * x0) * dt) * e;
                v = ((v0 + w0 * x0) - w0 * (x0 + (v0 + w0 * x0) * dt)) * e;
            } else {
                const float c1 = (v0 - r2 * x0) / denom;
                const float c2 = x0 - c1;
                const float e1 = std::exp(r1 * dt);
                const float e2 = std::exp(r2 * dt);
                x = c1 * e1 + c2 * e2;
                v = c1 * r1 * e1 + c2 * r2 * e2;
            }
        }

        if (!std::isfinite(x) || !std::isfinite(v)) {
            Snap(target);
            return value;
        }

        value = target + x;
        velocity = v;
        if (std::fabs(x) < snapPosEps && std::fabs(v) < snapVelEps) {
            value = target;
            velocity = 0.0f;
        }
        return value;
    }

    float StepAngle(float targetRad, float dtSec, float stiffness = 260.0f,
                    float damping = 32.0f) noexcept {
        if (!std::isfinite(targetRad)) {
            return initialized ? value : 0.0f;
        }
        if (!initialized || !std::isfinite(dtSec) || dtSec <= 0.001f) {
            Snap(std::remainder(targetRad, kTwoPi));
            return value;
        }
        const float unwrappedTarget = value + std::remainder(targetRad - value, kTwoPi);
        Step(unwrappedTarget, dtSec, stiffness, damping, 1e-4f, 5e-4f);
        value = std::remainder(value, kTwoPi);
        return value;
    }
};

// Exact C1-continuous cubic Hermite interpolator (ported from franciscop/ola).
// Preserves both position AND instantaneous velocity when retargeted mid-flight.
struct OlaScalar {
    float startVal = 0.0f;
    float startVel = 0.0f;
    float targetVal = 0.0f;
    float curVal = 0.0f;
    float curVel = 0.0f;
    float elapsedSec = 0.0f;
    float durationSec = 0.0f;
    bool initialized = false;

    void Reset() noexcept { *this = OlaScalar{}; }

    void Snap(float v) noexcept {
        const float safe = std::isfinite(v) ? v : 0.0f;
        startVal = safe;
        startVel = 0.0f;
        targetVal = safe;
        curVal = safe;
        curVel = 0.0f;
        elapsedSec = 0.0f;
        durationSec = 0.0f;
        initialized = true;
    }

    void SetTarget(float nextTarget, float durSec = 0.28f) noexcept {
        if (!std::isfinite(nextTarget)) return;
        if (!initialized || !std::isfinite(durSec) || durSec <= 0.001f) {
            Snap(nextTarget);
            return;
        }
        if (std::fabs(nextTarget - targetVal) < 1e-4f) return;
        startVal = curVal;
        startVel = std::isfinite(curVel) ? curVel : 0.0f;
        targetVal = nextTarget;
        elapsedSec = 0.0f;
        durationSec = durSec;
    }

    float Advance(float dtSec) noexcept {
        if (!initialized) return curVal;
        if (!std::isfinite(dtSec) || dtSec <= 0.001f) {
            Snap(targetVal);
            return curVal;
        }
        if (durationSec <= 0.001f || elapsedSec >= durationSec) {
            curVal = targetVal;
            curVel = 0.0f;
            return curVal;
        }
        elapsedSec = std::min(durationSec, elapsedSec + std::min(dtSec, 0.25f));
        const float u = elapsedSec / durationSec;
        if (u >= 1.0f) {
            curVal = targetVal;
            curVel = 0.0f;
            return curVal;
        }
        const float delta = targetVal - startVal;
        const float m0 = startVel * durationSec;
        const float u2 = u * u;
        const float u3 = u2 * u;
        curVal = startVal + delta * (3.0f * u2 - 2.0f * u3) + m0 * (u - 2.0f * u2 + u3);
        curVel =
            (6.0f * delta / durationSec) * (u - u2) + startVel * (1.0f - 4.0f * u + 3.0f * u2);
        return curVal;
    }

    float Value() const noexcept { return curVal; }
    float Velocity() const noexcept { return curVel; }
    bool IsSettled() const noexcept {
        return !initialized || durationSec <= 0.001f ||
               (elapsedSec >= durationSec && std::fabs(curVal - targetVal) < 1e-3f);
    }
};

// Zero-allocation rolling digit wheel state (ported from flohoeller/affectui NumberTicker).
// Digits are indexed right-to-left (slot 0 = least-significant digit).
struct OdometerState {
    static constexpr size_t kMaxDigits = 8;

    struct DigitCell {
        char prevChar = '0';
        char curChar = '0';
        float progress = 1.0f;
        int8_t dir = 1;
    };

    DigitCell digits[kMaxDigits]{};
    size_t digitCount = 0;
    char lastText[24]{};
    float lastNumeric = 0.0f;
    bool initialized = false;

    void Reset() noexcept { *this = OdometerState{}; }

    void Update(const char* text, float numericHint, float dtSec,
                float rollDurSec = 0.24f) noexcept {
        char curDigits[kMaxDigits]{};
        size_t n = 0;
        if (text) {
            const size_t len = std::strlen(text);
            for (size_t i = len; i > 0 && n < kMaxDigits; --i) {
                const char ch = text[i - 1];
                if (ch >= '0' && ch <= '9') {
                    curDigits[n++] = ch;
                }
            }
        }

        const float safeHint = std::isfinite(numericHint) ? numericHint : lastNumeric;
        auto copyLastText = [&]() {
            if (!text) {
                lastText[0] = '\0';
                return;
            }
            size_t k = 0;
            while (k + 1 < sizeof(lastText) && text[k] != '\0') {
                lastText[k] = text[k];
                ++k;
            }
            lastText[k] = '\0';
        };

        if (!initialized || !std::isfinite(dtSec) || dtSec <= 0.001f) {
            for (size_t i = 0; i < n; ++i) {
                digits[i] = DigitCell{curDigits[i], curDigits[i], 1.0f, 1};
            }
            for (size_t i = n; i < kMaxDigits; ++i) {
                digits[i] = DigitCell{};
            }
            digitCount = n;
            lastNumeric = safeHint;
            copyLastText();
            initialized = true;
            return;
        }

        const int8_t d = (safeHint < lastNumeric - 1e-4f) ? -1 : 1;
        const float step = std::min(dtSec, 0.25f) / std::max(0.05f, rollDurSec);
        bool anyChanged = (n != digitCount);

        for (size_t i = 0; i < n; ++i) {
            DigitCell& cell = digits[i];
            const bool changed = (i >= digitCount) || (curDigits[i] != cell.curChar);
            if (changed) {
                cell.prevChar = (i < digitCount) ? cell.curChar : ' ';
                cell.curChar = curDigits[i];
                cell.progress = 0.0f;
                cell.dir = d;
                anyChanged = true;
            }
            if (cell.progress < 1.0f) {
                cell.progress = std::min(1.0f, cell.progress + step);
            }
        }
        for (size_t i = n; i < kMaxDigits; ++i) {
            digits[i] = DigitCell{};
        }

        digitCount = n;
        if (anyChanged || std::fabs(safeHint - lastNumeric) > 0.25f) {
            lastNumeric = safeHint;
        }
        copyLastText();
    }

    bool AnyRolling() const noexcept {
        for (size_t i = 0; i < digitCount && i < kMaxDigits; ++i) {
            if (digits[i].progress < 0.999f) return true;
        }
        return false;
    }
};

}  // namespace hud_motion

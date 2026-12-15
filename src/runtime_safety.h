// SPDX-License-Identifier: MIT
// Pure C++20 runtime concurrency, exception throttling, and safe vtable hook utilities.
// Zero Win32 dependencies so every primitive is directly unit-testable on Linux.
#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "types.h"

// Thread-safe configuration store providing atomic immutable snapshots and
// strong-exception-safe serialized updates with a monotonic revision counter.
class ConfigStore {
public:
    ConfigStore() : snapshot_(std::make_shared<const Config>()) {}

    explicit ConfigStore(const Config& initial)
        : snapshot_(std::make_shared<const Config>(initial)),
          revision_(1),
          revisionAtomic_(1) {}

    ConfigStore(const ConfigStore&) = delete;
    ConfigStore& operator=(const ConfigStore&) = delete;

    // Returns a consistent value copy of the current configuration.
    Config GetSnapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return *snapshot_;
    }

    // Returns an immutable shared snapshot without copying the Config struct.
    std::shared_ptr<const Config> GetSharedSnapshot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return snapshot_;
    }

    // Replaces the stored configuration, increments revision, and returns the new revision.
    uint64_t Replace(const Config& cfg) {
        auto next = std::make_shared<const Config>(cfg);
        std::lock_guard<std::mutex> lock(mutex_);
        snapshot_ = std::move(next);
        const uint64_t rev = ++revision_;
        revisionAtomic_.store(rev, std::memory_order_release);
        return rev;
    }

    // Mutates a copy of the stored configuration under the lock, publishes it atomically,
    // bumps revision, and returns the updated Config copy. Strong exception guarantee:
    // if fn throws, stored state and revision remain unchanged.
    template <typename Fn>
    Config Update(Fn&& fn) {
        std::lock_guard<std::mutex> lock(mutex_);
        Config next = *snapshot_;
        fn(next);
        auto published = std::make_shared<const Config>(next);
        snapshot_ = std::move(published);
        const uint64_t rev = ++revision_;
        revisionAtomic_.store(rev, std::memory_order_release);
        return next;
    }

    // Conditionally mutates under the lock. fn(Config&) must return true if a change was
    // made; only then is the snapshot published and revision incremented.
    template <typename Fn>
    bool UpdateIf(Fn&& fn, Config* outCopy = nullptr) {
        std::lock_guard<std::mutex> lock(mutex_);
        Config next = *snapshot_;
        if (!fn(next)) {
            if (outCopy) *outCopy = *snapshot_;
            return false;
        }
        auto published = std::make_shared<const Config>(next);
        snapshot_ = std::move(published);
        const uint64_t rev = ++revision_;
        revisionAtomic_.store(rev, std::memory_order_release);
        if (outCopy) *outCopy = next;
        return true;
    }

    uint64_t Revision() const noexcept {
        return revisionAtomic_.load(std::memory_order_acquire);
    }

private:
    mutable std::mutex mutex_;
    std::shared_ptr<const Config> snapshot_;
    uint64_t revision_ = 0;
    std::atomic<uint64_t> revisionAtomic_{0};
};

// Outcome of recording a single error occurrence in ThrottledErrorGuard.
struct ThrottledErrorEvent {
    bool shouldLog = false;
    uint64_t suppressedSinceLast = 0;
    uint64_t totalCount = 0;
};

// Rate-limits repeated exception logging (e.g. once every 5s) while tracking the exact
// number of suppressed occurrences so a failing frame or worker iteration never crashes
// the host process or floods the log file.
class ThrottledErrorGuard {
public:
    explicit ThrottledErrorGuard(double intervalSec = 5.0) noexcept
        : intervalSec_(intervalSec > 0.0 ? intervalSec : 0.0) {}

    ThrottledErrorGuard(const ThrottledErrorGuard&) = delete;
    ThrottledErrorGuard& operator=(const ThrottledErrorGuard&) = delete;

    static double SteadyNowSec() noexcept {
        const auto now = std::chrono::steady_clock::now().time_since_epoch();
        return std::chrono::duration<double>(now).count();
    }

    ThrottledErrorEvent RecordAt(double nowSec) {
        std::lock_guard<std::mutex> lock(mutex_);
        ++totalCount_;
        const bool elapsed = !hasLogged_ || ((nowSec - lastLogSec_) >= intervalSec_);
        if (elapsed) {
            const uint64_t suppressed = suppressedSinceLast_;
            suppressedSinceLast_ = 0;
            lastLogSec_ = nowSec;
            hasLogged_ = true;
            ++loggedCount_;
            return ThrottledErrorEvent{true, suppressed, totalCount_};
        }
        ++suppressedSinceLast_;
        return ThrottledErrorEvent{false, suppressedSinceLast_, totalCount_};
    }

    ThrottledErrorEvent Record() { return RecordAt(SteadyNowSec()); }

    static std::string FormatMessage(std::string_view scope, std::string_view detail,
                                     const ThrottledErrorEvent& ev) {
        std::string msg = "[safety] ";
        msg.append(scope);
        msg.append(" exception: ");
        msg.append(detail.empty() ? "(empty)" : detail);
        if (ev.suppressedSinceLast > 0) {
            msg.append(" (+");
            msg.append(std::to_string(ev.suppressedSinceLast));
            msg.append(" suppressed, total=");
            msg.append(std::to_string(ev.totalCount));
            msg.push_back(')');
        } else {
            msg.append(" (total=");
            msg.append(std::to_string(ev.totalCount));
            msg.push_back(')');
        }
        return msg;
    }

    template <typename LogFn>
    bool ReportAt(double nowSec, std::string_view scope, std::string_view detail, LogFn&& logFn) {
        const ThrottledErrorEvent ev = RecordAt(nowSec);
        if (!ev.shouldLog) return false;
        try {
            const std::string msg = FormatMessage(scope, detail, ev);
            logFn(msg);
        } catch (...) {
            // Logging from an exception guard must never rethrow.
        }
        return true;
    }

    template <typename LogFn>
    bool Report(std::string_view scope, std::string_view detail, LogFn&& logFn) {
        return ReportAt(SteadyNowSec(), scope, detail, std::forward<LogFn>(logFn));
    }

    template <typename Fn, typename LogFn>
    bool RunGuardedAt(double nowSec, std::string_view scope, Fn&& fn, LogFn&& logFn) {
        try {
            fn();
            return true;
        } catch (const std::exception& e) {
            ReportAt(nowSec, scope, e.what() ? e.what() : "(null what)",
                     std::forward<LogFn>(logFn));
            return false;
        } catch (...) {
            ReportAt(nowSec, scope, "unknown non-std exception", std::forward<LogFn>(logFn));
            return false;
        }
    }

    template <typename Fn, typename LogFn>
    bool RunGuarded(std::string_view scope, Fn&& fn, LogFn&& logFn) {
        try {
            fn();
            return true;
        } catch (const std::exception& e) {
            Report(scope, e.what() ? e.what() : "(null what)", std::forward<LogFn>(logFn));
            return false;
        } catch (...) {
            Report(scope, "unknown non-std exception", std::forward<LogFn>(logFn));
            return false;
        }
    }

    void Reset() {
        std::lock_guard<std::mutex> lock(mutex_);
        hasLogged_ = false;
        lastLogSec_ = 0.0;
        suppressedSinceLast_ = 0;
        loggedCount_ = 0;
        totalCount_ = 0;
    }

    double IntervalSec() const noexcept { return intervalSec_; }

    uint64_t TotalErrors() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return totalCount_;
    }

    uint64_t LoggedErrors() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return loggedCount_;
    }

    uint64_t SuppressedPending() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return suppressedSinceLast_;
    }

private:
    double intervalSec_ = 5.0;
    mutable std::mutex mutex_;
    bool hasLogged_ = false;
    double lastLogSec_ = 0.0;
    uint64_t suppressedSinceLast_ = 0;
    uint64_t loggedCount_ = 0;
    uint64_t totalCount_ = 0;
};

enum class VtableHookStatus {
    Ok,
    InvalidArguments,
    AlreadyInstalled,
    NotInstalled,
    ProtectFailed,
    ForeignHookChained,
};

inline const char* VtableHookStatusToString(VtableHookStatus status) noexcept {
    switch (status) {
        case VtableHookStatus::Ok: return "ok";
        case VtableHookStatus::InvalidArguments: return "invalid_arguments";
        case VtableHookStatus::AlreadyInstalled: return "already_installed";
        case VtableHookStatus::NotInstalled: return "not_installed";
        case VtableHookStatus::ProtectFailed: return "protect_failed";
        case VtableHookStatus::ForeignHookChained: return "foreign_hook_chained";
    }
    return "unknown";
}

// Safe vtable hook helper with explicit or RAII restore, double-install prevention,
// lock-free original pointer access, and foreign-overlay chain preservation (e.g. when
// Steam Overlay / RTSS hooks the same DXGI vtable slot after us).
class SafeVtableHook {
public:
    // Optional page protection callback:
    //   makeWritable == true:  make [addr, addr+size) writable and save prior state in stateToken.
    //   makeWritable == false: restore prior state from stateToken.
    using PageProtectFn = bool (*)(void* addr, size_t size, bool makeWritable,
                                   uintptr_t& stateToken);

    explicit SafeVtableHook(bool autoUninstall = true) noexcept
        : autoUninstall_(autoUninstall) {}

    ~SafeVtableHook() {
        if (autoUninstall_.load(std::memory_order_acquire) &&
            installed_.load(std::memory_order_acquire)) {
            Uninstall();
        }
    }

    SafeVtableHook(const SafeVtableHook&) = delete;
    SafeVtableHook& operator=(const SafeVtableHook&) = delete;

    VtableHookStatus Install(void** vtable, size_t index, void* hookFn,
                             PageProtectFn protectFn = nullptr) {
        if (!vtable || !hookFn) return VtableHookStatus::InvalidArguments;
        return InstallSlot(&vtable[index], hookFn, protectFn);
    }

    VtableHookStatus InstallSlot(void** slot, void* hookFn, PageProtectFn protectFn = nullptr) {
        if (!slot || !hookFn) return VtableHookStatus::InvalidArguments;
        std::lock_guard<std::mutex> lock(mutex_);
        if (installed_.load(std::memory_order_relaxed)) {
            return VtableHookStatus::AlreadyInstalled;
        }

        void* current = LoadSlot(slot);
        if (!current) return VtableHookStatus::InvalidArguments;
        if (current == hookFn) return VtableHookStatus::AlreadyInstalled;

        // Publish original BEFORE patching the slot so concurrent callers immediately observe
        // a valid Original<Fn>() the moment the vtable entry points to hookFn.
        original_.store(current, std::memory_order_release);

        uintptr_t protectToken = 0;
        if (protectFn && !protectFn(slot, sizeof(void*), true, protectToken)) {
            original_.store(nullptr, std::memory_order_release);
            return VtableHookStatus::ProtectFailed;
        }

        StoreSlot(slot, hookFn);

        if (protectFn) {
            protectFn(slot, sizeof(void*), false, protectToken);
        }

        slot_ = slot;
        hookFn_ = hookFn;
        protectFn_ = protectFn;
        foreignChained_ = false;
        installed_.store(true, std::memory_order_release);
        return VtableHookStatus::Ok;
    }

    // Restores the original vtable pointer if and only if the slot still points to hookFn_.
    // If another overlay hooked the same slot after us, leaves the chain intact and returns
    // ForeignHookChained while preserving Original<Fn>() so passthrough remains valid.
    VtableHookStatus Uninstall() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!installed_.load(std::memory_order_relaxed) || !slot_) {
            return VtableHookStatus::NotInstalled;
        }

        void* orig = original_.load(std::memory_order_acquire);
        if (!orig) {
            installed_.store(false, std::memory_order_release);
            slot_ = nullptr;
            return VtableHookStatus::NotInstalled;
        }

        // Fast-path check before changing memory page protection.
        if (LoadSlot(slot_) != hookFn_) {
            foreignChained_ = true;
            installed_.store(false, std::memory_order_release);
            slot_ = nullptr;
            return VtableHookStatus::ForeignHookChained;
        }

        uintptr_t protectToken = 0;
        if (protectFn_ && !protectFn_(slot_, sizeof(void*), true, protectToken)) {
            return VtableHookStatus::ProtectFailed;
        }

        void* expected = hookFn_;
        const bool restored = CompareExchangeSlot(slot_, expected, orig);

        if (protectFn_) {
            protectFn_(slot_, sizeof(void*), false, protectToken);
        }

        if (!restored) {
            foreignChained_ = true;
            installed_.store(false, std::memory_order_release);
            slot_ = nullptr;
            return VtableHookStatus::ForeignHookChained;
        }

        foreignChained_ = false;
        installed_.store(false, std::memory_order_release);
        slot_ = nullptr;
        return VtableHookStatus::Ok;
    }

    // Detaches without touching vtable memory (safe during DLL_PROCESS_DETACH on process exit
    // when the target module's vtable pages may already be unmapped). Keeps Original<Fn>() valid.
    void Abandon() noexcept {
        autoUninstall_.store(false, std::memory_order_release);
        installed_.store(false, std::memory_order_release);
    }

    bool IsInstalled() const noexcept { return installed_.load(std::memory_order_acquire); }

    bool WasForeignChained() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return foreignChained_;
    }

    void** Slot() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return slot_;
    }

    void* HookFn() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return hookFn_;
    }

    void* OriginalRaw() const noexcept { return original_.load(std::memory_order_acquire); }

    template <typename Fn>
    Fn Original() const noexcept {
        return reinterpret_cast<Fn>(original_.load(std::memory_order_acquire));
    }

private:
    static bool IsSlotAligned(void** slot) noexcept {
        return (reinterpret_cast<uintptr_t>(slot) % alignof(void*)) == 0;
    }

    static void* LoadSlot(void** slot) noexcept {
        if (IsSlotAligned(slot)) {
            return std::atomic_ref<void*>(*slot).load(std::memory_order_acquire);
        }
        return *slot;
    }

    static void StoreSlot(void** slot, void* value) noexcept {
        if (IsSlotAligned(slot)) {
            std::atomic_ref<void*>(*slot).store(value, std::memory_order_release);
        } else {
            *slot = value;
        }
    }

    static bool CompareExchangeSlot(void** slot, void*& expected, void* desired) noexcept {
        if (IsSlotAligned(slot)) {
            return std::atomic_ref<void*>(*slot).compare_exchange_strong(
                expected, desired, std::memory_order_acq_rel, std::memory_order_acquire);
        }
        if (*slot == expected) {
            *slot = desired;
            return true;
        }
        expected = *slot;
        return false;
    }

    mutable std::mutex mutex_;
    void** slot_ = nullptr;
    void* hookFn_ = nullptr;
    PageProtectFn protectFn_ = nullptr;
    std::atomic<void*> original_{nullptr};
    std::atomic<bool> installed_{false};
    bool foreignChained_ = false;
    std::atomic<bool> autoUninstall_{true};
};

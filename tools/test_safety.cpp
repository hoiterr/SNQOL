// SPDX-License-Identifier: MIT
// Pure C++20 Linux unit tests for src/runtime_safety.h:
//   - ConfigStore multi-threaded stress (4 readers + 2 writers) & strong exception safety
//   - ThrottledErrorGuard windowing, suppression accounting, & RunGuarded exception capture
//   - SafeVtableHook install/uninstall, double-install guard, page-protect adapter,
//     RAII/Abandon lifecycle, and foreign-overlay (Steam/RTSS) hook chain preservation.

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

#include "runtime_safety.h"

namespace {

int g_failures = 0;

#define CHECK(cond)                                                                             \
    do {                                                                                        \
        if (!(cond)) {                                                                          \
            std::fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, #cond);              \
            ++g_failures;                                                                       \
        }                                                                                       \
    } while (0)

void TestConfigStoreBasicsAndExceptionSafety() {
    ConfigStore defaultStore;
    CHECK(defaultStore.Revision() == 0);
    CHECK(defaultStore.GetSnapshot().minimapSize == Config{}.minimapSize);

    Config seed;
    seed.minimapSize = 420;
    seed.zoomMeters = 240.0f;
    ConfigStore store(seed);
    CHECK(store.Revision() == 1);
    CHECK(store.GetSnapshot().minimapSize == 420);
    CHECK(store.GetSharedSnapshot()->zoomMeters == 240.0f);

    Config replacement;
    replacement.minimapSize = 512;
    replacement.zoomMeters = 512.0f;
    const uint64_t rev2 = store.Replace(replacement);
    CHECK(rev2 == 2);
    CHECK(store.Revision() == 2);
    CHECK(store.GetSnapshot().minimapSize == 512);

    const Config updated = store.Update([](Config& c) {
        c.minimapSize = 600;
        c.zoomMeters = 600.0f;
        c.hudPreset = 2;
    });
    CHECK(store.Revision() == 3);
    CHECK(updated.minimapSize == 600);
    CHECK(updated.hudPreset == 2);
    CHECK(store.GetSnapshot().hudPreset == 2);

    // UpdateIf returning false must not bump revision or mutate snapshot.
    Config outCopy;
    const bool noChange = store.UpdateIf(
        [](Config& c) {
            c.minimapSize = 999;
            return false;
        },
        &outCopy);
    CHECK(!noChange);
    CHECK(store.Revision() == 3);
    CHECK(outCopy.minimapSize == 600);
    CHECK(store.GetSnapshot().minimapSize == 600);

    // UpdateIf returning true must publish and bump revision.
    const bool didChange = store.UpdateIf(
        [](Config& c) {
            c.minimapSize = 640;
            return true;
        },
        &outCopy);
    CHECK(didChange);
    CHECK(store.Revision() == 4);
    CHECK(outCopy.minimapSize == 640);
    CHECK(store.GetSnapshot().minimapSize == 640);

    // Strong exception guarantee: throwing inside Update must leave store untouched.
    bool threw = false;
    try {
        store.Update([](Config& c) {
            c.minimapSize = 777;
            throw std::runtime_error("simulated mutation failure");
        });
    } catch (const std::runtime_error&) {
        threw = true;
    }
    CHECK(threw);
    CHECK(store.Revision() == 4);
    CHECK(store.GetSnapshot().minimapSize == 640);

    std::printf("PASS: TestConfigStoreBasicsAndExceptionSafety\n");
}

void TestConfigStoreMultiThreadedStress() {
    Config init;
    init.minimapSize = 200;
    init.zoomMeters = 200.0f;
    init.routeSlotBudget = 200 % 16;
    ConfigStore store(init);

    constexpr int kWriters = 2;
    constexpr int kReaders = 4;
    constexpr int kWritesPerWriter = 10000;

    std::atomic<bool> go{false};
    std::atomic<int> writersDone{0};
    std::atomic<uint64_t> totalReads{0};
    std::atomic<int> tornReads{0};
    std::atomic<int> nonMonotonicRev{0};

    std::vector<std::thread> threads;
    threads.reserve(kWriters + kReaders);

    for (int w = 0; w < kWriters; ++w) {
        threads.emplace_back([&, w]() {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            for (int i = 0; i < kWritesPerWriter; ++i) {
                const int val = 160 + ((w * kWritesPerWriter + i) % 600);
                if ((i & 3) == 0) {
                    Config next;
                    next.minimapSize = val;
                    next.zoomMeters = static_cast<float>(val);
                    next.routeSlotBudget = val % 16;
                    store.Replace(next);
                } else {
                    const Config snap = store.Update([val](Config& c) {
                        c.minimapSize = val;
                        c.zoomMeters = static_cast<float>(val);
                        c.routeSlotBudget = val % 16;
                    });
                    if (snap.zoomMeters != static_cast<float>(snap.minimapSize) ||
                        snap.routeSlotBudget != (snap.minimapSize % 16)) {
                        tornReads.fetch_add(1, std::memory_order_relaxed);
                    }
                }
            }
            writersDone.fetch_add(1, std::memory_order_release);
        });
    }

    for (int r = 0; r < kReaders; ++r) {
        threads.emplace_back([&, r]() {
            while (!go.load(std::memory_order_acquire)) {
                std::this_thread::yield();
            }
            uint64_t prevRev = 0;
            uint64_t localReads = 0;
            while (writersDone.load(std::memory_order_acquire) < kWriters || localReads < 2000) {
                const uint64_t rev = store.Revision();
                if (rev < prevRev) {
                    nonMonotonicRev.fetch_add(1, std::memory_order_relaxed);
                }
                prevRev = rev;

                if ((localReads + static_cast<uint64_t>(r)) & 1ULL) {
                    const Config snap = store.GetSnapshot();
                    if (snap.zoomMeters != static_cast<float>(snap.minimapSize) ||
                        snap.routeSlotBudget != (snap.minimapSize % 16)) {
                        tornReads.fetch_add(1, std::memory_order_relaxed);
                    }
                } else {
                    const auto shared = store.GetSharedSnapshot();
                    if (!shared || shared->zoomMeters != static_cast<float>(shared->minimapSize) ||
                        shared->routeSlotBudget != (shared->minimapSize % 16)) {
                        tornReads.fetch_add(1, std::memory_order_relaxed);
                    }
                }
                ++localReads;
            }
            totalReads.fetch_add(localReads, std::memory_order_relaxed);
        });
    }

    go.store(true, std::memory_order_release);
    for (auto& t : threads) t.join();

    CHECK(tornReads.load() == 0);
    CHECK(nonMonotonicRev.load() == 0);
    CHECK(store.Revision() == 1ULL + static_cast<uint64_t>(kWriters * kWritesPerWriter));
    CHECK(totalReads.load() >= static_cast<uint64_t>(kReaders * 2000));

    const Config finalSnap = store.GetSnapshot();
    CHECK(finalSnap.zoomMeters == static_cast<float>(finalSnap.minimapSize));
    CHECK(finalSnap.routeSlotBudget == (finalSnap.minimapSize % 16));

    std::printf("PASS: TestConfigStoreMultiThreadedStress (revisions=%llu, reads=%llu)\n",
                static_cast<unsigned long long>(store.Revision()),
                static_cast<unsigned long long>(totalReads.load()));
}

void TestThrottledErrorGuard() {
    ThrottledErrorGuard guard(5.0);
    CHECK(guard.IntervalSec() == 5.0);
    CHECK(guard.TotalErrors() == 0);
    CHECK(guard.LoggedErrors() == 0);
    CHECK(guard.SuppressedPending() == 0);

    std::vector<std::string> logs;
    auto sink = [&](const std::string& msg) { logs.push_back(msg); };

    // First error at t = 100.0 logs immediately.
    CHECK(guard.ReportAt(100.0, "PresentHook", "null draw list", sink));
    CHECK(logs.size() == 1);
    CHECK(logs.back().find("PresentHook") != std::string::npos);
    CHECK(logs.back().find("null draw list") != std::string::npos);
    CHECK(logs.back().find("suppressed") == std::string::npos);
    CHECK(guard.TotalErrors() == 1);
    CHECK(guard.LoggedErrors() == 1);
    CHECK(guard.SuppressedPending() == 0);

    // 25 errors inside [100.1, 104.9] must all be suppressed.
    for (int i = 1; i <= 25; ++i) {
        const double t = 100.0 + static_cast<double>(i) * 0.19;
        CHECK(!guard.ReportAt(t, "PresentHook", "repeated fault", sink));
    }
    CHECK(logs.size() == 1);
    CHECK(guard.TotalErrors() == 26);
    CHECK(guard.LoggedErrors() == 1);
    CHECK(guard.SuppressedPending() == 25);

    // Next error at exact window boundary t = 105.0 emits with "+25 suppressed".
    CHECK(guard.ReportAt(105.0, "PresentHook", "still failing", sink));
    CHECK(logs.size() == 2);
    CHECK(logs.back().find("+25 suppressed") != std::string::npos);
    CHECK(logs.back().find("total=27") != std::string::npos);
    CHECK(guard.TotalErrors() == 27);
    CHECK(guard.LoggedErrors() == 2);
    CHECK(guard.SuppressedPending() == 0);

    // Error 10 seconds later with 0 suppressed in between.
    CHECK(guard.ReportAt(115.0, "DrawFrame", "isolated fault", sink));
    CHECK(logs.size() == 3);
    CHECK(logs.back().find("suppressed") == std::string::npos);
    CHECK(logs.back().find("total=28") != std::string::npos);

    // RunGuardedAt: normal execution returns true and does not increment errors.
    CHECK(guard.RunGuardedAt(120.0, "WorkerThread", []() {}, sink));
    CHECK(guard.TotalErrors() == 28);
    CHECK(logs.size() == 3);

    // RunGuardedAt: std::exception caught and logged.
    CHECK(!guard.RunGuardedAt(
        121.0, "WorkerThread", []() { throw std::runtime_error("bad offset"); }, sink));
    CHECK(logs.size() == 4);
    CHECK(logs.back().find("WorkerThread") != std::string::npos);
    CHECK(logs.back().find("bad offset") != std::string::npos);

    // RunGuardedAt: non-std exception caught and logged.
    CHECK(!guard.RunGuardedAt(127.0, "WorkerThread", []() { throw 42; }, sink));
    CHECK(logs.size() == 5);
    CHECK(logs.back().find("unknown non-std exception") != std::string::npos);

    // Throwing logger must never escape ReportAt/RunGuardedAt.
    CHECK(!guard.RunGuardedAt(
        135.0, "DrawFrame", []() { throw std::runtime_error("boom"); },
        [](const std::string&) { throw std::runtime_error("logger failed"); }));
    CHECK(guard.LoggedErrors() == 6);

    // Reset clears counters and allows immediate re-logging.
    guard.Reset();
    CHECK(guard.TotalErrors() == 0);
    CHECK(guard.LoggedErrors() == 0);
    CHECK(guard.SuppressedPending() == 0);

    // Multi-threaded burst at the same timestamp must log exactly once and suppress the rest.
    std::atomic<int> mtLogs{0};
    constexpr int kThreads = 4;
    constexpr int kErrorsPerThread = 500;
    std::vector<std::thread> workers;
    workers.reserve(kThreads);
    for (int t = 0; t < kThreads; ++t) {
        workers.emplace_back([&]() {
            for (int i = 0; i < kErrorsPerThread; ++i) {
                guard.ReportAt(200.0, "Stress", "burst",
                               [&](const std::string&) { mtLogs.fetch_add(1); });
            }
        });
    }
    for (auto& w : workers) w.join();
    CHECK(mtLogs.load() == 1);
    CHECK(guard.TotalErrors() == static_cast<uint64_t>(kThreads * kErrorsPerThread));
    CHECK(guard.LoggedErrors() == 1);
    CHECK(guard.SuppressedPending() == static_cast<uint64_t>(kThreads * kErrorsPerThread - 1));

    std::printf("PASS: TestThrottledErrorGuard\n");
}

// Synthetic vtable test targets & state
using FakePresentFn = int (*)(int arg);
using FakeResizeFn = int (*)(int w, int h);

int g_origPresentCalls = 0;
int g_ourPresentCalls = 0;
int g_foreignPresentCalls = 0;
int g_origResizeCalls = 0;
int g_ourResizeCalls = 0;
bool g_ourOverlayActive = true;

SafeVtableHook* g_activePresentHookPtr = nullptr;
SafeVtableHook* g_activeResizeHookPtr = nullptr;
FakePresentFn g_foreignNextPresent = nullptr;

int OrigPresent(int arg) {
    ++g_origPresentCalls;
    return arg + 10;
}

int OurPresentHook(int arg) {
    if (g_ourOverlayActive) {
        ++g_ourPresentCalls;
    }
    const auto orig = g_activePresentHookPtr ? g_activePresentHookPtr->Original<FakePresentFn>()
                                             : nullptr;
    return orig ? orig(arg + (g_ourOverlayActive ? 100 : 0)) : -1;
}

int ForeignPresentHook(int arg) {
    ++g_foreignPresentCalls;
    return g_foreignNextPresent ? g_foreignNextPresent(arg + 1000) : -2;
}

int OrigResize(int w, int h) {
    ++g_origResizeCalls;
    return w * h;
}

int OurResizeHook(int w, int h) {
    ++g_ourResizeCalls;
    const auto orig =
        g_activeResizeHookPtr ? g_activeResizeHookPtr->Original<FakeResizeFn>() : nullptr;
    return orig ? orig(w, h) + 1 : -1;
}

struct ProtectMockState {
    bool failMakeWritable = false;
    int makeWritableCalls = 0;
    int restoreCalls = 0;
    uintptr_t tokenPassedBack = 0;
};

ProtectMockState g_protectState{};

bool MockPageProtect(void* addr, size_t size, bool makeWritable, uintptr_t& stateToken) {
    if (!addr || size != sizeof(void*)) return false;
    if (makeWritable) {
        ++g_protectState.makeWritableCalls;
        if (g_protectState.failMakeWritable) return false;
        stateToken = 0xDEADBEEF1234ULL;
        return true;
    }
    ++g_protectState.restoreCalls;
    g_protectState.tokenPassedBack = stateToken;
    return true;
}

void ResetVtableTestState() {
    g_origPresentCalls = 0;
    g_ourPresentCalls = 0;
    g_foreignPresentCalls = 0;
    g_origResizeCalls = 0;
    g_ourResizeCalls = 0;
    g_ourOverlayActive = true;
    g_activePresentHookPtr = nullptr;
    g_activeResizeHookPtr = nullptr;
    g_foreignNextPresent = nullptr;
    g_protectState = {};
}

void TestSafeVtableHookLifecycle() {
    ResetVtableTestState();

    void* vtable[16]{};
    vtable[8] = reinterpret_cast<void*>(&OrigPresent);
    vtable[13] = reinterpret_cast<void*>(&OrigResize);

    SafeVtableHook presentHook(/*autoUninstall=*/false);
    SafeVtableHook resizeHook(/*autoUninstall=*/false);
    g_activePresentHookPtr = &presentHook;
    g_activeResizeHookPtr = &resizeHook;

    // Invalid argument rejection
    CHECK(presentHook.Install(nullptr, 8, reinterpret_cast<void*>(&OurPresentHook)) ==
          VtableHookStatus::InvalidArguments);
    CHECK(presentHook.Install(vtable, 8, nullptr) == VtableHookStatus::InvalidArguments);
    CHECK(presentHook.Install(vtable, 0, reinterpret_cast<void*>(&OurPresentHook)) ==
          VtableHookStatus::InvalidArguments);  // vtable[0] is nullptr

    // Normal install on indices 8 and 13
    CHECK(presentHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook),
                              &MockPageProtect) == VtableHookStatus::Ok);
    CHECK(resizeHook.Install(vtable, 13, reinterpret_cast<void*>(&OurResizeHook),
                             &MockPageProtect) == VtableHookStatus::Ok);

    CHECK(presentHook.IsInstalled());
    CHECK(resizeHook.IsInstalled());
    CHECK(presentHook.Slot() == &vtable[8]);
    CHECK(presentHook.HookFn() == reinterpret_cast<void*>(&OurPresentHook));
    CHECK(presentHook.Original<FakePresentFn>() == &OrigPresent);
    CHECK(vtable[8] == reinterpret_cast<void*>(&OurPresentHook));
    CHECK(vtable[13] == reinterpret_cast<void*>(&OurResizeHook));
    CHECK(g_protectState.makeWritableCalls == 2);
    CHECK(g_protectState.restoreCalls == 2);
    CHECK(g_protectState.tokenPassedBack == 0xDEADBEEF1234ULL);

    // Double-install prevention on same hook instance
    CHECK(presentHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook)) ==
          VtableHookStatus::AlreadyInstalled);
    CHECK(presentHook.Original<FakePresentFn>() == &OrigPresent);

    // Prevent infinite recursion if a second SafeVtableHook tries to hook the same function again
    SafeVtableHook duplicateHook(/*autoUninstall=*/false);
    CHECK(duplicateHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook)) ==
          VtableHookStatus::AlreadyInstalled);
    CHECK(!duplicateHook.IsInstalled());

    // Invoke through hooked vtable
    const int pRes = reinterpret_cast<FakePresentFn>(vtable[8])(5);
    const int rRes = reinterpret_cast<FakeResizeFn>(vtable[13])(4, 7);
    CHECK(pRes == 115);  // 5 + 100 (our hook) + 10 (orig)
    CHECK(rRes == 29);   // 4 * 7 + 1
    CHECK(g_ourPresentCalls == 1);
    CHECK(g_origPresentCalls == 1);
    CHECK(g_ourResizeCalls == 1);
    CHECK(g_origResizeCalls == 1);

    // Uninstall restores original vtable entries cleanly
    CHECK(presentHook.Uninstall() == VtableHookStatus::Ok);
    CHECK(resizeHook.Uninstall() == VtableHookStatus::Ok);
    CHECK(!presentHook.IsInstalled());
    CHECK(!resizeHook.IsInstalled());
    CHECK(vtable[8] == reinterpret_cast<void*>(&OrigPresent));
    CHECK(vtable[13] == reinterpret_cast<void*>(&OrigResize));
    CHECK(g_protectState.makeWritableCalls == 4);
    CHECK(g_protectState.restoreCalls == 4);

    // Second uninstall is idempotent NotInstalled
    CHECK(presentHook.Uninstall() == VtableHookStatus::NotInstalled);

    // Calling vtable after uninstall bypasses our hook
    CHECK(reinterpret_cast<FakePresentFn>(vtable[8])(5) == 15);
    CHECK(g_ourPresentCalls == 1);
    CHECK(g_origPresentCalls == 2);

    std::printf("PASS: TestSafeVtableHookLifecycle\n");
}

void TestSafeVtableHookProtectFailures() {
    ResetVtableTestState();

    void* vtable[16]{};
    vtable[8] = reinterpret_cast<void*>(&OrigPresent);

    SafeVtableHook hook(/*autoUninstall=*/false);
    g_protectState.failMakeWritable = true;
    CHECK(hook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook), &MockPageProtect) ==
          VtableHookStatus::ProtectFailed);
    CHECK(!hook.IsInstalled());
    CHECK(hook.OriginalRaw() == nullptr);
    CHECK(vtable[8] == reinterpret_cast<void*>(&OrigPresent));

    // Succeed install, then fail protect on uninstall
    g_protectState.failMakeWritable = false;
    CHECK(hook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook), &MockPageProtect) ==
          VtableHookStatus::Ok);
    CHECK(hook.IsInstalled());

    g_protectState.failMakeWritable = true;
    CHECK(hook.Uninstall() == VtableHookStatus::ProtectFailed);
    CHECK(hook.IsInstalled());
    CHECK(vtable[8] == reinterpret_cast<void*>(&OurPresentHook));

    // Recover and uninstall cleanly
    g_protectState.failMakeWritable = false;
    CHECK(hook.Uninstall() == VtableHookStatus::Ok);
    CHECK(!hook.IsInstalled());
    CHECK(vtable[8] == reinterpret_cast<void*>(&OrigPresent));

    std::printf("PASS: TestSafeVtableHookProtectFailures\n");
}

void TestSafeVtableHookForeignOverlayChain() {
    ResetVtableTestState();

    void* vtable[16]{};
    vtable[8] = reinterpret_cast<void*>(&OrigPresent);

    SafeVtableHook presentHook(/*autoUninstall=*/false);
    g_activePresentHookPtr = &presentHook;

    CHECK(presentHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook),
                              &MockPageProtect) == VtableHookStatus::Ok);

    // Simulate Steam Overlay / RTSS hooking vtable[8] AFTER us.
    g_foreignNextPresent = reinterpret_cast<FakePresentFn>(vtable[8]);
    vtable[8] = reinterpret_cast<void*>(&ForeignPresentHook);

    // Chain works: Foreign (+1000) -> Ours (+100) -> Orig (+10).
    CHECK(reinterpret_cast<FakePresentFn>(vtable[8])(1) == 1111);
    CHECK(g_foreignPresentCalls == 1);
    CHECK(g_ourPresentCalls == 1);
    CHECK(g_origPresentCalls == 1);

    const int protBeforeUninstall = g_protectState.makeWritableCalls;

    // Now we uninstall: SafeVtableHook must detect foreign hook and NOT clobber vtable[8]!
    g_ourOverlayActive = false;
    CHECK(presentHook.Uninstall() == VtableHookStatus::ForeignHookChained);
    CHECK(presentHook.WasForeignChained());
    CHECK(!presentHook.IsInstalled());
    CHECK(vtable[8] == reinterpret_cast<void*>(&ForeignPresentHook));
    CHECK(g_protectState.makeWritableCalls == protBeforeUninstall);  // did not touch page protect
    CHECK(presentHook.Original<FakePresentFn>() == &OrigPresent);    // passthrough intact!

    // Subsequent calls through Steam/RTSS continue cleanly in passthrough mode:
    // Foreign (+1000) -> Ours (passthrough +0) -> Orig (+10).
    CHECK(reinterpret_cast<FakePresentFn>(vtable[8])(2) == 1012);
    CHECK(g_foreignPresentCalls == 2);
    CHECK(g_ourPresentCalls == 1);  // our overlay did not draw
    CHECK(g_origPresentCalls == 2);

    std::printf("PASS: TestSafeVtableHookForeignOverlayChain\n");
}

void TestSafeVtableHookRaiiAndAbandon() {
    ResetVtableTestState();

    void* vtable[16]{};
    vtable[8] = reinterpret_cast<void*>(&OrigPresent);

    // RAII auto-uninstall restores on scope exit
    {
        SafeVtableHook scopedHook(/*autoUninstall=*/true);
        CHECK(scopedHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook)) ==
              VtableHookStatus::Ok);
        CHECK(vtable[8] == reinterpret_cast<void*>(&OurPresentHook));
    }
    CHECK(vtable[8] == reinterpret_cast<void*>(&OrigPresent));

    // Abandon detaches without touching vtable memory on destruction (process-exit safety)
    {
        SafeVtableHook exitHook(/*autoUninstall=*/true);
        CHECK(exitHook.Install(vtable, 8, reinterpret_cast<void*>(&OurPresentHook)) ==
              VtableHookStatus::Ok);
        exitHook.Abandon();
        CHECK(!exitHook.IsInstalled());
        CHECK(exitHook.Original<FakePresentFn>() == &OrigPresent);
    }
    // Destructor must not have touched vtable[8] after Abandon()
    CHECK(vtable[8] == reinterpret_cast<void*>(&OurPresentHook));

    std::printf("PASS: TestSafeVtableHookRaiiAndAbandon\n");
}

}  // namespace

int main() {
    TestConfigStoreBasicsAndExceptionSafety();
    TestConfigStoreMultiThreadedStress();
    TestThrottledErrorGuard();
    TestSafeVtableHookLifecycle();
    TestSafeVtableHookProtectFailures();
    TestSafeVtableHookForeignOverlayChain();
    TestSafeVtableHookRaiiAndAbandon();

    if (g_failures > 0) {
        std::fprintf(stderr, "\nFAILED: %d check(s) failed\n", g_failures);
        return 1;
    }
    std::printf("\nALL RUNTIME SAFETY TESTS PASSED\n");
    return 0;
}

// SPDX-License-Identifier: MIT
// Pure C++20 PE64 section parser, MSVC x64 RTTI vtable recovery, and .data singleton /
// g_sslStringPool scanner (platform-independent, strictly read-only).
#pragma once

#include "game/ssl_schema.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

struct PeSectionInfo {
    std::string name;
    uint32_t virtualAddress = 0;
    uint32_t virtualSize = 0;
    uint32_t characteristics = 0;

    bool IsExecutable() const noexcept { return (characteristics & 0x20000000U) != 0; }
};

struct PeImageInfo {
    uintptr_t moduleBase = 0;
    uint32_t sizeOfImage = 0;
    bool valid = false;
    std::vector<PeSectionInfo> sections;

    const PeSectionInfo* FindSection(std::string_view secName) const noexcept;
    bool ContainsCodeAddr(uintptr_t addr) const noexcept;
};

struct RttiVtableResult {
    uint32_t typeDescRva = 0;
    uint32_t colRva = 0;
    uint32_t vtableRva = 0;
    bool found = false;
};

struct NativeCapabilities {
    bool level = false;    // GAME_LOGIC singleton + vtable recovered
    bool truck = false;    // TRUCK_CONTROL + hkpRigidBody vtable recovered
    bool minimap = false;  // MINIMAP_NAVIGATION singleton + vtable recovered
    bool cargo = false;    // TRUCK_CARGOES singleton + vtable recovered
    bool sslPool = false;  // g_sslStringPool slot + heap validated

    bool HasAny() const noexcept {
        return level || truck || minimap || cargo || sslPool;
    }
    int Count() const noexcept {
        return (level ? 1 : 0) + (truck ? 1 : 0) + (minimap ? 1 : 0) +
               (cargo ? 1 : 0) + (sslPool ? 1 : 0);
    }
};

struct PatchFallbackAddresses {
    bool peValid = false;
    bool rttiScanned = false;
    bool validated = false;  // true iff (HasTruckControl() || HasGameLogic()) && HasSslStringPool()

    // Recovered vtable RVAs (from MSVC x64 RTTI)
    uintptr_t truckControlVtableRva = 0;
    uintptr_t gameLogicVtableRva = 0;
    uintptr_t minimapNavVtableRva = 0;
    uintptr_t truckCargoesVtableRva = 0;
    uintptr_t truckAddonModelVtableRva = 0;
    uintptr_t rigidBodyVtableRva = 0;

    // Recovered static singleton pointer slot RVAs in .data
    uintptr_t truckControlSlotRva = 0;
    uintptr_t gameLogicSlotRva = 0;
    uintptr_t minimapNavSlotRva = 0;
    uintptr_t truckCargoesSlotRva = 0;

    // Recovered g_sslStringPool pointer slot RVA in .data & verified heap address
    uintptr_t sslStringPoolSlotRva = 0;
    uintptr_t sslStringPoolPtr = 0;

    std::vector<std::string> diagnostics;

    bool HasTruckControl() const noexcept {
        return truckControlSlotRva != 0 && truckControlVtableRva != 0 && rigidBodyVtableRva != 0;
    }
    bool HasGameLogic() const noexcept {
        return gameLogicSlotRva != 0 && gameLogicVtableRva != 0;
    }
    bool HasMinimapNav() const noexcept {
        return minimapNavSlotRva != 0 && minimapNavVtableRva != 0;
    }
    bool HasTruckCargoes() const noexcept {
        return truckCargoesSlotRva != 0 && truckCargoesVtableRva != 0;
    }
    bool HasSslStringPool() const noexcept {
        return sslStringPoolSlotRva != 0 && sslStringPoolPtr != 0;
    }
    NativeCapabilities Capabilities() const noexcept {
        NativeCapabilities c{};
        c.level = HasGameLogic();
        c.truck = HasTruckControl();
        c.minimap = HasMinimapNav();
        c.cargo = HasTruckCargoes();
        c.sslPool = HasSslStringPool();
        return c;
    }
    void UpdateValidated() noexcept {
        validated = (HasTruckControl() || HasGameLogic()) && HasSslStringPool();
    }
};

// Known MSVC x64 RTTI TypeDescriptor names for SnowRunner native classes.
namespace SnowRunnerRtti {
inline constexpr std::string_view kTruckControl = ".?AVTRUCK_CONTROL@combine@@";
inline constexpr std::string_view kGameLogic = ".?AVGAME_LOGIC@combine@@";
inline constexpr std::string_view kMinimapNavigation = ".?AVMINIMAP_NAVIGATION@combine@@";
inline constexpr std::string_view kTruckCargoes = ".?AVTRUCK_CARGOES@combine@@";
inline constexpr std::string_view kTruckAddonModel = ".?AVTRUCK_ADDON_MODEL@combine@@";
inline constexpr std::string_view kHkpRigidBody = ".?AVhkpRigidBody@@";
}  // namespace SnowRunnerRtti

// Parses PE32+ (x64) section headers starting at moduleBase via readBytes.
bool ParsePe64Sections(uintptr_t moduleBase, const MemoryReadFn& readBytes, PeImageInfo& out);

// Resolves a single MSVC x64 class vtable RVA via:
//   TypeDescriptor (.rdata/.data) -> CompleteObjectLocator (signature==1, offset==0, pSelf check)
//   -> vtable[-1] == &COL -> vtable RVA (with vtable[0] code-range validation).
RttiVtableResult ResolveMsvcRttiVtable(const PeImageInfo& pe, std::string_view typeDescName,
                                       const MemoryReadFn& readBytes);

// Recovers all 6 SnowRunner native vtable RVAs in a single cached .rdata/.data pass.
bool ScanRttiVtables(const PeImageInfo& pe, const MemoryReadFn& readBytes,
                     PatchFallbackAddresses& out);

// Scans .data for static singleton pointer slots whose heap target starts with a recovered
// vtable pointer, and locates g_sslStringPool by confirming "array\0dict\0" + "SaveSystem" +
// "TrackedObjectivesController". Updates inOut.validated strictly without guessing.
bool ScanDataSingletonsAndStringPool(const PeImageInfo& pe, const MemoryReadFn& readBytes,
                                     PatchFallbackAddresses& inOut);

// End-to-end discovery helper: ParsePe64Sections -> ScanRttiVtables -> ScanDataSingletonsAndStringPool.
PatchFallbackAddresses DiscoverPatchFallback(uintptr_t moduleBase, const MemoryReadFn& readBytes);

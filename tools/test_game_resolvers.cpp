// SPDX-License-Identifier: MIT
// Unit tests for dynamic SSL class-info field resolution, PE64/MSVC x64 RTTI vtable &
// singleton discovery, and fail-safe HUD auto-hide decision logic (pure C++20, Linux-runnable).
#include "game/sig_scan.h"
#include "game/ssl_schema.h"
#include "types.h"

#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

namespace {

// Simple synthetic virtual address space for deterministic read-only memory tests.
struct VirtualMem {
    struct Region {
        uintptr_t base = 0;
        std::vector<uint8_t> bytes;
    };
    std::vector<Region> regions;

    uintptr_t AddRegion(uintptr_t base, size_t size) {
        Region r;
        r.base = base;
        r.bytes.assign(size, 0);
        regions.push_back(std::move(r));
        return base;
    }

    bool Write(uintptr_t addr, const void* src, size_t len) {
        for (Region& r : regions) {
            if (addr >= r.base && addr + len <= r.base + r.bytes.size()) {
                std::memcpy(r.bytes.data() + (addr - r.base), src, len);
                return true;
            }
        }
        return false;
    }

    template <typename T>
    void WriteVal(uintptr_t addr, const T& v) {
        const bool ok = Write(addr, &v, sizeof(T));
        assert(ok);
    }

    void WriteCString(uintptr_t addr, const char* s) {
        const bool ok = Write(addr, s, std::strlen(s) + 1);
        assert(ok);
    }

    MemoryReadFn Reader() const {
        return [this](uintptr_t addr, void* dst, size_t len) -> bool {
            if (!dst || len == 0) return false;
            for (const Region& r : regions) {
                if (addr >= r.base && addr + len <= r.base + r.bytes.size()) {
                    std::memcpy(dst, r.bytes.data() + (addr - r.base), len);
                    return true;
                }
            }
            return false;
        };
    }
};

void TestSslClassSchemaParsing() {
    VirtualMem mem;
    constexpr uintptr_t kPoolBase = 0x20000000ULL;
    constexpr uintptr_t kHeapBase = 0x21000000ULL;
    mem.AddRegion(kPoolBase, 0x4000);
    mem.AddRegion(kHeapBase, 0x4000);

    // Populate synthetic g_sslStringPool
    auto addPoolStr = [&](uint32_t off, const char* s) {
        mem.WriteCString(kPoolBase + off, s);
        return off;
    };
    const uint32_t offClassName = addPoolStr(0x0100, "GameSession");
    const uint32_t offMethodName = addPoolStr(0x0120, "OnTick");
    const uint32_t offField0 = addPoolStr(0x0140, "hudMngr");
    const uint32_t offField1 = addPoolStr(0x0160, "truckCollisionController");
    const uint32_t offField2 = addPoolStr(0x0190, "trucksManager");
    const uint32_t offTypeObj = addPoolStr(0x01C0, "HudStateManagerMr");
    const uint32_t offTypeCol = addPoolStr(0x01E0, "TruckCollisionController");
    const uint32_t offTypeTm = addPoolStr(0x0210, "TrucksManager");

    // Property descriptors
    const uintptr_t prop0 = kHeapBase + 0x0100;
    const uintptr_t prop1 = kHeapBase + 0x0140;
    const uintptr_t prop2 = kHeapBase + 0x0180;
    mem.WriteVal<uint32_t>(prop0 + SslClassLayout::kPropTypePoolOff, offTypeObj);
    mem.WriteVal<uint32_t>(prop1 + SslClassLayout::kPropTypePoolOff, offTypeCol);
    mem.WriteVal<uint32_t>(prop2 + SslClassLayout::kPropTypePoolOff, offTypeTm);

    // MemberDesc table: 4 members (member 0 = method, members 1..3 = shifted instance fields)
    const uintptr_t membersPtr = kHeapBase + 0x0400;
    auto writeMember = [&](int idx, uint32_t nameOff, uint32_t flags, uintptr_t propDesc) {
        const uintptr_t a = membersPtr + static_cast<uintptr_t>(idx) * SslClassLayout::kMemberDescSize;
        mem.WriteVal<uint32_t>(a + SslClassLayout::kMemberNamePoolOff, nameOff);
        mem.WriteVal<uint32_t>(a + SslClassLayout::kMemberFlagsOff, flags);
        mem.WriteVal<uint64_t>(a + SslClassLayout::kMemberPropDescOff, propDesc);
    };
    writeMember(0, offMethodName, 0x02U, 0);
    writeMember(1, offField0, 0x05U, prop0);
    writeMember(2, offField1, 0x05U, prop1);
    writeMember(3, offField2, 0x05U, prop2);

    // fieldTable: intentionally shifted indices vs build-26218478 fallbacks!
    // field[0] = trucksManager, field[1] = hudMngr, field[2] = truckCollisionController
    const uintptr_t fieldTablePtr = kHeapBase + 0x0800;
    mem.WriteVal<uint32_t>(fieldTablePtr + 0, 3U);
    mem.WriteVal<uint32_t>(fieldTablePtr + 4, 1U);
    mem.WriteVal<uint32_t>(fieldTablePtr + 8, 2U);

    // sslCLASS_INFO object
    const uintptr_t clsInfo = kHeapBase + 0x1000;
    mem.WriteVal<int32_t>(clsInfo + SslClassLayout::kRefCountOff, 5);
    mem.WriteVal<uint32_t>(clsInfo + SslClassLayout::kFlagsOff, 0x0006U);
    mem.WriteVal<uint32_t>(clsInfo + SslClassLayout::kNamePoolOff, offClassName);
    mem.WriteVal<uint64_t>(clsInfo + SslClassLayout::kVmPtrOff, kHeapBase + 0x0080);
    mem.WriteVal<uint64_t>(clsInfo + SslClassLayout::kMembersPtrOff, membersPtr);
    mem.WriteVal<int32_t>(clsInfo + SslClassLayout::kMemberCountOff, 4);
    mem.WriteVal<int32_t>(clsInfo + SslClassLayout::kMemberCapOff, 4);
    mem.WriteVal<uint64_t>(clsInfo + SslClassLayout::kFieldTablePtrOff, fieldTablePtr);
    mem.WriteVal<int32_t>(clsInfo + SslClassLayout::kNumFieldsOff, 3);
    mem.WriteVal<int32_t>(clsInfo + SslClassLayout::kFieldCapOff, 3);
    mem.WriteVal<uint64_t>(clsInfo + SslClassLayout::kNativeSizeFnOff, 0ULL);

    const MemoryReadFn reader = mem.Reader();

    SslClassSchema schema;
    assert(ParseSslClassSchema(kPoolBase, clsInfo, reader, schema));
    assert(schema.valid);
    assert(schema.className == "GameSession");
    assert(schema.numFields == 3);
    assert(schema.fields.size() == 3);
    assert(schema.fields[0].name == "trucksManager" && schema.fields[0].typeName == "TrucksManager");
    assert(schema.fields[1].name == "hudMngr" && schema.fields[1].typeName == "HudStateManagerMr");
    assert(schema.fields[2].name == "truckCollisionController" &&
           schema.fields[2].typeName == "TruckCollisionController");

    // Verify SslFieldCache resolves shifted indices dynamically & tracks audit metrics
    SslFieldCache cache(kPoolBase);
    bool live = false;
    const int hudIdx = cache.ResolveField(clsInfo, SslFields::kGameSessionHudMngr, reader, &live);
    assert(live && hudIdx == 1);  // shifted from build-26218478 fallback 48!
    const int colIdx =
        cache.ResolveField(clsInfo, SslFields::kGameSessionTruckCollisionCtrl, reader, &live);
    assert(live && colIdx == 2);  // shifted from 69!
    const int missingIdx =
        cache.ResolveField(clsInfo, "nonExistentFutureField", 77, reader, &live, "GameSession");
    assert(!live && missingIdx == 77);  // clean fallback!

    const auto audit = cache.SnapshotAudit();
    assert(audit.size() == 3);
    bool sawShifted = false;
    for (const auto& a : audit) {
        if (a.fieldName == "hudMngr") {
            assert(a.resolvedLive && a.indexShifted && a.resolvedIndex == 1 &&
                   a.fallbackIndex == 48);
            sawShifted = true;
        }
    }
    assert(sawShifted);

    // Out-of-bounds / corrupt class descriptor must be rejected safely
    const uintptr_t badCls = kHeapBase + 0x2000;
    mem.WriteVal<int32_t>(badCls + SslClassLayout::kRefCountOff, 1);
    mem.WriteVal<uint32_t>(badCls + SslClassLayout::kNamePoolOff, offClassName);
    mem.WriteVal<uint64_t>(badCls + SslClassLayout::kMembersPtrOff, membersPtr);
    mem.WriteVal<int32_t>(badCls + SslClassLayout::kMemberCountOff, 999999);  // > kMaxMembers
    mem.WriteVal<uint64_t>(badCls + SslClassLayout::kFieldTablePtrOff, fieldTablePtr);
    mem.WriteVal<int32_t>(badCls + SslClassLayout::kNumFieldsOff, 3);
    SslClassSchema badSchema;
    assert(!ParseSslClassSchema(kPoolBase, badCls, reader, badSchema));
    assert(!badSchema.valid);

    std::cout << "[PASS] Dynamic SSL class-info schema parser & field-name cache\n";
}

void TestPe64AndMsvcRttiFallback() {
    VirtualMem mem;
    constexpr uintptr_t kModBase = 0x140000000ULL;
    constexpr uint32_t kSizeOfImage = 0x10000U;
    constexpr uint32_t kTextRva = 0x1000U;
    constexpr uint32_t kRdataRva = 0x4000U;
    constexpr uint32_t kDataRva = 0x8000U;
    mem.AddRegion(kModBase, kSizeOfImage);

    // Heap allocations outside PE image
    constexpr uintptr_t kHeapInstBase = 0x30000000ULL;
    constexpr uintptr_t kPoolHeapBase = 0x31000000ULL;
    mem.AddRegion(kHeapInstBase, 0x10000);
    mem.AddRegion(kPoolHeapBase, 0x4000);

    // Write valid PE64 DOS + NT + 3 section headers (.text, .rdata, .data)
    mem.WriteVal<uint16_t>(kModBase + 0x00, 0x5A4DU);  // MZ
    constexpr uint32_t kLfanew = 0x80U;
    mem.WriteVal<uint32_t>(kModBase + 0x3C, kLfanew);
    mem.WriteVal<uint32_t>(kModBase + kLfanew + 0x00, 0x00004550U);  // PE\0\0
    mem.WriteVal<uint16_t>(kModBase + kLfanew + 0x04, 0x8664U);      // AMD64
    mem.WriteVal<uint16_t>(kModBase + kLfanew + 0x06, 3U);           // 3 sections
    constexpr uint16_t kOptSize = 0xF0U;
    mem.WriteVal<uint16_t>(kModBase + kLfanew + 0x14, kOptSize);
    mem.WriteVal<uint16_t>(kModBase + kLfanew + 0x18, 0x020BU);      // PE32+
    mem.WriteVal<uint32_t>(kModBase + kLfanew + 0x50, kSizeOfImage);

    auto writeSection = [&](int idx, const char* name, uint32_t va, uint32_t vsz, uint32_t chars) {
        const uintptr_t secAddr = kModBase + kLfanew + 0x18ULL + kOptSize + static_cast<uintptr_t>(idx) * 0x28ULL;
        char nameBuf[8]{};
        const size_t nlen = std::min<size_t>(std::strlen(name), 8);
        std::memcpy(nameBuf, name, nlen);
        mem.Write(secAddr, nameBuf, 8);
        mem.WriteVal<uint32_t>(secAddr + 0x08, vsz);
        mem.WriteVal<uint32_t>(secAddr + 0x0C, va);
        mem.WriteVal<uint32_t>(secAddr + 0x10, vsz);
        mem.WriteVal<uint32_t>(secAddr + 0x24, chars);
    };
    writeSection(0, ".text", kTextRva, 0x3000U, 0x60000020U);   // EXEC|READ|CODE
    writeSection(1, ".rdata", kRdataRva, 0x4000U, 0x40000040U); // READ|INIT
    writeSection(2, ".data", kDataRva, 0x4000U, 0xC0000040U);   // READ|WRITE|INIT

    // Helper to synthesize MSVC x64 RTTI TypeDescriptor + CompleteObjectLocator + vtable
    uint32_t rdataCursor = kRdataRva + 0x100U;
    uint32_t textFnCursor = kTextRva + 0x100U;
    auto emitRttiClass = [&](std::string_view typeName) -> uint32_t {
        rdataCursor = (rdataCursor + 15U) & ~15U;
        const uint32_t tdRva = rdataCursor;
        mem.WriteVal<uint64_t>(kModBase + tdRva + 0x00, kModBase + kRdataRva);
        mem.WriteVal<uint64_t>(kModBase + tdRva + 0x08, 0ULL);
        mem.Write(kModBase + tdRva + 0x10, typeName.data(), typeName.size());
        mem.WriteVal<uint8_t>(kModBase + tdRva + 0x10 + typeName.size(), 0);
        rdataCursor += static_cast<uint32_t>(0x10 + typeName.size() + 1);
        rdataCursor = (rdataCursor + 15U) & ~15U;

        const uint32_t classDescRva = rdataCursor;
        rdataCursor += 0x20U;

        const uint32_t colRva = rdataCursor;
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x00, 1U);  // x64 signature
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x04, 0U);  // offset
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x08, 0U);  // cdOffset
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x0C, tdRva);
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x10, classDescRva);
        mem.WriteVal<uint32_t>(kModBase + colRva + 0x14, colRva);  // pSelf
        rdataCursor += 0x20U;

        // vtable[-1] = &COL, vtable[0] = code function inside .text
        const uint32_t metaRva = rdataCursor;
        const uint32_t vtRva = metaRva + 8U;
        mem.WriteVal<uint64_t>(kModBase + metaRva, kModBase + colRva);
        mem.WriteVal<uint64_t>(kModBase + vtRva, kModBase + textFnCursor);
        textFnCursor += 0x20U;
        rdataCursor += 0x20U;
        return vtRva;
    };

    const uint32_t vtTC = emitRttiClass(SnowRunnerRtti::kTruckControl);
    const uint32_t vtGL = emitRttiClass(SnowRunnerRtti::kGameLogic);
    const uint32_t vtMM = emitRttiClass(SnowRunnerRtti::kMinimapNavigation);
    const uint32_t vtCG = emitRttiClass(SnowRunnerRtti::kTruckCargoes);
    const uint32_t vtAD = emitRttiClass(SnowRunnerRtti::kTruckAddonModel);
    const uint32_t vtRB = emitRttiClass(SnowRunnerRtti::kHkpRigidBody);

    // Synthesize live heap instances for TRUCK_CONTROL -> vehicle -> hkpRigidBody & GAME_LOGIC
    const uintptr_t tcInst = kHeapInstBase + 0x0100;
    const uintptr_t vehInst = kHeapInstBase + 0x1000;
    const uintptr_t rbInst = kHeapInstBase + 0x2000;
    const uintptr_t glInst = kHeapInstBase + 0x3000;
    const uintptr_t glLvlStr = kHeapInstBase + 0x3800;
    const uintptr_t mmInst = kHeapInstBase + 0x4000;
    const uintptr_t cgInst = kHeapInstBase + 0x4200;

    mem.WriteVal<uint64_t>(tcInst, kModBase + vtTC);
    mem.WriteVal<uint64_t>(tcInst + 0x08, vehInst);
    mem.WriteVal<uint64_t>(vehInst + 0x5D0, rbInst);
    mem.WriteVal<uint64_t>(rbInst, kModBase + vtRB);

    mem.WriteVal<uint64_t>(glInst, kModBase + vtGL);
    mem.WriteCString(glLvlStr, "level_us_02_04_new");
    mem.WriteVal<uint64_t>(glInst + 0x698, 18ULL);
    mem.WriteVal<uint64_t>(glInst + 0x6A0, glLvlStr);

    mem.WriteVal<uint64_t>(mmInst, kModBase + vtMM);
    mem.WriteVal<uint64_t>(cgInst, kModBase + vtCG);

    // Synthesize g_sslStringPool region containing required tokens
    const char poolInit[] = "\0array\0dict\0SaveSystem\0TrackedObjectivesController\0";
    mem.Write(kPoolHeapBase + 0x200, poolInit, sizeof(poolInit));

    // Place singleton & pool pointers in .data
    constexpr uint32_t kTcSlotRva = kDataRva + 0x0100U;
    constexpr uint32_t kGlSlotRva = kDataRva + 0x0120U;
    constexpr uint32_t kMmSlotRva = kDataRva + 0x0140U;
    constexpr uint32_t kCgSlotRva = kDataRva + 0x0160U;
    constexpr uint32_t kPoolSlotRva = kDataRva + 0x0200U;
    mem.WriteVal<uint64_t>(kModBase + kTcSlotRva, tcInst);
    mem.WriteVal<uint64_t>(kModBase + kGlSlotRva, glInst);
    mem.WriteVal<uint64_t>(kModBase + kMmSlotRva, mmInst);
    mem.WriteVal<uint64_t>(kModBase + kCgSlotRva, cgInst);
    mem.WriteVal<uint64_t>(kModBase + kPoolSlotRva, kPoolHeapBase);

    const MemoryReadFn reader = mem.Reader();
    const PatchFallbackAddresses found = DiscoverPatchFallback(kModBase, reader);
    assert(found.peValid);
    assert(found.rttiScanned);
    assert(found.validated);
    assert(found.truckControlVtableRva == vtTC);
    assert(found.gameLogicVtableRva == vtGL);
    assert(found.minimapNavVtableRva == vtMM);
    assert(found.truckCargoesVtableRva == vtCG);
    assert(found.truckAddonModelVtableRva == vtAD);
    assert(found.rigidBodyVtableRva == vtRB);
    assert(found.truckControlSlotRva == kTcSlotRva);
    assert(found.gameLogicSlotRva == kGlSlotRva);
    assert(found.minimapNavSlotRva == kMmSlotRva);
    assert(found.truckCargoesSlotRva == kCgSlotRva);
    assert(found.sslStringPoolSlotRva == kPoolSlotRva);
    assert(found.sslStringPoolPtr == kPoolHeapBase);

    // Negative test: missing g_sslStringPool must NOT validate!
    mem.WriteVal<uint64_t>(kModBase + kPoolSlotRva, 0ULL);
    const PatchFallbackAddresses noPool = DiscoverPatchFallback(kModBase, reader);
    assert(noPool.peValid && noPool.rttiScanned);
    assert(!noPool.HasSslStringPool());
    assert(!noPool.validated);

    std::cout << "[PASS] PE64 + MSVC x64 RTTI vtable & singleton fallback scanner\n";
}

void TestShouldAutoHideHudMatrix() {
    Config cfg;
    GameState gs;

    // Fail-safe: when uiStateKnown is false, NEVER auto-hide even if flags are set
    cfg.autoHideInMenus = true;
    gs.uiStateKnown = false;
    gs.inMapScreen = true;
    gs.inMenuOrGarage = true;
    gs.inPhotoMode = true;
    gs.hudVisibleInGame = false;
    assert(!ShouldAutoHideHud(cfg, gs));

    // Normal in-game driving: visible
    gs.uiStateKnown = true;
    gs.inMapScreen = false;
    gs.inMenuOrGarage = false;
    gs.inPhotoMode = false;
    gs.hudVisibleInGame = true;
    assert(!ShouldAutoHideHud(cfg, gs));

    // Map screen open -> hide
    gs.inMapScreen = true;
    assert(ShouldAutoHideHud(cfg, gs));
    gs.inMapScreen = false;

    // Pause/garage menu -> hide
    gs.inMenuOrGarage = true;
    assert(ShouldAutoHideHud(cfg, gs));
    gs.inMenuOrGarage = false;

    // Photo mode -> hide
    gs.inPhotoMode = true;
    assert(ShouldAutoHideHud(cfg, gs));
    gs.inPhotoMode = false;

    // Game HUD disabled (cutscene / hidden UI) -> hide
    gs.hudVisibleInGame = false;
    assert(ShouldAutoHideHud(cfg, gs));
    gs.hudVisibleInGame = true;

    // Loading screen / map transition -> hide
    gs.inLoadingScreen = true;
    assert(ShouldAutoHideHud(cfg, gs));
    gs.inLoadingScreen = false;

    // User disabled autoHideInMenus -> always visible
    cfg.autoHideInMenus = false;
    gs.inMapScreen = true;
    gs.inMenuOrGarage = true;
    gs.inPhotoMode = true;
    gs.inLoadingScreen = true;
    assert(!ShouldAutoHideHud(cfg, gs));

    std::cout << "[PASS] ShouldAutoHideHud fail-safe decision matrix\n";
}

void TestNormalizeTruckIntegrity() {
    // Live PC probe case: uninitialized TruckInfoPanelValueViewData (val=0, min=0, max=0)
    // MUST return < 0 (unknown), NEVER 0.0f (destroyed truck).
    assert(NormalizeTruckIntegrity(0.0f, 0.0f, 0.0f, true, true, true) < 0.0f);
    assert(NormalizeTruckIntegrity(0.5f, 0.0f, 0.0f, true, true, true) < 0.0f);
    assert(NormalizeTruckIntegrity(0.0f, 10.0f, 10.0f, true, true, true) < 0.0f);
    assert(NormalizeTruckIntegrity(0.0f, 0.0f, 100.0f, false, true, true) < 0.0f);

    // Valid range normalization & clamping
    const float n75 = NormalizeTruckIntegrity(75.0f, 0.0f, 100.0f, true, true, true);
    assert(std::fabs(n75 - 0.75f) < 1e-4f);
    const float n30 = NormalizeTruckIntegrity(50.0f, 20.0f, 120.0f, true, true, true);
    assert(std::fabs(n30 - 0.30f) < 1e-4f);
    const float nClampHi = NormalizeTruckIntegrity(150.0f, 0.0f, 100.0f, true, true, true);
    assert(std::fabs(nClampHi - 1.0f) < 1e-4f);
    const float nNoMin = NormalizeTruckIntegrity(40.0f, 0.0f, 80.0f, true, false, true);
    assert(std::fabs(nNoMin - 0.50f) < 1e-4f);

    std::cout << "[PASS] NormalizeTruckIntegrity zero-max guard & range normalization\n";
}

void TestSplitHudCargoSlotCapacity() {
    // 1. Solo 2-slot truck (no trailer)
    {
        const auto sp = SplitHudCargoSlotCapacity({1, 1}, {0, 1}, {true, true}, true, false, 0, 0);
        assert(sp.truckSlots == 2 && sp.trailerSlots == 0);
    }
    // 2. Tractor + 5-slot semitrailer (truckHasSlots=false, trailerHasSlots=true)
    {
        const auto sp = SplitHudCargoSlotCapacity({1, 1, 1, 1, 1}, {0, 1, 2, 3, 4},
                                                  {true, true, true, true, true}, false, true, 0,
                                                  0);
        assert(sp.truckSlots == 0 && sp.trailerSlots == 5);
    }
    // 3. 2-slot truck + 2-slot trailer with cargoShift reset [0, 1, 0, 1]
    {
        const auto sp = SplitHudCargoSlotCapacity({1, 1, 1, 1}, {0, 1, 0, 1},
                                                  {true, true, true, true}, true, true, 0, 0);
        assert(sp.truckSlots == 2 && sp.trailerSlots == 2);
    }
    // 4. Live session case: 2-slot derry_savior + 2-slot trailer with monotonic shifts + cached solo cap
    {
        const auto sp = SplitHudCargoSlotCapacity({1, 1, 1, 1}, {0, 1, 2, 3},
                                                  {true, true, true, true}, true, true, 2, 0);
        assert(sp.truckSlots == 2 && sp.trailerSlots == 2);
    }
    // 5. Trailer name hint fallback
    {
        assert(InferTrailerSlotsFromName("trailer_flatbed_2") == 2);
        assert(InferTrailerSlotsFromName("semitrailer_flatbed_5") == 5);
        assert(InferTrailerSlotsFromName("trailer_ramped_flatbed_4") == 4);
        assert(InferTrailerSlotsFromName("trailer_fuel_2") == 0);
        assert(InferTrailerSlotsFromName("trailer_log_carrier_medium") == 0);
        const auto sp = SplitHudCargoSlotCapacity({1, 1, 1, 1}, {0, 1, 2, 3},
                                                  {true, true, true, true}, true, true, 0,
                                                  InferTrailerSlotsFromName("trailer_flatbed_2"));
        assert(sp.truckSlots == 2 && sp.trailerSlots == 2);
    }

    std::cout << "[PASS] SplitHudCargoSlotCapacity & InferTrailerSlotsFromName\n";
}

void TestOnboardCargoEnvelopeAndHudDebounce() {
    // Loose cargo riding on the rig is kept; off-bed loose cargo is stripped while packed stays.
    const CarriedCargo bed{"CargoWoodenPlanks", 1, 2, 3.0f};
    const CarriedCargo bedEff = SanitizeOnboardCarriedCargo(bed);
    assert(bedEff.packedCount == 1 && bedEff.looseCount == 2 && bedEff.total() == 3);
    const CarriedCargo offBed{"CargoWoodenPlanks", 1, 2, 10.0f};
    const CarriedCargo offEff = SanitizeOnboardCarriedCargo(offBed);
    assert(offEff.packedCount == 1 && offEff.looseCount == 0 && offEff.total() == 1);
    const CarriedCargo craneHeld{"CargoWoodenPlanks", 0, 1, 0.0f};
    assert(SanitizeOnboardCarriedCargo(craneHeld).total() == 1);
    // Loose cargo qualified through the truck+trailer rig envelope survives sanitization even
    // when its scalar distance from the tractor exceeds the 6.5m bed sphere.
    CarriedCargo trailerLoose{"CargoLogsMedium", 1, 1, 12.0f};
    trailerLoose.rigEnvelope = true;
    assert(SanitizeOnboardCarriedCargo(trailerLoose).looseCount == 1);

    // Degenerate marker decodes (every marker at the same constant) must be rejected.
    assert(!AreMarkerPositionsDegenerate(std::vector<Vec3>{}));
    assert(!AreMarkerPositionsDegenerate(std::vector<Vec3>{Vec3{0.0f, 0.0f, 39.9f}}));
    assert(AreMarkerPositionsDegenerate(std::vector<Vec3>{
        Vec3{0.0f, 0.0f, 39.9f}, Vec3{0.0f, 0.0f, 39.9f}, Vec3{0.0f, 0.0f, 39.9f}}));
    assert(!AreMarkerPositionsDegenerate(
        std::vector<Vec3>{Vec3{0.0f, 0.0f, 39.9f}, Vec3{1.0f, 0.0f, 39.9f}}));

    // Rig envelope: attached trailer covers strapped logs behind the tractor; without a trailer
    // only the tight bed sphere applies. 6 strapped logs = 2 loads, minus HUD packed = loose.
    const Vec3 truckPos{0.0f, 0.0f, 0.0f};
    const Vec3 forward{1.0f, 0.0f, 0.0f};
    assert(IsPointInRigLooseEnvelope(Vec3{3.0f, 0.0f, 0.0f}, truckPos, forward, false));
    assert(!IsPointInRigLooseEnvelope(Vec3{-10.0f, 1.0f, 0.0f}, truckPos, forward, false));
    assert(IsPointInRigLooseEnvelope(Vec3{-10.0f, 1.0f, 0.0f}, truckPos, forward, true));
    assert(IsPointInRigLooseEnvelope(Vec3{-16.0f, 2.0f, 3.0f}, truckPos, forward, true));
    assert(!IsPointInRigLooseEnvelope(Vec3{-10.0f, 1.0f, 8.0f}, truckPos, forward, true));
    // Tightened trailer box rejects roadside piles wider than the trailer bed.
    assert(!IsPointInRigLooseEnvelope(Vec3{-10.0f, 1.0f, 4.0f}, truckPos, forward, true));
    assert(!IsPointInRigLooseEnvelope(Vec3{-16.5f, 1.0f, 0.0f}, truckPos, forward, true));
    assert(ComputeLooseLogLoadsOnRig(6, 1) == 1);
    assert(ComputeLooseLogLoadsOnRig(6, 2) == 0);
    assert(ComputeLooseLogLoadsOnRig(6, 0) == 2);
    assert(ComputeLooseLogLoadsOnRig(3, 1) == 0);

    // HUD empty-read debounce: one transient placeholder tick must not clear packed state.
    HudEmptyReadDebouncer deb;
    const HudSlotTopologyKey topoA{0x1000, 2, 4, true, 2, 2};
    const HudSlotTopologyKey topoB{0x1000, 1, 3, true, 1, 2};  // slot-pool rebuild tick
    assert(!deb.Observe(topoA, 0));  // first empty read: not confirmed yet
    assert(deb.Observe(topoA, 0));   // second stable empty read: confirmed
    assert(!deb.Observe(topoB, 0));  // topology changed: streak restarts
    assert(!deb.Observe(topoA, 0));  // topology changed back: still needs 2 stable reads
    assert(deb.Observe(topoA, 0));
    assert(!deb.Observe(topoA, 1));  // occupied reset
    assert(!deb.Observe(topoA, 0));
    assert(deb.Observe(topoA, 0));
    std::cout << "[PASS] Onboard cargo envelope & HUD empty-read debounce\n";
}

void TestNativeCapabilitiesDegradation() {
    PatchFallbackAddresses a;
    assert(!a.Capabilities().HasAny());
    assert(a.Capabilities().Count() == 0);

    // Partial patch survival: only TRUCK_CONTROL + hkpRigidBody recovered (no SSL pool yet)
    a.truckControlSlotRva = 0x1000;
    a.truckControlVtableRva = 0x2000;
    a.rigidBodyVtableRva = 0x3000;
    a.UpdateValidated();
    assert(!a.validated);  // Full validation still needs sslPool
    const NativeCapabilities c1 = a.Capabilities();
    assert(c1.HasAny());
    assert(c1.truck && !c1.level && !c1.minimap && !c1.cargo && !c1.sslPool);
    assert(c1.Count() == 1);

    // Add GAME_LOGIC + g_sslStringPool -> validated becomes true and count==3
    a.gameLogicSlotRva = 0x1010;
    a.gameLogicVtableRva = 0x2010;
    a.sslStringPoolSlotRva = 0x1020;
    a.sslStringPoolPtr = 0x7FF00010000ULL;
    a.UpdateValidated();
    assert(a.validated);
    const NativeCapabilities c2 = a.Capabilities();
    assert(c2.truck && c2.level && c2.sslPool && !c2.minimap && !c2.cargo);
    assert(c2.Count() == 3);

    std::cout << "[PASS] NativeCapabilities per-subsystem graceful degradation\n";
}

}  // namespace

int main() {
    TestSslClassSchemaParsing();
    TestPe64AndMsvcRttiFallback();
    TestShouldAutoHideHudMatrix();
    TestNormalizeTruckIntegrity();
    TestSplitHudCargoSlotCapacity();
    TestOnboardCargoEnvelopeAndHudDebounce();
    TestNativeCapabilitiesDegradation();
    std::cout << "ALL Phase 4A game resolver tests PASSED!\n";
    return 0;
}

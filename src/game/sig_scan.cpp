// SPDX-License-Identifier: MIT
#include "game/sig_scan.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <unordered_map>
#include <unordered_set>

namespace {

constexpr uint16_t kDosMagic = 0x5A4D;          // "MZ"
constexpr uint32_t kPeSignature = 0x00004550U;  // "PE\0\0"
constexpr uint16_t kMachineAmd64 = 0x8664;
constexpr uint16_t kOptMagicPe32Plus = 0x020B;
constexpr uint32_t kMaxImageSize = 512u << 20;     // 512 MiB
constexpr uint32_t kMaxSectionRead = 48u << 20;    // 48 MiB
constexpr uint32_t kSectionChunkBytes = 1u << 20;  // 1 MiB

// Reads up to maxBytes from addr, stepping down gracefully if the tail of the range is unmapped.
size_t ReadBoundedPrefix(uintptr_t addr, uint8_t* dst, size_t maxBytes,
                         const MemoryReadFn& readBytes) {
    if (!readBytes || !IsValidUserAddr(addr) || maxBytes == 0) return 0;
    if (readBytes(addr, dst, maxBytes)) return maxBytes;

    size_t got = 0;
    constexpr size_t kSteps[] = {65536, 4096, 256, 64, 16};
    for (size_t step : kSteps) {
        if (step >= maxBytes && got == 0) continue;
        while (got + step <= maxBytes) {
            if (!readBytes(addr + got, dst + got, step)) break;
            got += step;
        }
    }
    return got;
}

bool ReadSectionBytes(uintptr_t moduleBase, const PeSectionInfo& sec,
                      const MemoryReadFn& readBytes, std::vector<uint8_t>& out) {
    out.clear();
    if (!readBytes || sec.virtualSize == 0 || sec.virtualSize > kMaxSectionRead) return false;
    const uintptr_t secBase = moduleBase + static_cast<uintptr_t>(sec.virtualAddress);
    if (!IsValidUserAddr(secBase)) return false;

    out.resize(sec.virtualSize);
    size_t filled = 0;
    for (size_t off = 0; off < sec.virtualSize; off += kSectionChunkBytes) {
        const size_t want = std::min<size_t>(kSectionChunkBytes, sec.virtualSize - off);
        if (readBytes(secBase + off, out.data() + off, want)) {
            filled = off + want;
        } else {
            // Step down to 4 KiB pages on partial/unmapped section tail.
            const size_t tail = ReadBoundedPrefix(secBase + off, out.data() + off, want, readBytes);
            filled = off + tail;
            break;
        }
    }
    out.resize(filled);
    return !out.empty();
}

bool ContainsBytes(const uint8_t* haystack, size_t hLen, const char* needle, size_t nLen) noexcept {
    if (!haystack || !needle || nLen == 0 || hLen < nLen) return false;
    for (size_t i = 0; i + nLen <= hLen; ++i) {
        if (haystack[i] == static_cast<uint8_t>(needle[0]) &&
            std::memcmp(haystack + i, needle, nLen) == 0) {
            return true;
        }
    }
    return false;
}

bool ContainsNullDelimitedToken(const uint8_t* buf, size_t len, std::string_view token) noexcept {
    if (!buf || token.empty() || len < token.size() + 1) return false;
    const size_t tlen = token.size();
    for (size_t i = 0; i + tlen < len; ++i) {
        if (i > 0 && buf[i - 1] != 0) continue;
        if (buf[i + tlen] != 0) continue;
        if (buf[i] == static_cast<uint8_t>(token[0]) &&
            std::memcmp(buf + i, token.data(), tlen) == 0) {
            return true;
        }
    }
    return false;
}

// Resolves a single TypeDescriptor -> COL -> vtable from pre-read .rdata and optional .data buffers.
RttiVtableResult ResolveRttiFromBuffers(const PeImageInfo& pe, const PeSectionInfo& rdataSec,
                                        const std::vector<uint8_t>& rdataBuf,
                                        const PeSectionInfo* dataSec,
                                        const std::vector<uint8_t>& dataBuf,
                                        std::string_view typeDescName) {
    RttiVtableResult res;
    if (typeDescName.empty() || rdataBuf.size() < 0x20) return res;

    std::vector<uint32_t> tdCandidates;
    auto scanForTypeDesc = [&](const PeSectionInfo& sec, const std::vector<uint8_t>& buf) {
        const size_t nLen = typeDescName.size();
        if (buf.size() < 0x10 + nLen + 1) return;
        for (size_t pos = 0x10; pos + nLen < buf.size(); ++pos) {
            if (buf[pos] != static_cast<uint8_t>(typeDescName[0])) continue;
            if (buf[pos + nLen] != 0) continue;
            if (std::memcmp(buf.data() + pos, typeDescName.data(), nLen) == 0) {
                const uint32_t tdRva =
                    sec.virtualAddress + static_cast<uint32_t>(pos - 0x10);
                // TypeDescriptor is pointer-aligned (8 bytes on x64).
                if ((tdRva & 7U) == 0) {
                    tdCandidates.push_back(tdRva);
                }
            }
        }
    };

    // MSVC may emit TypeDescriptor in .data (writable spare field) or .rdata; scan both.
    scanForTypeDesc(rdataSec, rdataBuf);
    if (dataSec != nullptr && !dataBuf.empty()) {
        scanForTypeDesc(*dataSec, dataBuf);
    }
    if (tdCandidates.empty()) return res;

    // Follow each TypeDescriptor candidate -> MSVC x64 RTTICompleteObjectLocator in .rdata:
    //   +0x00 uint32 signature == 1 (x64 RVA-based RTTI)
    //   +0x04 uint32 offset == 0    (primary vtable)
    //   +0x08 uint32 cdOffset == 0
    //   +0x0C uint32 pTypeDescriptor == tdRva
    //   +0x10 uint32 pClassDescriptor (valid RVA within image)
    //   +0x14 uint32 pSelf == colRva
    for (uint32_t tdRva : tdCandidates) {
        std::vector<uint32_t> colCandidates;
        for (size_t off = 0; off + 0x18 <= rdataBuf.size(); off += 4) {
            uint32_t pType = 0;
            std::memcpy(&pType, rdataBuf.data() + off + 0x0C, 4);
            if (pType != tdRva) continue;

            uint32_t sig = 0, vOff = 0, cdOff = 0, pClass = 0, pSelf = 0;
            std::memcpy(&sig, rdataBuf.data() + off + 0x00, 4);
            std::memcpy(&vOff, rdataBuf.data() + off + 0x04, 4);
            std::memcpy(&cdOff, rdataBuf.data() + off + 0x08, 4);
            std::memcpy(&pClass, rdataBuf.data() + off + 0x10, 4);
            std::memcpy(&pSelf, rdataBuf.data() + off + 0x14, 4);

            const uint32_t colRva = rdataSec.virtualAddress + static_cast<uint32_t>(off);
            if (sig != 1U || vOff != 0U || cdOff != 0U) continue;
            if (pClass < 0x1000U || pClass >= pe.sizeOfImage) continue;
            if (pSelf != colRva) continue;
            colCandidates.push_back(colRva);
        }

        for (uint32_t colRva : colCandidates) {
            const uint64_t colAddr =
                static_cast<uint64_t>(pe.moduleBase) + static_cast<uint64_t>(colRva);
            uint32_t fallbackVtRva = 0;
            for (size_t off = 0; off + 0x10 <= rdataBuf.size(); off += 8) {
                uint64_t metaPtr = 0;
                std::memcpy(&metaPtr, rdataBuf.data() + off, 8);
                if (metaPtr != colAddr) continue;

                uint64_t fn0 = 0;
                std::memcpy(&fn0, rdataBuf.data() + off + 8, 8);
                const uintptr_t fn0Ptr = static_cast<uintptr_t>(fn0);
                if (fn0Ptr < pe.moduleBase ||
                    fn0Ptr >= pe.moduleBase + static_cast<uintptr_t>(pe.sizeOfImage)) {
                    continue;
                }
                const uint32_t vtRva = rdataSec.virtualAddress + static_cast<uint32_t>(off + 8);
                if (pe.ContainsCodeAddr(fn0Ptr)) {
                    res.typeDescRva = tdRva;
                    res.colRva = colRva;
                    res.vtableRva = vtRva;
                    res.found = true;
                    return res;
                }
                if (fallbackVtRva == 0) fallbackVtRva = vtRva;
            }
            if (fallbackVtRva != 0) {
                res.typeDescRva = tdRva;
                res.colRva = colRva;
                res.vtableRva = fallbackVtRva;
                res.found = true;
                return res;
            }
        }
    }
    return res;
}

bool LooksLikeGameLogicLevelString(uintptr_t instPtr, const MemoryReadFn& readBytes) {
    uint64_t len = 0;
    uintptr_t textPtr = 0;
    if (!readBytes(instPtr + 0x698, &len, sizeof(len)) || len < 6 || len > 63) return false;
    if (!readBytes(instPtr + 0x6A0, &textPtr, sizeof(textPtr)) || !IsValidUserAddr(textPtr)) {
        return false;
    }
    char buf[64]{};
    if (!readBytes(textPtr, buf, static_cast<size_t>(len))) return false;
    return std::memcmp(buf, "level_", 6) == 0;
}

bool LooksLikeTruckControlInstance(uintptr_t instPtr, uintptr_t rigidBodyVtable,
                                   const MemoryReadFn& readBytes) {
    uintptr_t veh = 0;
    if (!readBytes(instPtr + 0x08, &veh, sizeof(veh))) return false;
    if (veh == 0) return true;  // Valid in menu/garage when no vehicle is active
    if (!IsValidUserPtr(veh)) return false;
    if (rigidBodyVtable == 0) return true;
    uintptr_t rb = 0;
    if (!readBytes(veh + 0x5D0, &rb, sizeof(rb)) || !IsValidUserPtr(rb)) return false;
    uintptr_t rbVt = 0;
    return readBytes(rb, &rbVt, sizeof(rbVt)) && rbVt == rigidBodyVtable;
}

bool VerifySslStringPoolRegion(uintptr_t candPtr, const MemoryReadFn& readBytes) {
    if (!IsValidUserPtr(candPtr)) return false;

    // Fast pre-check: "array\0dict\0" (or both NUL-delimited "array" & "dict") sits in the
    // first 4 KiB of SnowRunner's g_sslStringPool (+0x210 / +0x216 on build 26218478).
    uint8_t head[4096]{};
    const size_t headGot = ReadBoundedPrefix(candPtr, head, sizeof(head), readBytes);
    if (headGot < 16) return false;

    static constexpr char kArrayDict[] = "array\0dict\0";
    const bool hasArrayDict =
        ContainsBytes(head, headGot, kArrayDict, sizeof(kArrayDict) - 1) ||
        (ContainsNullDelimitedToken(head, headGot, "array") &&
         ContainsNullDelimitedToken(head, headGot, "dict"));
    if (!hasArrayDict) return false;

    bool foundSaveSystem = ContainsNullDelimitedToken(head, headGot, "SaveSystem");
    bool foundTrackedCtrl =
        ContainsNullDelimitedToken(head, headGot, "TrackedObjectivesController");
    if (foundSaveSystem && foundTrackedCtrl) return true;

    // Confirm deeper in the pool (up to 8 MiB, 1 MiB chunks with 128-byte overlap).
    constexpr size_t kMaxScan = 8u << 20;
    constexpr size_t kChunk = 1u << 20;
    constexpr size_t kOverlap = 128;
    std::vector<uint8_t> buf(kChunk + kOverlap);

    for (size_t off = 0; off < kMaxScan; off += kChunk) {
        const size_t got =
            ReadBoundedPrefix(candPtr + off, buf.data(), kChunk + kOverlap, readBytes);
        if (got < 16) break;
        if (!foundSaveSystem) {
            foundSaveSystem = ContainsNullDelimitedToken(buf.data(), got, "SaveSystem");
        }
        if (!foundTrackedCtrl) {
            foundTrackedCtrl =
                ContainsNullDelimitedToken(buf.data(), got, "TrackedObjectivesController");
        }
        if (foundSaveSystem && foundTrackedCtrl) return true;
        if (got < kChunk) break;
    }
    return false;
}

}  // namespace

const PeSectionInfo* PeImageInfo::FindSection(std::string_view secName) const noexcept {
    for (const PeSectionInfo& s : sections) {
        if (s.name == secName) return &s;
    }
    return nullptr;
}

bool PeImageInfo::ContainsCodeAddr(uintptr_t addr) const noexcept {
    if (!valid || addr < moduleBase || addr >= moduleBase + static_cast<uintptr_t>(sizeOfImage)) {
        return false;
    }
    const uint32_t rva = static_cast<uint32_t>(addr - moduleBase);
    bool hasExecSection = false;
    for (const PeSectionInfo& s : sections) {
        if (!s.IsExecutable()) continue;
        hasExecSection = true;
        if (rva >= s.virtualAddress && rva < s.virtualAddress + s.virtualSize) {
            return true;
        }
    }
    return !hasExecSection;
}

bool ParsePe64Sections(uintptr_t moduleBase, const MemoryReadFn& readBytes, PeImageInfo& out) {
    out = PeImageInfo{};
    out.moduleBase = moduleBase;
    if (!readBytes || !IsValidUserPtr(moduleBase, 0x1000)) return false;

    uint8_t dos[0x40]{};
    if (!readBytes(moduleBase, dos, sizeof(dos))) return false;
    uint16_t eMagic = 0;
    uint32_t eLfanew = 0;
    std::memcpy(&eMagic, dos + 0x00, 2);
    std::memcpy(&eLfanew, dos + 0x3C, 4);
    if (eMagic != kDosMagic || eLfanew < 0x40U || eLfanew > 0x10000U) return false;

    uint8_t nt[0x60]{};
    if (!readBytes(moduleBase + eLfanew, nt, sizeof(nt))) return false;
    uint32_t peSig = 0;
    uint16_t machine = 0;
    uint16_t numSections = 0;
    uint16_t optSize = 0;
    uint16_t optMagic = 0;
    uint32_t sizeOfImage = 0;
    std::memcpy(&peSig, nt + 0x00, 4);
    std::memcpy(&machine, nt + 0x04, 2);
    std::memcpy(&numSections, nt + 0x06, 2);
    std::memcpy(&optSize, nt + 0x14, 2);
    std::memcpy(&optMagic, nt + 0x18, 2);
    std::memcpy(&sizeOfImage, nt + 0x50, 4);

    if (peSig != kPeSignature || machine != kMachineAmd64 || optMagic != kOptMagicPe32Plus) {
        return false;
    }
    if (numSections == 0 || numSections > 96 || optSize < 0x70 || optSize > 0x1000) return false;
    if (sizeOfImage < 0x1000U || sizeOfImage > kMaxImageSize) return false;

    const uintptr_t secTableAddr =
        moduleBase + static_cast<uintptr_t>(eLfanew) + 0x18ULL + static_cast<uintptr_t>(optSize);
    constexpr size_t kSecHdrSize = 0x28;
    std::vector<uint8_t> secBuf(static_cast<size_t>(numSections) * kSecHdrSize);
    if (!readBytes(secTableAddr, secBuf.data(), secBuf.size())) return false;

    out.sizeOfImage = sizeOfImage;
    out.sections.reserve(numSections);
    for (uint16_t i = 0; i < numSections; ++i) {
        const uint8_t* p = secBuf.data() + static_cast<size_t>(i) * kSecHdrSize;
        size_t nameLen = 0;
        while (nameLen < 8 && p[nameLen] != 0) ++nameLen;

        uint32_t vSize = 0;
        uint32_t vAddr = 0;
        uint32_t rawSize = 0;
        uint32_t chars = 0;
        std::memcpy(&vSize, p + 0x08, 4);
        std::memcpy(&vAddr, p + 0x0C, 4);
        std::memcpy(&rawSize, p + 0x10, 4);
        std::memcpy(&chars, p + 0x24, 4);

        uint32_t effSize = (vSize != 0) ? vSize : rawSize;
        if (vAddr >= sizeOfImage) continue;
        if (effSize > sizeOfImage - vAddr) effSize = sizeOfImage - vAddr;

        PeSectionInfo info;
        info.name.assign(reinterpret_cast<const char*>(p), nameLen);
        info.virtualAddress = vAddr;
        info.virtualSize = effSize;
        info.characteristics = chars;
        out.sections.push_back(std::move(info));
    }

    out.valid = !out.sections.empty();
    return out.valid;
}

RttiVtableResult ResolveMsvcRttiVtable(const PeImageInfo& pe, std::string_view typeDescName,
                                       const MemoryReadFn& readBytes) {
    if (!pe.valid || !readBytes || typeDescName.empty()) return {};
    const PeSectionInfo* rdata = pe.FindSection(".rdata");
    if (!rdata) return {};
    std::vector<uint8_t> rdataBuf;
    if (!ReadSectionBytes(pe.moduleBase, *rdata, readBytes, rdataBuf)) return {};

    const PeSectionInfo* data = pe.FindSection(".data");
    std::vector<uint8_t> dataBuf;
    if (data != nullptr) {
        ReadSectionBytes(pe.moduleBase, *data, readBytes, dataBuf);
    }
    return ResolveRttiFromBuffers(pe, *rdata, rdataBuf, data, dataBuf, typeDescName);
}

bool ScanRttiVtables(const PeImageInfo& pe, const MemoryReadFn& readBytes,
                     PatchFallbackAddresses& out) {
    out.peValid = pe.valid;
    out.rttiScanned = false;
    if (!pe.valid || !readBytes) {
        out.diagnostics.push_back("sig-scan: PE64 headers invalid or unreadable");
        return false;
    }

    const PeSectionInfo* rdata = pe.FindSection(".rdata");
    const PeSectionInfo* data = pe.FindSection(".data");
    if (!rdata) {
        out.diagnostics.push_back("sig-scan: .rdata section missing");
        return false;
    }

    std::vector<uint8_t> rdataBuf;
    if (!ReadSectionBytes(pe.moduleBase, *rdata, readBytes, rdataBuf)) {
        out.diagnostics.push_back("sig-scan: failed to read .rdata section");
        return false;
    }
    std::vector<uint8_t> dataBuf;
    if (data != nullptr) {
        ReadSectionBytes(pe.moduleBase, *data, readBytes, dataBuf);
    }

    auto resolveOne = [&](std::string_view name, uintptr_t& dstRva) {
        const RttiVtableResult r =
            ResolveRttiFromBuffers(pe, *rdata, rdataBuf, data, dataBuf, name);
        if (r.found) dstRva = static_cast<uintptr_t>(r.vtableRva);
    };

    resolveOne(SnowRunnerRtti::kTruckControl, out.truckControlVtableRva);
    resolveOne(SnowRunnerRtti::kGameLogic, out.gameLogicVtableRva);
    resolveOne(SnowRunnerRtti::kMinimapNavigation, out.minimapNavVtableRva);
    resolveOne(SnowRunnerRtti::kTruckCargoes, out.truckCargoesVtableRva);
    resolveOne(SnowRunnerRtti::kTruckAddonModel, out.truckAddonModelVtableRva);
    resolveOne(SnowRunnerRtti::kHkpRigidBody, out.rigidBodyVtableRva);
    out.rttiScanned = true;

    char line[320];
    std::snprintf(line, sizeof(line),
                  "sig-scan: RTTI vtables TC=0x%llX GL=0x%llX MM=0x%llX CG=0x%llX AD=0x%llX "
                  "RB=0x%llX",
                  static_cast<unsigned long long>(out.truckControlVtableRva),
                  static_cast<unsigned long long>(out.gameLogicVtableRva),
                  static_cast<unsigned long long>(out.minimapNavVtableRva),
                  static_cast<unsigned long long>(out.truckCargoesVtableRva),
                  static_cast<unsigned long long>(out.truckAddonModelVtableRva),
                  static_cast<unsigned long long>(out.rigidBodyVtableRva));
    out.diagnostics.emplace_back(line);
    return out.truckControlVtableRva != 0 || out.gameLogicVtableRva != 0;
}

bool ScanDataSingletonsAndStringPool(const PeImageInfo& pe, const MemoryReadFn& readBytes,
                                     PatchFallbackAddresses& inOut) {
    if (!pe.valid || !readBytes) return false;
    const PeSectionInfo* data = pe.FindSection(".data");
    if (!data) {
        inOut.diagnostics.push_back("sig-scan: .data section missing");
        inOut.UpdateValidated();
        return false;
    }

    std::vector<uint8_t> dataBuf;
    if (!ReadSectionBytes(pe.moduleBase, *data, readBytes, dataBuf)) {
        inOut.diagnostics.push_back("sig-scan: failed to read .data section");
        inOut.UpdateValidated();
        return false;
    }

    const uintptr_t imgStart = pe.moduleBase;
    const uintptr_t imgEnd = pe.moduleBase + static_cast<uintptr_t>(pe.sizeOfImage);

    const uintptr_t vtTC =
        inOut.truckControlVtableRva ? (pe.moduleBase + inOut.truckControlVtableRva) : 0;
    const uintptr_t vtGL =
        inOut.gameLogicVtableRva ? (pe.moduleBase + inOut.gameLogicVtableRva) : 0;
    const uintptr_t vtMM =
        inOut.minimapNavVtableRva ? (pe.moduleBase + inOut.minimapNavVtableRva) : 0;
    const uintptr_t vtCG =
        inOut.truckCargoesVtableRva ? (pe.moduleBase + inOut.truckCargoesVtableRva) : 0;
    const uintptr_t vtRB =
        inOut.rigidBodyVtableRva ? (pe.moduleBase + inOut.rigidBodyVtableRva) : 0;

    struct SlotCand {
        uintptr_t slotRva = 0;
        uintptr_t instPtr = 0;
    };
    std::vector<SlotCand> tcCands, glCands, mmCands, cgCands;

    struct FirstQwordCache {
        bool readable = false;
        uintptr_t qword = 0;
    };
    std::unordered_map<uintptr_t, FirstQwordCache> qwordCache;
    std::unordered_set<uintptr_t> poolChecked;
    qwordCache.reserve(4096);

    for (size_t off = 0; off + 8 <= dataBuf.size(); off += 8) {
        uintptr_t ptr = 0;
        std::memcpy(&ptr, dataBuf.data() + off, 8);
        if (!IsValidUserPtr(ptr)) continue;
        // Singletons and g_sslStringPool are heap-allocated outside the PE image.
        if (ptr >= imgStart && ptr < imgEnd) continue;

        auto qIt = qwordCache.find(ptr);
        if (qIt == qwordCache.end()) {
            FirstQwordCache entry;
            entry.readable = readBytes(ptr, &entry.qword, sizeof(entry.qword));
            qIt = qwordCache.emplace(ptr, entry).first;
        }
        if (!qIt->second.readable) continue;

        const uintptr_t firstQword = qIt->second.qword;
        const uintptr_t slotRva = static_cast<uintptr_t>(data->virtualAddress) + off;
        bool matchedVtable = false;

        if (vtTC != 0 && firstQword == vtTC) {
            tcCands.push_back(SlotCand{slotRva, ptr});
            matchedVtable = true;
        } else if (vtGL != 0 && firstQword == vtGL) {
            glCands.push_back(SlotCand{slotRva, ptr});
            matchedVtable = true;
        } else if (vtMM != 0 && firstQword == vtMM) {
            mmCands.push_back(SlotCand{slotRva, ptr});
            matchedVtable = true;
        } else if (vtCG != 0 && firstQword == vtCG) {
            cgCands.push_back(SlotCand{slotRva, ptr});
            matchedVtable = true;
        }

        const bool looksLikeCppObject = (firstQword >= imgStart && firstQword < imgEnd);
        if (!matchedVtable && !looksLikeCppObject && inOut.sslStringPoolSlotRva == 0 &&
            poolChecked.insert(ptr).second) {
            if (VerifySslStringPoolRegion(ptr, readBytes)) {
                inOut.sslStringPoolSlotRva = slotRva;
                inOut.sslStringPoolPtr = ptr;
            }
        }
    }

    auto pickUnique = [](const std::vector<SlotCand>& cands) -> uintptr_t {
        if (cands.empty()) return 0;
        if (cands.size() == 1) return cands[0].slotRva;
        // If multiple slots point to the same singleton instance, take the first slot.
        const uintptr_t inst0 = cands[0].instPtr;
        for (size_t i = 1; i < cands.size(); ++i) {
            if (cands[i].instPtr != inst0) return 0;
        }
        return cands[0].slotRva;
    };

    if (inOut.truckControlSlotRva == 0 && !tcCands.empty()) {
        std::vector<SlotCand> verified;
        for (const SlotCand& c : tcCands) {
            if (LooksLikeTruckControlInstance(c.instPtr, vtRB, readBytes)) {
                verified.push_back(c);
            }
        }
        inOut.truckControlSlotRva = pickUnique(!verified.empty() ? verified : tcCands);
    }
    if (inOut.gameLogicSlotRva == 0 && !glCands.empty()) {
        std::vector<SlotCand> verified;
        for (const SlotCand& c : glCands) {
            if (LooksLikeGameLogicLevelString(c.instPtr, readBytes)) {
                verified.push_back(c);
            }
        }
        inOut.gameLogicSlotRva = pickUnique(!verified.empty() ? verified : glCands);
    }
    if (inOut.minimapNavSlotRva == 0 && !mmCands.empty()) {
        inOut.minimapNavSlotRva = pickUnique(mmCands);
    }
    if (inOut.truckCargoesSlotRva == 0 && !cgCands.empty()) {
        inOut.truckCargoesSlotRva = pickUnique(cgCands);
    }

    inOut.UpdateValidated();

    char line[320];
    std::snprintf(line, sizeof(line),
                  "sig-scan: .data slots TC=0x%llX(c=%zu) GL=0x%llX(c=%zu) MM=0x%llX(c=%zu) "
                  "CG=0x%llX(c=%zu) pool=0x%llX->%016llX validated=%d",
                  static_cast<unsigned long long>(inOut.truckControlSlotRva), tcCands.size(),
                  static_cast<unsigned long long>(inOut.gameLogicSlotRva), glCands.size(),
                  static_cast<unsigned long long>(inOut.minimapNavSlotRva), mmCands.size(),
                  static_cast<unsigned long long>(inOut.truckCargoesSlotRva), cgCands.size(),
                  static_cast<unsigned long long>(inOut.sslStringPoolSlotRva),
                  static_cast<unsigned long long>(inOut.sslStringPoolPtr),
                  inOut.validated ? 1 : 0);
    inOut.diagnostics.emplace_back(line);
    return inOut.validated;
}

PatchFallbackAddresses DiscoverPatchFallback(uintptr_t moduleBase, const MemoryReadFn& readBytes) {
    PatchFallbackAddresses out;
    PeImageInfo pe;
    if (!ParsePe64Sections(moduleBase, readBytes, pe)) {
        out.diagnostics.push_back("sig-scan: failed to parse PE64 headers at module base");
        return out;
    }
    out.peValid = true;
    ScanRttiVtables(pe, readBytes, out);
    if (out.rttiScanned) {
        ScanDataSingletonsAndStringPool(pe, readBytes, out);
    }
    return out;
}

// SPDX-License-Identifier: MIT
#include "game/ssl_schema.h"

#include <algorithm>
#include <cstring>

namespace {

bool IsPrintableAscii(unsigned char c) noexcept {
    return c >= 32 && c < 127;
}

}  // namespace

std::string ReadSslPoolCString(uintptr_t poolBase, uint32_t offset, const MemoryReadFn& readBytes) {
    if (!readBytes || !IsValidUserPtr(poolBase) || offset == 0 ||
        offset > SslClassLayout::kMaxPoolOffset) {
        return {};
    }

    const uintptr_t addr = poolBase + static_cast<uintptr_t>(offset);
    if (!IsValidUserAddr(addr)) return {};

    char tmp[SslClassLayout::kMaxPoolNameLen]{};
    size_t got = 0;

    // Fast path: read the full 96-byte window in a single call.
    if (readBytes(addr, tmp, sizeof(tmp))) {
        got = sizeof(tmp);
    } else {
        // Boundary-safe fallback: read progressively smaller chunks up to NUL so strings near
        // the end of a page or synthetic buffer still succeed without reading past EOF.
        while (got < sizeof(tmp)) {
            const size_t rem = sizeof(tmp) - got;
            size_t step = rem >= 16 ? 16 : rem;
            if (!readBytes(addr + got, tmp + got, step)) {
                step = 1;
                if (!readBytes(addr + got, tmp + got, 1)) break;
            }
            bool foundNul = false;
            for (size_t i = 0; i < step; ++i) {
                if (tmp[got + i] == '\0') {
                    got += i + 1;
                    foundNul = true;
                    break;
                }
            }
            if (foundNul) break;
            got += step;
        }
    }

    if (got == 0) return {};

    size_t len = 0;
    bool terminated = false;
    for (size_t i = 0; i < got; ++i) {
        if (tmp[i] == '\0') {
            len = i;
            terminated = true;
            break;
        }
        if (!IsPrintableAscii(static_cast<unsigned char>(tmp[i]))) {
            return {};
        }
    }
    if (!terminated || len == 0) return {};
    return std::string(tmp, len);
}

bool ParseSslClassSchema(uintptr_t poolBase, uintptr_t classInfoPtr, const MemoryReadFn& readBytes,
                         SslClassSchema& out) {
    out = SslClassSchema{};
    out.classInfoPtr = classInfoPtr;
    if (!readBytes || !IsValidUserPtr(poolBase) || !IsValidUserPtr(classInfoPtr)) {
        return false;
    }

    uint8_t cbuf[SslClassLayout::kMinClassInfoBytes]{};
    if (!readBytes(classInfoPtr, cbuf, sizeof(cbuf))) {
        return false;
    }

    int32_t refCount = 0;
    uint32_t classFlags = 0;
    uint32_t nameOff = 0;
    uintptr_t vmPtr = 0;
    uintptr_t membersPtr = 0;
    int32_t memberCount = 0;
    uintptr_t fieldTablePtr = 0;
    int32_t numFields = 0;
    uint64_t nativeSizeFn = 0;

    std::memcpy(&refCount, cbuf + SslClassLayout::kRefCountOff, sizeof(refCount));
    std::memcpy(&classFlags, cbuf + SslClassLayout::kFlagsOff, sizeof(classFlags));
    std::memcpy(&nameOff, cbuf + SslClassLayout::kNamePoolOff, sizeof(nameOff));
    std::memcpy(&vmPtr, cbuf + SslClassLayout::kVmPtrOff, sizeof(vmPtr));
    std::memcpy(&membersPtr, cbuf + SslClassLayout::kMembersPtrOff, sizeof(membersPtr));
    std::memcpy(&memberCount, cbuf + SslClassLayout::kMemberCountOff, sizeof(memberCount));
    std::memcpy(&fieldTablePtr, cbuf + SslClassLayout::kFieldTablePtrOff, sizeof(fieldTablePtr));
    std::memcpy(&numFields, cbuf + SslClassLayout::kNumFieldsOff, sizeof(numFields));
    std::memcpy(&nativeSizeFn, cbuf + SslClassLayout::kNativeSizeFnOff, sizeof(nativeSizeFn));

    if (refCount < 1 || refCount > 10'000'000) return false;
    if (!IsValidUserPtr(vmPtr)) return false;
    if (numFields < 0 || numFields > SslClassLayout::kMaxFields) return false;
    if (memberCount < 0 || memberCount > SslClassLayout::kMaxMembers) return false;

    std::string className = ReadSslPoolCString(poolBase, nameOff, readBytes);
    if (className.empty()) return false;

    out.className = std::move(className);
    out.numFields = numFields;
    out.memberCount = memberCount;
    out.classFlags = classFlags;
    out.nativeSizeFn = nativeSizeFn;

    if (numFields == 0) {
        out.valid = true;
        return true;
    }

    if (memberCount <= 0 || !IsValidUserPtr(membersPtr, 8) || !IsValidUserPtr(fieldTablePtr, 4)) {
        return false;
    }

    std::vector<uint32_t> fieldTable(static_cast<size_t>(numFields));
    if (!readBytes(fieldTablePtr, fieldTable.data(), fieldTable.size() * sizeof(uint32_t))) {
        return false;
    }

    // Validate all fieldTable indices before allocating/reading members.
    for (uint32_t mIdx : fieldTable) {
        if (mIdx >= static_cast<uint32_t>(memberCount)) {
            return false;
        }
    }

    std::vector<uint8_t> memberBuf(static_cast<size_t>(memberCount) *
                                   SslClassLayout::kMemberDescSize);
    if (!readBytes(membersPtr, memberBuf.data(), memberBuf.size())) {
        return false;
    }

    out.fields.reserve(static_cast<size_t>(numFields));
    out.nameToIndex.reserve(static_cast<size_t>(numFields));

    for (int32_t i = 0; i < numFields; ++i) {
        const size_t mOff =
            static_cast<size_t>(fieldTable[static_cast<size_t>(i)]) *
            SslClassLayout::kMemberDescSize;
        uint32_t mNameOff = 0;
        uint32_t mFlags = 0;
        uintptr_t propDesc = 0;
        std::memcpy(&mNameOff, memberBuf.data() + mOff + SslClassLayout::kMemberNamePoolOff, 4);
        std::memcpy(&mFlags, memberBuf.data() + mOff + SslClassLayout::kMemberFlagsOff, 4);
        std::memcpy(&propDesc, memberBuf.data() + mOff + SslClassLayout::kMemberPropDescOff, 8);

        std::string fieldName = ReadSslPoolCString(poolBase, mNameOff, readBytes);
        if (fieldName.empty()) continue;

        std::string typeName;
        if (IsValidUserPtr(propDesc, 8)) {
            uint8_t pbuf[SslClassLayout::kMinPropDescBytes]{};
            if (readBytes(propDesc, pbuf, sizeof(pbuf))) {
                uint32_t typeOff = 0;
                std::memcpy(&typeOff, pbuf + SslClassLayout::kPropTypePoolOff, 4);
                if (typeOff != 0) {
                    typeName = ReadSslPoolCString(poolBase, typeOff, readBytes);
                }
            }
        }

        out.nameToIndex.try_emplace(fieldName, static_cast<int>(i));
        out.fields.push_back(SslFieldDesc{static_cast<int>(i), std::move(fieldName),
                                          std::move(typeName), mFlags});
    }

    if (out.nameToIndex.empty()) {
        return false;
    }
    out.valid = true;
    return true;
}

void SslFieldCache::Reset(uintptr_t poolBase) {
    poolBase_ = poolBase;
    schemas_.clear();
    audit_.clear();
}

const SslClassSchema* SslFieldCache::GetSchema(uintptr_t classInfoPtr,
                                               const MemoryReadFn& readBytes) {
    if (!IsValidUserPtr(poolBase_) || !IsValidUserPtr(classInfoPtr) || !readBytes) {
        return nullptr;
    }
    if (const auto it = schemas_.find(classInfoPtr); it != schemas_.end()) {
        return it->second.valid ? &it->second : nullptr;
    }

    SslClassSchema parsed;
    ParseSslClassSchema(poolBase_, classInfoPtr, readBytes, parsed);
    if (schemas_.size() >= kMaxCachedClasses) {
        return nullptr;
    }
    auto [insIt, _] = schemas_.emplace(classInfoPtr, std::move(parsed));
    return insIt->second.valid ? &insIt->second : nullptr;
}

void SslFieldCache::RecordAudit(std::string_view className, std::string_view fieldName,
                                int resolvedIdx, int fallbackIdx, bool live) {
    if (fieldName.empty()) return;
    std::string key;
    key.reserve(className.size() + 1 + fieldName.size());
    if (!className.empty()) {
        key.append(className);
        key.push_back('.');
    }
    key.append(fieldName);

    auto it = audit_.find(key);
    if (it == audit_.end()) {
        if (audit_.size() >= kMaxAuditEntries) return;
        SslFieldAuditEntry e;
        e.className = std::string(className);
        e.fieldName = std::string(fieldName);
        e.resolvedIndex = resolvedIdx;
        e.fallbackIndex = fallbackIdx;
        e.resolvedLive = live;
        e.indexShifted = live && (fallbackIdx >= 0) && (resolvedIdx != fallbackIdx);
        e.liveHits = live ? 1 : 0;
        e.fallbackHits = live ? 0 : 1;
        audit_.emplace(std::move(key), std::move(e));
        return;
    }

    SslFieldAuditEntry& e = it->second;
    if (live) {
        ++e.liveHits;
        e.resolvedIndex = resolvedIdx;
        e.resolvedLive = true;
        e.indexShifted = (fallbackIdx >= 0) && (resolvedIdx != fallbackIdx);
    } else {
        ++e.fallbackHits;
        if (!e.resolvedLive) {
            e.resolvedIndex = fallbackIdx;
        }
    }
}

int SslFieldCache::ResolveField(uintptr_t classInfoPtr, std::string_view fieldName, int fallbackIdx,
                                const MemoryReadFn& readBytes, bool* resolvedLive,
                                std::string_view auditClassHint) {
    if (resolvedLive) *resolvedLive = false;
    const SslClassSchema* schema = GetSchema(classInfoPtr, readBytes);
    const std::string_view clsLabel =
        (schema && !schema->className.empty()) ? std::string_view(schema->className)
                                               : auditClassHint;
    if (schema != nullptr && !fieldName.empty()) {
        const auto it = schema->nameToIndex.find(std::string(fieldName));
        if (it != schema->nameToIndex.end() && it->second >= 0 &&
            it->second < SslClassLayout::kMaxFields) {
            if (resolvedLive) *resolvedLive = true;
            RecordAudit(clsLabel, fieldName, it->second, fallbackIdx, true);
            return it->second;
        }
    }
    RecordAudit(clsLabel, fieldName, fallbackIdx, fallbackIdx, false);
    return fallbackIdx;
}

int SslFieldCache::ResolveFieldAny(uintptr_t classInfoPtr,
                                   std::initializer_list<std::string_view> names, int fallbackIdx,
                                   const MemoryReadFn& readBytes, bool* resolvedLive,
                                   std::string_view auditClassHint) {
    if (resolvedLive) *resolvedLive = false;
    const SslClassSchema* schema = GetSchema(classInfoPtr, readBytes);
    const std::string_view clsLabel =
        (schema && !schema->className.empty()) ? std::string_view(schema->className)
                                               : auditClassHint;
    if (schema != nullptr) {
        for (std::string_view candidate : names) {
            if (candidate.empty()) continue;
            const auto it = schema->nameToIndex.find(std::string(candidate));
            if (it != schema->nameToIndex.end() && it->second >= 0 &&
                it->second < SslClassLayout::kMaxFields) {
                if (resolvedLive) *resolvedLive = true;
                RecordAudit(clsLabel, candidate, it->second, fallbackIdx, true);
                return it->second;
            }
        }
    }
    const std::string_view primary = (names.size() > 0) ? *names.begin() : std::string_view{};
    RecordAudit(clsLabel, primary, fallbackIdx, fallbackIdx, false);
    return fallbackIdx;
}

int SslFieldCache::ResolveField(uintptr_t classInfoPtr, const SslFieldSpec& spec,
                                const MemoryReadFn& readBytes, bool* resolvedLive) {
    if (spec.aliasName != nullptr && spec.aliasName[0] != '\0') {
        return ResolveFieldAny(classInfoPtr, {spec.primaryName, spec.aliasName}, spec.fallbackIdx,
                               readBytes, resolvedLive, spec.className);
    }
    return ResolveField(classInfoPtr, spec.primaryName, spec.fallbackIdx, readBytes, resolvedLive,
                        spec.className);
}

std::vector<SslFieldAuditEntry> SslFieldCache::SnapshotAudit() const {
    std::vector<SslFieldAuditEntry> out;
    out.reserve(audit_.size());
    for (const auto& [_, entry] : audit_) {
        out.push_back(entry);
    }
    std::sort(out.begin(), out.end(), [](const SslFieldAuditEntry& a, const SslFieldAuditEntry& b) {
        if (a.className != b.className) return a.className < b.className;
        if (a.fallbackIndex != b.fallbackIndex) return a.fallbackIndex < b.fallbackIndex;
        return a.fieldName < b.fieldName;
    });
    return out;
}

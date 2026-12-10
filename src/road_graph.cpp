// SPDX-License-Identifier: MIT
#include "road_graph.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string_view>

namespace {

constexpr int kDx[8] = {-1, 1, 0, 0, -1, 1, -1, 1};
constexpr int kDz[8] = {0, 0, -1, 1, -1, -1, 1, 1};
constexpr float kMult[8] = {1.0f,        1.0f,        1.0f,        1.0f,
                            1.41421356f, 1.41421356f, 1.41421356f, 1.41421356f};
constexpr float kDiagDelta = 0.41421356f;
constexpr float kOffroadScale = 2.0f;
constexpr float kBlockerPadMeters = 36.0f;
constexpr float kBlockerCoreSoftPenalty = 60.0f;
constexpr float kBlockerOffroadPadPenalty = 400.0f;
constexpr size_t kMaxMemoCostLayers = 16;
constexpr size_t kMaxSnapMemoEntries = 4096;

template <typename T>
bool ReadPod(const uint8_t* data, size_t size, size_t& off, T& out) {
    if (off + sizeof(T) > size) return false;
    std::memcpy(&out, data + off, sizeof(T));
    off += sizeof(T);
    return true;
}

inline float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

// Reusable per-thread generation-stamped A* scratchpad:
// eliminates ~2.2 MB of vector heap allocations and O(W*H) std::fill(inf) per search.
struct AStarNode {
    float f;
    float g;
    int32_t idx;
};

struct AStarNodeGreater {
    bool operator()(const AStarNode& a, const AStarNode& b) const noexcept { return a.f > b.f; }
};

struct AStarScratch {
    uint32_t stamp = 0;
    std::vector<uint32_t> seenStamp;
    std::vector<float> gScore;
    std::vector<int32_t> parent;
    std::vector<AStarNode> openHeap;

    uint32_t Prepare(size_t totalCells) {
        if (seenStamp.size() < totalCells) {
            seenStamp.assign(totalCells, 0);
            gScore.resize(totalCells);
            parent.resize(totalCells);
            stamp = 0;
        }
        ++stamp;
        if (stamp == 0) {
            std::fill(seenStamp.begin(), seenStamp.end(), 0u);
            stamp = 1;
        }
        openHeap.clear();
        if (openHeap.capacity() < 4096) openHeap.reserve(4096);
        return stamp;
    }
};

// Ramer-Douglas-Peucker polyline simplification in world metres.
void SimplifyRdpRec(const std::vector<Vec2>& pts, size_t first, size_t last, float epsSq,
                    std::vector<uint8_t>& keep) {
    if (last <= first + 1) return;
    const Vec2& a = pts[first];
    const Vec2& b = pts[last];
    const float dx = b.x - a.x;
    const float dz = b.z - a.z;
    const float lenSq = dx * dx + dz * dz;

    float maxDistSq = -1.0f;
    size_t bestIdx = first;
    for (size_t i = first + 1; i < last; ++i) {
        float px = a.x;
        float pz = a.z;
        if (lenSq > 1e-5f) {
            const float t =
                std::clamp(((pts[i].x - a.x) * dx + (pts[i].z - a.z) * dz) / lenSq, 0.0f, 1.0f);
            px = a.x + t * dx;
            pz = a.z + t * dz;
        }
        const float ex = pts[i].x - px;
        const float ez = pts[i].z - pz;
        const float dSq = ex * ex + ez * ez;
        if (dSq > maxDistSq) {
            maxDistSq = dSq;
            bestIdx = i;
        }
    }
    if (maxDistSq > epsSq && bestIdx > first && bestIdx < last) {
        keep[bestIdx] = 1;
        SimplifyRdpRec(pts, first, bestIdx, epsSq, keep);
        SimplifyRdpRec(pts, bestIdx, last, epsSq, keep);
    }
}

std::vector<Vec2> SimplifyPolyline(const std::vector<Vec2>& raw, float epsilonMeters) {
    if (raw.size() <= 2) return raw;
    std::vector<uint8_t> keep(raw.size(), 0);
    keep.front() = 1;
    keep.back() = 1;
    SimplifyRdpRec(raw, 0, raw.size() - 1, epsilonMeters * epsilonMeters, keep);
    std::vector<Vec2> out;
    out.reserve(raw.size());
    for (size_t i = 0; i < raw.size(); ++i) {
        if (keep[i]) out.push_back(raw[i]);
    }
    return out;
}

// Corner-cutting Chaikin-like 1-pass smoothing on interior vertices (preserves endpoints)
// before RDP so 8-way grid diagonals become smooth organic road curves.
std::vector<Vec2> SmoothGridCorners(const std::vector<Vec2>& pts) {
    if (pts.size() <= 3) return pts;
    std::vector<Vec2> out;
    out.reserve(pts.size());
    out.push_back(pts.front());
    for (size_t i = 1; i + 1 < pts.size(); ++i) {
        out.push_back(Vec2{0.25f * pts[i - 1].x + 0.50f * pts[i].x + 0.25f * pts[i + 1].x,
                           0.25f * pts[i - 1].z + 0.50f * pts[i].z + 0.25f * pts[i + 1].z});
    }
    out.push_back(pts.back());
    return out;
}

}  // namespace

void RoadNavGrid::Clear() {
    loaded_ = false;
    gridW_ = 0;
    gridH_ = 0;
    cellMeters_ = 4.0f;
    invCellMeters_ = 0.25f;
    halfMapX_ = 0.0f;
    halfMapZ_ = 0.0f;
    mapX_ = 0.0f;
    mapZ_ = 0.0f;
    cells_.clear();
    baseCosts_.clear();
    searchBaseCosts_.clear();
    blockers_.clear();
    ClearMemoCaches();
}

void RoadNavGrid::ClearMemoCaches() const {
    std::lock_guard<std::mutex> lock(memoMutex_);
    layerMemo_.clear();
    layerLru_.clear();
    snapMemo_.clear();
    layerHits_.store(0, std::memory_order_relaxed);
    layerMisses_.store(0, std::memory_order_relaxed);
    snapHits_.store(0, std::memory_order_relaxed);
    snapMisses_.store(0, std::memory_order_relaxed);
    secondPassCulled_.store(0, std::memory_order_relaxed);
}

TerrainMemoStats RoadNavGrid::GetMemoStats() const {
    TerrainMemoStats st;
    st.layerHits = layerHits_.load(std::memory_order_relaxed);
    st.layerMisses = layerMisses_.load(std::memory_order_relaxed);
    st.snapHits = snapHits_.load(std::memory_order_relaxed);
    st.snapMisses = snapMisses_.load(std::memory_order_relaxed);
    st.secondPassCulled = secondPassCulled_.load(std::memory_order_relaxed);
    return st;
}

bool RoadNavGrid::LoadFromMemory(const uint8_t* data, size_t size) {
    Clear();
    if (!data || size < 30) return false;
    if (std::memcmp(data, "RNAV", 4) != 0) return false;

    size_t off = 4;
    uint32_t version = 0;
    uint16_t gw = 0, gh = 0, blockerCount = 0;
    float cellM = 0.0f, mx = 0.0f, mz = 0.0f;
    uint32_t rleLen = 0;
    if (!ReadPod(data, size, off, version) || version != 1) return false;
    if (!ReadPod(data, size, off, gw) || !ReadPod(data, size, off, gh)) return false;
    if (!ReadPod(data, size, off, cellM) || !ReadPod(data, size, off, mx) ||
        !ReadPod(data, size, off, mz)) {
        return false;
    }
    if (!ReadPod(data, size, off, blockerCount) || !ReadPod(data, size, off, rleLen)) return false;
    if (gw < 8 || gh < 8 || gw > 4096 || gh > 4096 || !std::isfinite(cellM) ||
        !std::isfinite(mx) || !std::isfinite(mz) || cellM <= 0.1f || mx <= 0.0f || mz <= 0.0f) {
        return false;
    }

    blockers_.reserve(blockerCount);
    for (uint16_t i = 0; i < blockerCount; ++i) {
        float bx = 0.0f, bz = 0.0f, brad = 0.0f;
        uint16_t qlen = 0;
        if (!ReadPod(data, size, off, bx) || !ReadPod(data, size, off, bz) ||
            !ReadPod(data, size, off, brad) || !ReadPod(data, size, off, qlen)) {
            Clear();
            return false;
        }
        if (off + qlen > size || qlen > 256 || !std::isfinite(bx) || !std::isfinite(bz) ||
            !std::isfinite(brad) || brad < 0.0f || brad > 5000.0f) {
            Clear();
            return false;
        }
        RoadBlocker rb;
        rb.questId.assign(reinterpret_cast<const char*>(data + off), qlen);
        rb.x = bx;
        rb.z = bz;
        rb.radius = brad;
        off += qlen;
        blockers_.push_back(std::move(rb));
    }

    if (off + rleLen > size || (rleLen & 1u) != 0) {
        Clear();
        return false;
    }

    const size_t totalCells = static_cast<size_t>(gw) * static_cast<size_t>(gh);
    cells_.resize(totalCells, 0);
    size_t writePos = 0;
    for (size_t i = 0; i < rleLen; i += 2) {
        const uint8_t run = data[off + i];
        const uint8_t val = data[off + i + 1];
        if (writePos + run > totalCells) {
            Clear();
            return false;
        }
        std::memset(cells_.data() + writePos, val, run);
        writePos += run;
    }
    if (writePos != totalCells) {
        Clear();
        return false;
    }

    gridW_ = gw;
    gridH_ = gh;
    cellMeters_ = cellM;
    invCellMeters_ = 1.0f / cellM;
    mapX_ = mx;
    mapZ_ = mz;
    halfMapX_ = mx * 0.5f;
    halfMapZ_ = mz * 0.5f;

    // L1 static terrain cost & directional step LUTs
    cellCostLut_[0] = 0.0f;
    for (int c = 1; c < 256; ++c) {
        cellCostLut_[c] = static_cast<float>(c) * 0.1f;
    }
    for (int d = 0; d < 8; ++d) {
        edgeHalfScale_[d] = 0.5f * kMult[d] * cellMeters_;
    }
    baseCosts_.resize(totalCells);
    searchBaseCosts_.resize(totalCells);
    for (size_t i = 0; i < totalCells; ++i) {
        const float bc = cellCostLut_[cells_[i]];
        baseCosts_[i] = bc;
        searchBaseCosts_[i] = (cells_[i] > 30) ? (bc * kOffroadScale) : bc;
    }

    loaded_ = true;
    return true;
}

bool RoadNavGrid::LoadFromFile(const std::string& path) {
    const std::filesystem::path fspath(
        std::u8string_view(reinterpret_cast<const char8_t*>(path.data()), path.size()));
    std::ifstream in(fspath, std::ios::binary | std::ios::ate);
    if (!in.is_open()) return false;
    const std::streamsize sz = in.tellg();
    if (sz <= 0 || sz > (16 << 20)) return false;
    in.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(sz));
    if (!in.read(reinterpret_cast<char*>(buf.data()), sz)) return false;
    return LoadFromMemory(buf.data(), buf.size());
}

void RoadNavGrid::WorldToCell(float wx, float wz, int& ix, int& iz) const {
    const float fx = (wx + halfMapX_) * invCellMeters_;
    const float fz = (wz + halfMapZ_) * invCellMeters_;
    ix = std::clamp(static_cast<int>(fx), 0, static_cast<int>(gridW_) - 1);
    iz = std::clamp(static_cast<int>(fz), 0, static_cast<int>(gridH_) - 1);
}

Vec2 RoadNavGrid::CellToWorld(int ix, int iz) const {
    return Vec2{(static_cast<float>(ix) + 0.5f) * cellMeters_ - halfMapX_,
                (static_cast<float>(iz) + 0.5f) * cellMeters_ - halfMapZ_};
}

uint64_t RoadNavGrid::ComputeBlockerMask(const std::set<std::string>* finishedQuests,
                                         bool respectRoadblocks) const {
    if (!respectRoadblocks || blockers_.empty()) return 0ULL;
    uint64_t mask = 0ULL;
    const size_t limit = std::min<size_t>(blockers_.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        if (finishedQuests && finishedQuests->count(blockers_[i].questId)) continue;
        mask |= (1ULL << i);
    }
    return mask;
}

uint64_t RoadNavGrid::ComputeRouteBlockerMask(float startX, float startZ, float goalX, float goalZ,
                                              const std::set<std::string>* finishedQuests) const {
    if (blockers_.empty()) return 0ULL;
    uint64_t mask = 0ULL;
    const size_t limit = std::min<size_t>(blockers_.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        const RoadBlocker& rb = blockers_[i];
        if (finishedQuests && finishedQuests->count(rb.questId)) continue;
        const float thresh = rb.radius + 14.0f;
        const float threshSq = thresh * thresh;
        const float dsx = startX - rb.x;
        const float dsz = startZ - rb.z;
        const float dgx = goalX - rb.x;
        const float dgz = goalZ - rb.z;
        if (dsx * dsx + dsz * dsz <= threshSq || dgx * dgx + dgz * dgz <= threshSq) {
            continue;  // Delivering to or standing at this bridge/roadblock itself
        }
        mask |= (1ULL << i);
    }
    return mask;
}

std::shared_ptr<const RoadNavGrid::TerrainCostLayer> RoadNavGrid::GetOrBuildCostLayer(
    uint64_t blockerMask) const {
    if (blockerMask == 0ULL) return nullptr;

    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (const auto it = layerMemo_.find(blockerMask); it != layerMemo_.end()) {
            layerHits_.fetch_add(1, std::memory_order_relaxed);
            layerLru_.splice(layerLru_.begin(), layerLru_, it->second.lruIt);
            return it->second.layer;
        }
    }

    layerMisses_.fetch_add(1, std::memory_order_relaxed);

    const size_t total = searchBaseCosts_.size();
    auto layer = std::make_shared<TerrainCostLayer>();
    layer->blockerMask = blockerMask;
    layer->blockerIds.assign(total, 0);
    layer->hardCosts = searchBaseCosts_;
    layer->softCosts = searchBaseCosts_;
    layer->effectiveCosts = searchBaseCosts_;
    std::vector<uint8_t> offroadPadded(total, 0);

    const size_t limit = std::min<size_t>(blockers_.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        if ((blockerMask & (1ULL << i)) == 0ULL) continue;
        layer->activeBlockers.push_back(static_cast<int32_t>(i));
        const RoadBlocker& rb = blockers_[i];
        int cx = 0, cz = 0;
        WorldToCell(rb.x, rb.z, cx, cz);
        const float padRadius = rb.radius + kBlockerPadMeters;
        const int cr = std::max(2, static_cast<int>(std::ceil(padRadius * invCellMeters_)));
        const float rSq = rb.radius * rb.radius;
        const float padSq = padRadius * padRadius;
        const uint8_t tag = static_cast<uint8_t>(std::min<size_t>(254, i + 1));

        for (int dz = -cr; dz <= cr; ++dz) {
            const int nz = cz + dz;
            if (nz < 0 || nz >= gridH_) continue;
            const size_t rowBase = static_cast<size_t>(nz) * gridW_;
            for (int dx = -cr; dx <= cr; ++dx) {
                const int nx = cx + dx;
                if (nx < 0 || nx >= gridW_) continue;
                const Vec2 wp = CellToWorld(nx, nz);
                const float ex = wp.x - rb.x;
                const float ez = wp.z - rb.z;
                const float dSq = ex * ex + ez * ez;
                if (dSq > padSq) continue;
                const size_t cellIdx = rowBase + static_cast<size_t>(nx);
                if (dSq <= rSq) {
                    if (layer->blockerIds[cellIdx] == 0) {
                        layer->blockerIds[cellIdx] = tag;
                    }
                    layer->hardCosts[cellIdx] = 0.0f;
                    if (layer->softCosts[cellIdx] > 0.0f) {
                        layer->softCosts[cellIdx] += kBlockerCoreSoftPenalty;
                        layer->effectiveCosts[cellIdx] = layer->softCosts[cellIdx];
                    }
                } else if (cells_[cellIdx] > 30 && offroadPadded[cellIdx] == 0) {
                    offroadPadded[cellIdx] = 1;
                    if (layer->hardCosts[cellIdx] > 0.0f) {
                        layer->hardCosts[cellIdx] += kBlockerOffroadPadPenalty;
                    }
                    if (layer->softCosts[cellIdx] > 0.0f) {
                        layer->softCosts[cellIdx] += kBlockerOffroadPadPenalty;
                        layer->effectiveCosts[cellIdx] = layer->softCosts[cellIdx];
                    }
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (const auto it = layerMemo_.find(blockerMask); it != layerMemo_.end()) {
            layerLru_.splice(layerLru_.begin(), layerLru_, it->second.lruIt);
            return it->second.layer;
        }
        if (layerMemo_.size() >= kMaxMemoCostLayers && !layerLru_.empty()) {
            const uint64_t evictMask = layerLru_.back();
            layerLru_.pop_back();
            layerMemo_.erase(evictMask);
        }
        layerLru_.push_front(blockerMask);
        layerMemo_.emplace(blockerMask, CostLayerEntry{layer, layerLru_.begin()});
    }
    return layer;
}

float RoadNavGrid::SampleCostAt(float wx, float wz) const {
    if (!loaded_) return 0.0f;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    return baseCosts_[static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix)];
}

float RoadNavGrid::SampleEffectiveCostAt(float wx, float wz, uint64_t blockerMask) const {
    if (!loaded_) return 0.0f;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    const size_t idx = static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix);
    if (blockerMask == 0ULL) return baseCosts_[idx];
    const auto layer = GetOrBuildCostLayer(blockerMask);
    return layer ? layer->effectiveCosts[idx] : baseCosts_[idx];
}

bool RoadNavGrid::SnapToPassable(int& ix, int& iz, const TerrainCostLayer* layer) const {
    const uint8_t* blockerIds = layer ? layer->blockerIds.data() : nullptr;
    auto isRoadCell = [&](int x, int z) -> bool {
        if (x < 0 || x >= gridW_ || z < 0 || z >= gridH_) return false;
        const size_t idx = static_cast<size_t>(z) * gridW_ + static_cast<size_t>(x);
        if (cells_[idx] == 0 || cells_[idx] > 30) return false;
        if (blockerIds && blockerIds[idx] != 0) return false;
        return true;
    };
    auto isAnyPassable = [&](int x, int z) -> bool {
        if (x < 0 || x >= gridW_ || z < 0 || z >= gridH_) return false;
        const size_t idx = static_cast<size_t>(z) * gridW_ + static_cast<size_t>(x);
        if (cells_[idx] == 0) return false;
        if (blockerIds && blockerIds[idx] != 0) return false;
        return true;
    };
    if (isRoadCell(ix, iz)) return true;

    const uint32_t rawCell =
        static_cast<uint32_t>(iz) * static_cast<uint32_t>(gridW_) + static_cast<uint32_t>(ix);
    const SnapKey memoKey{layer ? layer->blockerMask : 0ULL, rawCell};
    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (const auto it = snapMemo_.find(memoKey); it != snapMemo_.end()) {
            snapHits_.fetch_add(1, std::memory_order_relaxed);
            if (it->second < 0) return false;
            ix = it->second % gridW_;
            iz = it->second / gridW_;
            return true;
        }
    }
    snapMisses_.fetch_add(1, std::memory_order_relaxed);

    int32_t resolved = -1;
    // Pass 1: snap to nearest road/trail within 12 cells (48m)
    for (int r = 1; r <= 12; ++r) {
        int bestX = -1, bestZ = -1;
        float bestCost = 1e30f;
        for (int dz = -r; dz <= r; ++dz) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                const int nx = ix + dx;
                const int nz = iz + dz;
                if (!isRoadCell(nx, nz)) continue;
                const float c =
                    static_cast<float>(cells_[static_cast<size_t>(nz) * gridW_ + nx]) +
                    std::hypot(static_cast<float>(dx), static_cast<float>(dz));
                if (c < bestCost) {
                    bestCost = c;
                    bestX = nx;
                    bestZ = nz;
                }
            }
        }
        if (bestX >= 0) {
            resolved = bestZ * gridW_ + bestX;
            ix = bestX;
            iz = bestZ;
            break;
        }
    }
    // Pass 2: off-road fallback when endpoint lies beyond 48m from any road
    if (resolved < 0) {
        for (int r = 0; r <= 18; ++r) {
            int bestX = -1, bestZ = -1;
            float bestCost = 1e30f;
            for (int dz = -r; dz <= r; ++dz) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    const int nx = ix + dx;
                    const int nz = iz + dz;
                    if (!isAnyPassable(nx, nz)) continue;
                    const float c =
                        static_cast<float>(cells_[static_cast<size_t>(nz) * gridW_ + nx]) +
                        std::hypot(static_cast<float>(dx), static_cast<float>(dz));
                    if (c < bestCost) {
                        bestCost = c;
                        bestX = nx;
                        bestZ = nz;
                    }
                }
            }
            if (bestX >= 0) {
                resolved = bestZ * gridW_ + bestX;
                ix = bestX;
                iz = bestZ;
                break;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (snapMemo_.size() >= kMaxSnapMemoEntries) snapMemo_.clear();
        snapMemo_[memoKey] = resolved;
    }
    return resolved >= 0;
}

RoadPathResult RoadNavGrid::FindPath(float startX, float startZ, float goalX, float goalZ,
                                     const std::set<std::string>* finishedQuests,
                                     bool respectRoadblocks) const {
    RoadPathResult res;
    res.straightMeters = Dist2D(goalX - startX, goalZ - startZ);
    if (!loaded_ || res.straightMeters < 6.0f) {
        res.valid = res.straightMeters >= 0.0f;
        res.roadMeters = res.straightMeters;
        res.points = {Vec2{startX, startZ}, Vec2{goalX, goalZ}};
        return res;
    }

    const size_t total = static_cast<size_t>(gridW_) * static_cast<size_t>(gridH_);
    const uint64_t routeBlockerMask =
        respectRoadblocks ? ComputeRouteBlockerMask(startX, startZ, goalX, goalZ, finishedQuests)
                          : 0ULL;
    const std::shared_ptr<const TerrainCostLayer> costLayer =
        (routeBlockerMask != 0ULL) ? GetOrBuildCostLayer(routeBlockerMask) : nullptr;

    thread_local AStarScratch s_scratch;

    auto runAStar = [&](const float* costGrid, const TerrainCostLayer* snapLayer,
                        std::vector<int32_t>& outCells, float& outWeighted,
                        uint8_t* hitBlockerId, const TerrainCostLayer* detectHitLayer,
                        float costCutoff = 1e30f) -> bool {
        outCells.clear();
        outWeighted = 0.0f;
        int sx = 0, sz = 0, gx = 0, gz = 0;
        WorldToCell(startX, startZ, sx, sz);
        WorldToCell(goalX, goalZ, gx, gz);
        if (!SnapToPassable(sx, sz, snapLayer) || !SnapToPassable(gx, gz, snapLayer)) {
            return false;
        }

        const int w = static_cast<int>(gridW_);
        const int h = static_cast<int>(gridH_);
        const int32_t startIdx = sz * w + sx;
        const int32_t goalIdx = gz * w + gx;
        if (startIdx == goalIdx) {
            outCells.push_back(startIdx);
            return true;
        }

        const uint32_t curStamp = s_scratch.Prepare(total);
        uint32_t* __restrict seen = s_scratch.seenStamp.data();
        float* __restrict gScore = s_scratch.gScore.data();
        int32_t* __restrict parent = s_scratch.parent.data();
        auto& open = s_scratch.openHeap;
        constexpr AStarNodeGreater kCmp{};

        const float cellM = cellMeters_;
        const float diagM = kDiagDelta * cellMeters_;
        auto heuristic = [&](int x, int z) noexcept -> float {
            const int dx = std::abs(gx - x);
            const int dz = std::abs(gz - z);
            const int hi = dx > dz ? dx : dz;
            const int lo = dx > dz ? dz : dx;
            return static_cast<float>(hi) * cellM + static_cast<float>(lo) * diagM;
        };

        const float hStart = heuristic(sx, sz);
        if (hStart >= costCutoff) return false;

        seen[static_cast<size_t>(startIdx)] = curStamp;
        gScore[static_cast<size_t>(startIdx)] = 0.0f;
        parent[static_cast<size_t>(startIdx)] = -1;
        open.push_back(AStarNode{hStart, 0.0f, startIdx});

        bool reached = false;
        while (!open.empty()) {
            std::pop_heap(open.begin(), open.end(), kCmp);
            const AStarNode top = open.back();
            open.pop_back();

            // Admissible branch-and-bound cutoff: since heuristic is consistent and >= 0,
            // no remaining path in the heap can achieve total cost < top.f.
            if (top.f >= costCutoff) break;

            const size_t curU = static_cast<size_t>(top.idx);
            const float gCur = gScore[curU];
            if (top.g > gCur + 1e-4f) continue;  // Stale heap entry (no heuristic recompute!)
            if (top.idx == goalIdx) {
                reached = true;
                break;
            }

            const int cx = top.idx % w;
            const int cz = top.idx / w;
            const float cCur = costGrid[curU];

            for (int dir = 0; dir < 8; ++dir) {
                const int nx = cx + kDx[dir];
                const int nz = cz + kDz[dir];
                if (static_cast<unsigned>(nx) >= static_cast<unsigned>(w) ||
                    static_cast<unsigned>(nz) >= static_cast<unsigned>(h)) {
                    continue;
                }
                const size_t nIdx =
                    static_cast<size_t>(nz) * static_cast<size_t>(w) + static_cast<size_t>(nx);
                const float cNext = costGrid[nIdx];
                if (cNext <= 0.0f) continue;
                // Prevent diagonal corner cutting across impassable / blocked walls.
                if (dir >= 4 &&
                    (costGrid[static_cast<size_t>(cz) * w + static_cast<size_t>(nx)] <= 0.0f ||
                     costGrid[static_cast<size_t>(nz) * w + static_cast<size_t>(cx)] <= 0.0f)) {
                    continue;
                }

                const float candG = gCur + (cCur + cNext) * edgeHalfScale_[dir];
                if (seen[nIdx] != curStamp || candG < gScore[nIdx]) {
                    const float candF = candG + heuristic(nx, nz);
                    if (candF >= costCutoff) continue;
                    seen[nIdx] = curStamp;
                    gScore[nIdx] = candG;
                    parent[nIdx] = top.idx;
                    open.push_back(AStarNode{candF, candG, static_cast<int32_t>(nIdx)});
                    std::push_heap(open.begin(), open.end(), kCmp);
                }
            }
        }

        if (!reached) return false;
        outWeighted = gScore[static_cast<size_t>(goalIdx)];

        const uint8_t* detectIds =
            (hitBlockerId && detectHitLayer) ? detectHitLayer->blockerIds.data() : nullptr;
        int32_t cur = goalIdx;
        while (cur >= 0) {
            outCells.push_back(cur);
            if (detectIds && *hitBlockerId == 0 && detectIds[static_cast<size_t>(cur)] != 0) {
                *hitBlockerId = detectIds[static_cast<size_t>(cur)];
            }
            if (cur == startIdx) break;
            cur = parent[static_cast<size_t>(cur)];
        }
        std::reverse(outCells.begin(), outCells.end());
        return !outCells.empty();
    };

    std::vector<int32_t> pathCells;
    float weightedCost = 0.0f;
    bool usedSoftFallback = false;
    const float* pass1Grid = costLayer ? costLayer->hardCosts.data() : searchBaseCosts_.data();
    if (!runAStar(pass1Grid, costLayer.get(), pathCells, weightedCost, nullptr, nullptr)) {
        if (!costLayer ||
            !runAStar(costLayer->softCosts.data(), nullptr, pathCells, weightedCost,
                      nullptr, nullptr)) {
            return res;
        }
        usedSoftFallback = true;
    }

    // Triangle-inequality blocker ellipse culling + admissible branch-and-bound cutoff:
    // Only run the secondary unblocked comparison A* if at least one active blocker actually
    // sits inside the admissible cost ellipse where a shortcut through that blocker is possible,
    // and prune any search branch whose f-score cannot beat (weightedCost - 35.0f).
    if (!usedSoftFallback && costLayer != nullptr && !costLayer->activeBlockers.empty() &&
        weightedCost > 35.0f) {
        bool blockerInEllipse = false;
        for (int32_t bi : costLayer->activeBlockers) {
            const RoadBlocker& rb = blockers_[static_cast<size_t>(bi)];
            const float minViaBlocker = Dist2D(startX - rb.x, startZ - rb.z) +
                                        Dist2D(goalX - rb.x, goalZ - rb.z) -
                                        (rb.radius * 2.0f + 120.0f);
            if (minViaBlocker + 35.0f < weightedCost) {
                blockerInEllipse = true;
                break;
            }
        }
        if (!blockerInEllipse) {
            secondPassCulled_.fetch_add(1, std::memory_order_relaxed);
        } else {
            std::vector<int32_t> unblockedCells;
            float unblockedWeighted = 0.0f;
            uint8_t hitTag = 0;
            const float unblockedCutoff = weightedCost - 35.0f;
            if (runAStar(searchBaseCosts_.data(), nullptr, unblockedCells, unblockedWeighted,
                         &hitTag, costLayer.get(), unblockedCutoff) &&
                hitTag > 0 && weightedCost > unblockedWeighted + 35.0f &&
                static_cast<size_t>(hitTag - 1) < blockers_.size()) {
                res.detouredAroundBlocker = true;
                res.avoidedBlockerQuestId = blockers_[static_cast<size_t>(hitTag - 1)].questId;
            }
        }
    }

    std::vector<Vec2> rawPts;
    rawPts.reserve(pathCells.size() + 2);
    rawPts.push_back(Vec2{startX, startZ});

    float offroadLen = 0.0f;
    int roadCellHits = 0;

    for (size_t i = 0; i < pathCells.size(); ++i) {
        const int idx = pathCells[i];
        const int ix = idx % gridW_;
        const int iz = idx / gridW_;
        const Vec2 wp = CellToWorld(ix, iz);
        if (cells_[static_cast<size_t>(idx)] <= 30) ++roadCellHits;
        if (i > 0) {
            const Vec2& prev = rawPts.back();
            const float seg = Dist2D(wp.x - prev.x, wp.z - prev.z);
            if (cells_[static_cast<size_t>(idx)] > 30) offroadLen += seg;
        } else {
            offroadLen += Dist2D(wp.x - startX, wp.z - startZ);
        }
        rawPts.push_back(wp);
    }
    if (!rawPts.empty()) {
        offroadLen += Dist2D(goalX - rawPts.back().x, goalZ - rawPts.back().z);
    }
    rawPts.push_back(Vec2{goalX, goalZ});

    std::vector<Vec2> smoothed = SmoothGridCorners(SmoothGridCorners(rawPts));
    res.points = SimplifyPolyline(smoothed, 2.8f);

    float polyMeters = 0.0f;
    for (size_t i = 1; i < res.points.size(); ++i) {
        polyMeters += Dist2D(res.points[i].x - res.points[i - 1].x,
                             res.points[i].z - res.points[i - 1].z);
    }

    res.valid = true;
    res.usedRoadNetwork =
        (roadCellHits >= 3) &&
        (static_cast<float>(roadCellHits) /
             static_cast<float>(std::max<size_t>(1, pathCells.size())) >=
         0.55f);
    res.roadMeters = std::max(res.straightMeters, polyMeters);
    res.offroadMeters = offroadLen;
    res.weightedCost = weightedCost;
    return res;
}

void RoadRouteCache::Clear() {
    index_.clear();
    lru_.clear();
    hits_ = 0;
    misses_ = 0;
    symmetricHits_ = 0;
    evictions_ = 0;
}

void RoadRouteCache::SetLevel(const std::string& levelId) {
    if (levelId_ != levelId) {
        levelId_ = levelId;
        index_.clear();
        lru_.clear();
    }
}

const RoadPathResult& RoadRouteCache::InsertLru(const Key& k, RoadPathResult&& val) {
    if (maxEntries_ > 0 && index_.size() >= maxEntries_ && !lru_.empty()) {
        const auto tail = std::prev(lru_.end());
        index_.erase(tail->first);
        lru_.erase(tail);
        ++evictions_;
    }
    lru_.emplace_front(k, std::move(val));
    index_[k] = lru_.begin();
    return lru_.front().second;
}

const RoadPathResult& RoadRouteCache::GetOrCompute(const RoadNavGrid& grid, float startX,
                                                   float startZ, float goalX, float goalZ,
                                                   const std::set<std::string>* finishedQuests,
                                                   bool respectRoadblocks, bool staticEndpoints) {
    Key k;
    const float startScale = staticEndpoints ? 0.25f : 0.125f;  // 4m static vs 8m moving truck
    k.sx = static_cast<int32_t>(std::lround(startX * startScale));
    k.sz = static_cast<int32_t>(std::lround(startZ * startScale));
    k.gx = static_cast<int32_t>(std::lround(goalX * 0.25f));
    k.gz = static_cast<int32_t>(std::lround(goalZ * 0.25f));
    k.blockerMask = grid.ComputeBlockerMask(finishedQuests, respectRoadblocks);
    k.flags = static_cast<uint8_t>((respectRoadblocks ? 1u : 0u) | (staticEndpoints ? 2u : 0u));

    if (const auto it = index_.find(k); it != index_.end()) {
        ++hits_;
        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->second;
    }

    // Symmetric static-endpoint memoization: on undirected terrain grids,
    // B->A has identical road distance & reversed polyline to A->B.
    if (staticEndpoints && (k.sx != k.gx || k.sz != k.gz)) {
        Key rev = k;
        rev.sx = k.gx;
        rev.sz = k.gz;
        rev.gx = k.sx;
        rev.gz = k.sz;
        if (const auto rit = index_.find(rev); rit != index_.end()) {
            ++hits_;
            ++symmetricHits_;
            lru_.splice(lru_.begin(), lru_, rit->second);
            RoadPathResult reversed = rit->second->second;
            std::reverse(reversed.points.begin(), reversed.points.end());
            return InsertLru(k, std::move(reversed));
        }
    }

    ++misses_;
    RoadPathResult computed =
        grid.FindPath(startX, startZ, goalX, goalZ, finishedQuests, respectRoadblocks);
    return InsertLru(k, std::move(computed));
}

PolylineProximity EvalPolylineProximity(const std::vector<Vec2>& polyline, float px, float pz,
                                        float corridorMeters) {
    PolylineProximity out;
    if (polyline.size() < 2) return out;

    float totalLen = 0.0f;
    for (size_t i = 1; i < polyline.size(); ++i) {
        totalLen += Dist2D(polyline[i].x - polyline[i - 1].x, polyline[i].z - polyline[i - 1].z);
    }
    if (totalLen < 1.0f) return out;

    float accum = 0.0f;
    for (size_t i = 1; i < polyline.size(); ++i) {
        const Vec2& a = polyline[i - 1];
        const Vec2& b = polyline[i];
        const float dx = b.x - a.x;
        const float dz = b.z - a.z;
        const float segLen = Dist2D(dx, dz);
        if (segLen < 1e-3f) continue;

        const float t =
            std::clamp(((px - a.x) * dx + (pz - a.z) * dz) / (segLen * segLen), 0.0f, 1.0f);
        const float qx = a.x + t * dx;
        const float qz = a.z + t * dz;
        const float d = Dist2D(px - qx, pz - qz);
        if (d < out.minDistanceMeters) {
            out.minDistanceMeters = d;
            const float coveredLen = accum + t * segLen;
            out.progressFraction = coveredLen / totalLen;
            out.nearestX = qx;
            out.nearestZ = qz;
            out.remainingMeters = std::max(0.0f, totalLen - coveredLen);
        }
        accum += segLen;
    }
    out.withinCorridor = (out.minDistanceMeters <= corridorMeters);
    return out;
}

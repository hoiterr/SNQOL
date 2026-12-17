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

constexpr float kDiagDelta = 0.41421356f;
constexpr float kOffroadScale = 2.0f;
constexpr float kBuiltBridgeDeckCost = 1.2f;
constexpr float kBlockerPadMeters = 36.0f;
constexpr float kBlockerCoreSoftPenalty = 60.0f;
constexpr float kBlockerOffroadPadPenalty = 400.0f;
constexpr size_t kMaxMemoCostLayers = 24;
constexpr size_t kMaxSnapMemoEntries = 4096;

std::string ToUpperAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'a' && c <= 'z') ? (c - 32) : c);
    }
    return out;
}

std::string ToLowerAscii(std::string_view s) {
    std::string out(s.size(), '\0');
    for (size_t i = 0; i < s.size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        out[i] = static_cast<char>((c >= 'A' && c <= 'Z') ? (c + 32) : c);
    }
    return out;
}

float PointToSegmentDist(float px, float pz, float ax, float az, float bx, float bz) {
    const float dx = bx - ax;
    const float dz = bz - az;
    const float lenSq = dx * dx + dz * dz;
    if (lenSq <= 1e-5f) return std::hypot(px - ax, pz - az);
    const float t = std::clamp(((px - ax) * dx + (pz - az) * dz) / lenSq, 0.0f, 1.0f);
    return std::hypot(px - (ax + t * dx), pz - (az + t * dz));
}

template <typename T>
bool ReadPod(const uint8_t* data, size_t size, size_t& off, T& out) {
    if (off + sizeof(T) > size) return false;
    std::memcpy(&out, data + off, sizeof(T));
    off += sizeof(T);
    return true;
}

inline float Dist2D(float dx, float dz) { return std::sqrt(dx * dx + dz * dz); }

// 12-byte cache-packed heap node carrying (x, z) coordinates to eliminate
// integer division/modulo (% w, / w) inside the A* inner loop while cutting heap bandwidth 25%.
struct AStarNode {
    float f;
    int32_t idx;
    uint16_t x;
    uint16_t z;
};

// Cache-friendly 4-ary min-heap (half the tree height of a binary heap; all 4 children
// occupy a single 64-byte cache line).
inline void Heap4Push(std::vector<AStarNode>& heap, const AStarNode& node) {
    size_t i = heap.size();
    heap.push_back(node);
    while (i > 0) {
        const size_t parent = (i - 1) >> 2;
        if (heap[parent].f <= node.f) break;
        heap[i] = heap[parent];
        i = parent;
    }
    heap[i] = node;
}

inline AStarNode Heap4Pop(std::vector<AStarNode>& heap) noexcept {
    const AStarNode top = heap[0];
    const AStarNode last = heap.back();
    heap.pop_back();
    const size_t n = heap.size();
    if (n > 0) {
        size_t i = 0;
        for (;;) {
            const size_t c0 = (i << 2) + 1;
            if (c0 >= n) break;
            size_t best = c0;
            float bestF = heap[c0].f;
            const size_t cEnd = (c0 + 4 < n) ? (c0 + 4) : n;
            for (size_t c = c0 + 1; c < cEnd; ++c) {
                if (heap[c].f < bestF) {
                    bestF = heap[c].f;
                    best = c;
                }
            }
            if (last.f <= bestF) break;
            heap[i] = heap[best];
            i = best;
        }
        heap[i] = last;
    }
    return top;
}

// Reusable per-thread generation-stamped bidirectional A* scratchpad:
// uses even/odd stamp pairs (openStamp, closedStamp) to eliminate per-search O(W*H) clears
// and reject already-settled cells in O(1) before touching gScore or heuristic math.
struct AStarScratch {
    uint32_t stamp = 0;
    std::vector<uint32_t> seenF;
    std::vector<float> gF;
    std::vector<int32_t> parentF;
    std::vector<AStarNode> openF;

    std::vector<uint32_t> seenR;
    std::vector<float> gR;
    std::vector<int32_t> parentR;
    std::vector<AStarNode> openR;

    void Prepare(size_t totalCells, uint32_t& openStampOut, uint32_t& closedStampOut) {
        if (seenF.size() < totalCells) {
            seenF.assign(totalCells, 0u);
            gF.resize(totalCells);
            parentF.resize(totalCells);
            seenR.assign(totalCells, 0u);
            gR.resize(totalCells);
            parentR.resize(totalCells);
            stamp = 0;
        }
        if (stamp >= 0xFFFFFFFCu) {
            std::fill(seenF.begin(), seenF.end(), 0u);
            std::fill(seenR.begin(), seenR.end(), 0u);
            stamp = 0;
        }
        openStampOut = stamp + 1u;
        closedStampOut = stamp + 2u;
        stamp = closedStampOut;
        openF.clear();
        openR.clear();
        if (openF.capacity() < 4096) openF.reserve(4096);
        if (openR.capacity() < 4096) openR.reserve(4096);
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
    minPassableCost_ = 1.0f;
    cells_.clear();
    hasTerrainLayers_ = false;
    snowClass_.clear();
    waterClass_.clear();
    mudClass_.clear();
    baseComponentId_.clear();
    baseCosts_.clear();
    searchBaseCosts_.clear();
    blockers_.clear();
    allBlockerMask_ = 0ULL;
    healedPermanentBridgeCount_ = 0;
    ClearMemoCaches();
}

void RoadNavGrid::PrecomputeBaseComponents() {
    const size_t total = cells_.size();
    baseComponentId_.assign(total, 0u);
    if (total == 0 || gridW_ == 0 || gridH_ == 0) return;

    const int w = static_cast<int>(gridW_);
    const int h = static_cast<int>(gridH_);
    std::vector<int32_t> queue;
    queue.reserve(4096);
    uint16_t nextComp = 0u;

    for (size_t i = 0; i < total; ++i) {
        if (cells_[i] == 0 || baseComponentId_[i] != 0u) continue;
        if (nextComp == 65535u) {
            // Saturated uint16_t component space: disable component culling safely.
            baseComponentId_.clear();
            return;
        }
        ++nextComp;
        baseComponentId_[i] = nextComp;
        queue.clear();
        queue.push_back(static_cast<int32_t>(i));
        for (size_t head = 0; head < queue.size(); ++head) {
            const int32_t cur = queue[head];
            const int cx = cur % w;
            const int cz = cur / w;
            const size_t cu = static_cast<size_t>(cur);
            if (cx > 0 && cells_[cu - 1] > 0 && baseComponentId_[cu - 1] == 0u) {
                baseComponentId_[cu - 1] = nextComp;
                queue.push_back(cur - 1);
            }
            if (cx + 1 < w && cells_[cu + 1] > 0 && baseComponentId_[cu + 1] == 0u) {
                baseComponentId_[cu + 1] = nextComp;
                queue.push_back(cur + 1);
            }
            if (cz > 0 && cells_[cu - static_cast<size_t>(w)] > 0 &&
                baseComponentId_[cu - static_cast<size_t>(w)] == 0u) {
                baseComponentId_[cu - static_cast<size_t>(w)] = nextComp;
                queue.push_back(cur - w);
            }
            if (cz + 1 < h && cells_[cu + static_cast<size_t>(w)] > 0 &&
                baseComponentId_[cu + static_cast<size_t>(w)] == 0u) {
                baseComponentId_[cu + static_cast<size_t>(w)] = nextComp;
                queue.push_back(cur + w);
            }
        }
    }
}

namespace {

// Estimate the unit tangent pointing OUT of a road stub into an adjacent impassable water/gap
// using road cells (<= 30) in the same connected component within 2..6 cells behind (x, z).
bool ComputeRoadStubOutDir(const std::vector<uint8_t>& cells,
                           const std::vector<uint16_t>& compIds, int w, int h, int x, int z,
                           uint16_t comp, float& outUx, float& outUz) {
    float sx = 0.0f;
    float sz = 0.0f;
    int cnt = 0;
    for (int dz = -6; dz <= 6; ++dz) {
        const int nz = z + dz;
        if (nz < 0 || nz >= h) continue;
        const size_t rowBase = static_cast<size_t>(nz) * static_cast<size_t>(w);
        for (int dx = -6; dx <= 6; ++dx) {
            const int d2 = dx * dx + dz * dz;
            if (d2 < 4 || d2 > 36) continue;
            const int nx = x + dx;
            if (nx < 0 || nx >= w) continue;
            const size_t idx = rowBase + static_cast<size_t>(nx);
            const uint8_t v = cells[idx];
            if (v == 0 || v > 30) continue;
            if (compIds[idx] != comp) continue;
            const float invD = 1.0f / std::sqrt(static_cast<float>(d2));
            sx += static_cast<float>(-dx) * invD;
            sz += static_cast<float>(-dz) * invD;
            ++cnt;
        }
    }
    if (cnt < 2) return false;
    const float len = std::hypot(sx, sz);
    if (len < 0.25f * static_cast<float>(cnt)) return false;
    outUx = sx / len;
    outUz = sz / len;
    return true;
}

// Verify that a bridge span from (ax,az) to (bx,bz) actually crosses impassable cells (0)
// without cutting through any 3rd terrain component.
int CountSpanWaterAndCheckClean(const std::vector<uint8_t>& cells,
                                const std::vector<uint16_t>& compIds, int w, int h, int ax, int az,
                                int bx, int bz, uint16_t ca, uint16_t cb) {
    const int steps = std::max(std::abs(bx - ax), std::abs(bz - az));
    if (steps < 2) return 0;
    int waterCount = 0;
    for (int s = 1; s < steps; ++s) {
        const float t = static_cast<float>(s) / static_cast<float>(steps);
        const int cx = static_cast<int>(std::lround(static_cast<float>(ax) +
                                                    static_cast<float>(bx - ax) * t));
        const int cz = static_cast<int>(std::lround(static_cast<float>(az) +
                                                    static_cast<float>(bz - az) * t));
        if (cx < 0 || cx >= w || cz < 0 || cz >= h) return -1;
        const size_t idx = static_cast<size_t>(cz) * static_cast<size_t>(w) + static_cast<size_t>(cx);
        if (cells[idx] == 0) {
            ++waterCount;
        } else {
            const uint16_t c = compIds[idx];
            if (c != ca && c != cb) return -1;
        }
    }
    return waterCount;
}

}  // namespace

// Repair permanent pre-built 3D bridges & shallow river crossings whose water mask severed
// mapped roads (cells <= 30) across two disconnected terrain components. Strictly excludes
// every quest-blocker zone so unbuilt mission bridges are never falsely bridged.
void RoadNavGrid::HealPermanentBridgeGaps() {
    healedPermanentBridgeCount_ = 0;
    if (baseComponentId_.empty() || gridW_ < 8 || gridH_ < 8) return;

    const int w = static_cast<int>(gridW_);
    const int h = static_cast<int>(gridH_);
    constexpr int kMinMajorCompCells = 250;

    uint16_t maxComp = 0;
    for (uint16_t c : baseComponentId_) {
        if (c > maxComp) maxComp = c;
    }
    if (maxComp < 2) return;

    std::vector<int> compSize(static_cast<size_t>(maxComp) + 1, 0);
    for (uint16_t c : baseComponentId_) {
        if (c != 0u) ++compSize[c];
    }
    int majorCount = 0;
    for (uint16_t c = 1; c <= maxComp; ++c) {
        if (compSize[c] >= kMinMajorCompCells) ++majorCount;
    }
    if (majorCount < 2) return;

    struct RoadStub {
        int x = 0;
        int z = 0;
        uint16_t comp = 0;
        float ux = 0.0f;
        float uz = 0.0f;
    };
    std::vector<RoadStub> stubs;
    stubs.reserve(512);
    for (int z = 1; z < h - 1; ++z) {
        const size_t rowBase = static_cast<size_t>(z) * static_cast<size_t>(w);
        for (int x = 1; x < w - 1; ++x) {
            const size_t idx = rowBase + static_cast<size_t>(x);
            const uint8_t v = cells_[idx];
            if (v == 0 || v > 30) continue;
            const uint16_t c = baseComponentId_[idx];
            if (c == 0u || compSize[c] < kMinMajorCompCells) continue;
            if (cells_[idx - 1] != 0 && cells_[idx + 1] != 0 &&
                cells_[idx - static_cast<size_t>(w)] != 0 &&
                cells_[idx + static_cast<size_t>(w)] != 0) {
                continue;
            }
            float ux = 0.0f, uz = 0.0f;
            if (ComputeRoadStubOutDir(cells_, baseComponentId_, w, h, x, z, c, ux, uz)) {
                stubs.push_back(RoadStub{x, z, c, ux, uz});
            }
        }
    }
    if (stubs.size() < 2) return;

    constexpr int kBinSz = 16;
    const int bw = (w + kBinSz - 1) / kBinSz;
    const int bh = (h + kBinSz - 1) / kBinSz;
    std::vector<std::vector<int>> bins(static_cast<size_t>(bw) * static_cast<size_t>(bh));
    for (int i = 0; i < static_cast<int>(stubs.size()); ++i) {
        const int bx = stubs[static_cast<size_t>(i)].x / kBinSz;
        const int bz = stubs[static_cast<size_t>(i)].z / kBinSz;
        bins[static_cast<size_t>(bz * bw + bx)].push_back(i);
    }

    struct BridgeCand {
        float score = 0.0f;
        int ax = 0, az = 0;
        int bx = 0, bz = 0;
        uint16_t ca = 0, cb = 0;
        float distM = 0.0f;
        float alignA = 0.0f, alignB = 0.0f;
    };
    std::vector<BridgeCand> cands;
    constexpr float kMaxGapMeters = 68.0f;
    const float maxGapCells = std::min(kMaxGapMeters * invCellMeters_, 17.5f);
    const float maxGapCells2 = maxGapCells * maxGapCells;

    auto nearAnyBlocker = [&](const Vec2& wa, const Vec2& wb) -> bool {
        for (const RoadBlocker& rb : blockers_) {
            if (PointToSegmentDist(rb.x, rb.z, wa.x, wa.z, wb.x, wb.z) <= rb.radius + 26.0f) {
                return true;
            }
        }
        return false;
    };

    for (int i = 0; i < static_cast<int>(stubs.size()); ++i) {
        const RoadStub& a = stubs[static_cast<size_t>(i)];
        const int bx0 = std::max(0, (a.x / kBinSz) - 1);
        const int bx1 = std::min(bw - 1, (a.x / kBinSz) + 1);
        const int bz0 = std::max(0, (a.z / kBinSz) - 1);
        const int bz1 = std::min(bh - 1, (a.z / kBinSz) + 1);
        for (int gz = bz0; gz <= bz1; ++gz) {
            for (int gx = bx0; gx <= bx1; ++gx) {
                for (int k : bins[static_cast<size_t>(gz * bw + gx)]) {
                    if (k <= i) continue;
                    const RoadStub& b = stubs[static_cast<size_t>(k)];
                    if (a.comp == b.comp) continue;
                    const float dx = static_cast<float>(b.x - a.x);
                    const float dz = static_cast<float>(b.z - a.z);
                    const float d2 = dx * dx + dz * dz;
                    if (d2 < 4.0f || d2 > maxGapCells2) continue;
                    const float d = std::sqrt(d2);
                    const float dirx = dx / d;
                    const float dirz = dz / d;
                    const float alignA = a.ux * dirx + a.uz * dirz;
                    const float alignB = -(b.ux * dirx + b.uz * dirz);
                    if (alignA < 0.50f || alignB < 0.50f) continue;
                    const int water = CountSpanWaterAndCheckClean(
                        cells_, baseComponentId_, w, h, a.x, a.z, b.x, b.z, a.comp, b.comp);
                    if (water <= 0) continue;
                    const Vec2 wa = CellToWorld(a.x, a.z);
                    const Vec2 wb = CellToWorld(b.x, b.z);
                    if (nearAnyBlocker(wa, wb)) continue;
                    const float distM = d * cellMeters_;
                    const float score = distM + (2.0f - alignA - alignB) * 28.0f;
                    cands.push_back(
                        BridgeCand{score, a.x, a.z, b.x, b.z, a.comp, b.comp, distM, alignA, alignB});
                }
            }
        }
    }
    if (cands.empty()) return;

    std::sort(cands.begin(), cands.end(),
              [](const BridgeCand& a, const BridgeCand& b) { return a.score < b.score; });

    std::vector<uint16_t> parent(static_cast<size_t>(maxComp) + 1);
    for (uint16_t c = 0; c <= maxComp; ++c) parent[c] = c;
    auto findRoot = [&](uint16_t x) -> uint16_t {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };

    std::vector<BridgeCand> chosen;
    for (const BridgeCand& c : cands) {
        const uint16_t ra = findRoot(c.ca);
        const uint16_t rb = findRoot(c.cb);
        const bool newConn = (ra != rb);
        // Always accept spanning-tree bridges reconnecting disconnected landmasses; also accept
        // additional distinct short collinear highway crossings (<= 36m, >= 48m apart) so maps
        // with multiple real permanent bridges across the same river don't detour to one edge.
        if (!newConn && (c.distM > 36.0f || c.alignA < 0.65f || c.alignB < 0.65f)) continue;
        const float mx = 0.5f * static_cast<float>(c.ax + c.bx) * cellMeters_;
        const float mz = 0.5f * static_cast<float>(c.az + c.bz) * cellMeters_;
        bool tooClose = false;
        for (const BridgeCand& ex : chosen) {
            const float emx = 0.5f * static_cast<float>(ex.ax + ex.bx) * cellMeters_;
            const float emz = 0.5f * static_cast<float>(ex.az + ex.bz) * cellMeters_;
            if (Dist2D(mx - emx, mz - emz) < 48.0f) {
                tooClose = true;
                break;
            }
        }
        if (tooClose) continue;
        if (newConn) parent[ra] = rb;
        chosen.push_back(c);
    }
    if (chosen.empty()) return;

    constexpr uint8_t kBridgeDeckVal = 16;  // 1.6x packed bridge deck cost
    const float bridgeCost = cellCostLut_[kBridgeDeckVal];
    const float halfW = std::max(cellMeters_ * 0.95f, 4.5f);
    for (const BridgeCand& c : chosen) {
        const Vec2 wa = CellToWorld(c.ax, c.az);
        const Vec2 wb = CellToWorld(c.bx, c.bz);
        const float vx = wb.x - wa.x;
        const float vz = wb.z - wa.z;
        const float len = std::max(Dist2D(vx, vz), 1e-4f);
        const float ux = vx / len;
        const float uz = vz / len;
        // Extend 1 cell into each road stub so 4-connectivity into both banks is guaranteed.
        const Vec2 ea{wa.x - ux * cellMeters_, wa.z - uz * cellMeters_};
        const Vec2 eb{wb.x + ux * cellMeters_, wb.z + uz * cellMeters_};
        int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
        WorldToCell(std::min(ea.x, eb.x) - halfW, std::min(ea.z, eb.z) - halfW, x0, z0);
        WorldToCell(std::max(ea.x, eb.x) + halfW, std::max(ea.z, eb.z) + halfW, x1, z1);
        if (x0 > x1) std::swap(x0, x1);
        if (z0 > z1) std::swap(z0, z1);
        for (int nz = z0; nz <= z1; ++nz) {
            const size_t rowBase = static_cast<size_t>(nz) * static_cast<size_t>(w);
            for (int nx = x0; nx <= x1; ++nx) {
                const Vec2 wp = CellToWorld(nx, nz);
                if (PointToSegmentDist(wp.x, wp.z, ea.x, ea.z, eb.x, eb.z) <= halfW) {
                    const size_t idx = rowBase + static_cast<size_t>(nx);
                    if (cells_[idx] == 0) {
                        cells_[idx] = kBridgeDeckVal;
                        baseCosts_[idx] = bridgeCost;
                        searchBaseCosts_[idx] = bridgeCost;
                    }
                }
            }
        }
    }

    healedPermanentBridgeCount_ = chosen.size();
    PrecomputeBaseComponents();
}

bool RoadNavGrid::CanReachByComponents(int32_t startIdx, int32_t goalIdx,
                                       uint64_t builtMask) const noexcept {
    if (baseComponentId_.empty()) return true;
    const size_t su = static_cast<size_t>(startIdx);
    const size_t gu = static_cast<size_t>(goalIdx);
    if (su >= baseComponentId_.size() || gu >= baseComponentId_.size()) return true;
    const uint16_t cs = baseComponentId_[su];
    const uint16_t cg = baseComponentId_[gu];
    if (cs == 0u || cg == 0u || cs == cg) return true;
    if (builtMask == 0ULL) return false;

    // Small O(B) reachability closure over built bridge decks (at most 64 bridges).
    uint16_t reached[128];
    size_t reachedCount = 0;
    reached[reachedCount++] = cs;
    uint64_t remaining = builtMask;
    bool progress = true;
    while (progress && remaining != 0ULL) {
        progress = false;
        const size_t limit = std::min<size_t>(blockers_.size(), 64);
        for (size_t i = 0; i < limit; ++i) {
            const uint64_t bit = (1ULL << i);
            if ((remaining & bit) == 0ULL) continue;
            const auto& comps = blockers_[i].deckComponents;
            if (comps.size() < 2) {
                remaining &= ~bit;
                continue;
            }
            bool touchesReached = false;
            for (uint16_t c : comps) {
                for (size_t k = 0; k < reachedCount; ++k) {
                    if (reached[k] == c) {
                        touchesReached = true;
                        break;
                    }
                }
                if (touchesReached) break;
            }
            if (!touchesReached) continue;
            remaining &= ~bit;
            progress = true;
            for (uint16_t c : comps) {
                if (c == cg) return true;
                bool dup = false;
                for (size_t k = 0; k < reachedCount; ++k) {
                    if (reached[k] == c) {
                        dup = true;
                        break;
                    }
                }
                if (!dup && reachedCount < 128) reached[reachedCount++] = c;
            }
        }
    }
    return false;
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

void RoadNavGrid::PrecomputeBlockerDecks() {
    if (gridW_ == 0 || gridH_ == 0 || blockers_.empty()) return;

    constexpr int kSectors = 24;
    constexpr float kTwoPi = 6.28318530718f;
    constexpr int kMinMajorCompCells = 250;
    const float deckHalfWidth = std::max(cellMeters_ * 1.45f, 6.0f);

    std::vector<int> compSizes;
    if (!baseComponentId_.empty()) {
        uint16_t maxComp = 0;
        for (uint16_t c : baseComponentId_) {
            if (c > maxComp) maxComp = c;
        }
        compSizes.assign(static_cast<size_t>(maxComp) + 1, 0);
        for (uint16_t c : baseComponentId_) {
            if (c != 0u) ++compSizes[c];
        }
    }

    struct SectorHit {
        bool valid = false;
        float dist = 1e30f;
        float wx = 0.0f;
        float wz = 0.0f;
        float ux = 0.0f;
        float uz = 0.0f;
    };

    for (RoadBlocker& rb : blockers_) {
        rb.deckCells.clear();
        int cx = 0, cz = 0;
        WorldToCell(rb.x, rb.z, cx, cz);

        auto scanRing = [&](float rMin, float rMax, bool roadOnly, SectorHit sectors[kSectors]) {
            for (int s = 0; s < kSectors; ++s) sectors[s] = SectorHit{};
            const int cr = std::max(2, static_cast<int>(std::ceil(rMax * invCellMeters_)));
            const float rMinSq = rMin * rMin;
            const float rMaxSq = rMax * rMax;

            for (int dz = -cr; dz <= cr; ++dz) {
                const int nz = cz + dz;
                if (nz < 0 || nz >= gridH_) continue;
                const size_t rowBase = static_cast<size_t>(nz) * gridW_;
                for (int dx = -cr; dx <= cr; ++dx) {
                    const int nx = cx + dx;
                    if (nx < 0 || nx >= gridW_) continue;
                    const uint8_t v = cells_[rowBase + static_cast<size_t>(nx)];
                    if (v == 0) continue;
                    if (roadOnly && v > 30) continue;
                    const Vec2 wp = CellToWorld(nx, nz);
                    const float ex = wp.x - rb.x;
                    const float ez = wp.z - rb.z;
                    const float dSq = ex * ex + ez * ez;
                    if (dSq < rMinSq || dSq > rMaxSq) continue;
                    const float dist = std::sqrt(dSq);
                    float ang = std::atan2(ez, ex);
                    if (ang < 0.0f) ang += kTwoPi;
                    const int sec =
                        std::clamp(static_cast<int>(ang / kTwoPi * kSectors), 0, kSectors - 1);
                    if (dist < sectors[sec].dist) {
                        sectors[sec].valid = true;
                        sectors[sec].dist = dist;
                        sectors[sec].wx = wp.x;
                        sectors[sec].wz = wp.z;
                        sectors[sec].ux = ex / std::max(dist, 1e-4f);
                        sectors[sec].uz = ez / std::max(dist, 1e-4f);
                    }
                }
            }
        };

        auto findBestOpposingPair = [&](const SectorHit sectors[kSectors], int& outA,
                                        int& outB) -> bool {
            outA = -1;
            outB = -1;
            float bestScore = 1e30f;
            for (int i = 0; i < kSectors; ++i) {
                if (!sectors[i].valid) continue;
                for (int j = i + 1; j < kSectors; ++j) {
                    if (!sectors[j].valid) continue;
                    const float dot =
                        sectors[i].ux * sectors[j].ux + sectors[i].uz * sectors[j].uz;
                    if (dot > -0.25f) continue;  // Must be roughly opposite (>= ~105 deg)
                    const float centerDist = PointToSegmentDist(
                        rb.x, rb.z, sectors[i].wx, sectors[i].wz, sectors[j].wx, sectors[j].wz);
                    if (centerDist > std::max(rb.radius * 0.90f, 18.0f)) continue;
                    // Prefer opposing collinear abutments closest to the blocker center
                    const float score = (sectors[i].dist + sectors[j].dist) +
                                        (1.0f + dot) * 45.0f + centerDist * 1.2f;
                    if (score < bestScore) {
                        bestScore = score;
                        outA = i;
                        outB = j;
                    }
                }
            }
            return outA >= 0 && outB >= 0;
        };

        SectorHit sectors[kSectors];
        int bestA = -1, bestB = -1;
        const float innerR = std::max(4.0f, rb.radius * 0.65f);
        scanRing(innerR, rb.radius + 26.0f, true, sectors);
        bool foundPair = findBestOpposingPair(sectors, bestA, bestB);
        if (!foundPair) {
            scanRing(innerR, rb.radius + 46.0f, true, sectors);
            foundPair = findBestOpposingPair(sectors, bestA, bestB);
        }
        if (!foundPair) {
            scanRing(innerR, rb.radius + 32.0f, false, sectors);
            foundPair = findBestOpposingPair(sectors, bestA, bestB);
        }

        std::vector<int32_t> deck;
        auto addCapsule = [&](float ax, float az, float bx, float bz, float halfW) {
            const float minX = std::min(ax, bx) - halfW;
            const float maxX = std::max(ax, bx) + halfW;
            const float minZ = std::min(az, bz) - halfW;
            const float maxZ = std::max(az, bz) + halfW;
            int x0 = 0, z0 = 0, x1 = 0, z1 = 0;
            WorldToCell(minX, minZ, x0, z0);
            WorldToCell(maxX, maxZ, x1, z1);
            if (x0 > x1) std::swap(x0, x1);
            if (z0 > z1) std::swap(z0, z1);
            for (int nz = z0; nz <= z1; ++nz) {
                const int32_t rowBase = nz * static_cast<int32_t>(gridW_);
                for (int nx = x0; nx <= x1; ++nx) {
                    const Vec2 wp = CellToWorld(nx, nz);
                    if (PointToSegmentDist(wp.x, wp.z, ax, az, bx, bz) <= halfW) {
                        deck.push_back(rowBase + nx);
                    }
                }
            }
        };

        if (foundPair) {
            const SectorHit& a = sectors[bestA];
            const SectorHit& b = sectors[bestB];
            // Extend 1 cell past each abutment into the road so connectivity is guaranteed
            const float ext = cellMeters_ * 1.15f;
            const float ax = a.wx + a.ux * ext;
            const float az = a.wz + a.uz * ext;
            const float bx = b.wx + b.ux * ext;
            const float bz = b.wz + b.uz * ext;
            const float chordCenterDist = PointToSegmentDist(rb.x, rb.z, ax, az, bx, bz);
            if (chordCenterDist <= std::max(rb.radius * 0.45f, 8.0f)) {
                addCapsule(ax, az, bx, bz, deckHalfWidth);
            } else {
                addCapsule(ax, az, rb.x, rb.z, deckHalfWidth);
                addCapsule(rb.x, rb.z, bx, bz, deckHalfWidth);
            }
            // If a 3rd road branch meets a T-junction blocker closely, connect it to the center too
            for (int s = 0; s < kSectors; ++s) {
                if (!sectors[s].valid || s == bestA || s == bestB) continue;
                if (sectors[s].dist > rb.radius + 16.0f) continue;
                const float dotA = sectors[s].ux * a.ux + sectors[s].uz * a.uz;
                const float dotB = sectors[s].ux * b.ux + sectors[s].uz * b.uz;
                if (dotA < 0.25f && dotB < 0.25f) {
                    addCapsule(sectors[s].wx + sectors[s].ux * ext,
                               sectors[s].wz + sectors[s].uz * ext, rb.x, rb.z, deckHalfWidth);
                    break;
                }
            }
        } else {
            // Fallback for isolated offroad rockfalls: smooth existing passable cells in core
            const float coreR = std::max(6.0f, rb.radius * 0.70f);
            const int cr = std::max(1, static_cast<int>(std::ceil(coreR * invCellMeters_)));
            const float coreRSq = coreR * coreR;
            for (int dz = -cr; dz <= cr; ++dz) {
                const int nz = cz + dz;
                if (nz < 0 || nz >= gridH_) continue;
                const int32_t rowBase = nz * static_cast<int32_t>(gridW_);
                for (int dx = -cr; dx <= cr; ++dx) {
                    const int nx = cx + dx;
                    if (nx < 0 || nx >= gridW_) continue;
                    const size_t idx = static_cast<size_t>(rowBase + nx);
                    if (cells_[idx] == 0) continue;
                    const Vec2 wp = CellToWorld(nx, nz);
                    const float ex = wp.x - rb.x;
                    const float ez = wp.z - rb.z;
                    if (ex * ex + ez * ez <= coreRSq) {
                        deck.push_back(rowBase + nx);
                    }
                }
            }
        }

        std::sort(deck.begin(), deck.end());
        deck.erase(std::unique(deck.begin(), deck.end()), deck.end());
        rb.deckCells = std::move(deck);

        auto refreshDeckComponents = [&]() {
            rb.deckComponents.clear();
            if (baseComponentId_.empty()) return;
            const int w = static_cast<int>(gridW_);
            const int h = static_cast<int>(gridH_);
            auto addComp = [&](size_t idx) {
                const uint16_t cid = baseComponentId_[idx];
                if (cid != 0u &&
                    std::find(rb.deckComponents.begin(), rb.deckComponents.end(), cid) ==
                        rb.deckComponents.end()) {
                    rb.deckComponents.push_back(cid);
                }
            };
            for (int32_t cellIdxSigned : rb.deckCells) {
                if (cellIdxSigned < 0) continue;
                const size_t cu = static_cast<size_t>(cellIdxSigned);
                if (cu >= baseComponentId_.size()) continue;
                addComp(cu);
                const int x = cellIdxSigned % w;
                const int z = cellIdxSigned / w;
                if (x > 0) addComp(cu - 1);
                if (x + 1 < w) addComp(cu + 1);
                if (z > 0) addComp(cu - static_cast<size_t>(w));
                if (z + 1 < h) addComp(cu + static_cast<size_t>(w));
            }
        };

        // Record distinct base-terrain components touched by this bridge deck or its 4-neighbors
        // so CanReachByComponents can prove water-island unreachability in O(1).
        refreshDeckComponents();

        // Bank-offset quest bridge recovery: many SnowRunner bridge delivery zones sit on Bank 1
        // (0m from Bank 1 road, 45..100m from Bank 2 road across the river). When the centered
        // abutment search only touches 1 major component, look for an aligned opposing road stub
        // in a different major component across water and extend the built-bridge deck to it.
        if (!compSizes.empty()) {
            uint16_t homeComp = 0u;
            int majorDeckComps = 0;
            for (uint16_t c : rb.deckComponents) {
                if (c < compSizes.size() && compSizes[c] >= kMinMajorCompCells) {
                    homeComp = c;
                    ++majorDeckComps;
                }
            }
            if (majorDeckComps == 1 && homeComp != 0u) {
                const int w = static_cast<int>(gridW_);
                const int h = static_cast<int>(gridH_);
                // Find nearest Bank-1 road abutment (water-edge preferred) near the quest zone
                int homeX = -1, homeZ = -1;
                float bestHomeScore = 1e30f;
                const float homeR = rb.radius + 26.0f;
                const int homeCr = std::max(2, static_cast<int>(std::ceil(homeR * invCellMeters_)));
                for (int dz = -homeCr; dz <= homeCr; ++dz) {
                    const int nz = cz + dz;
                    if (nz <= 0 || nz >= h - 1) continue;
                    const size_t rowBase = static_cast<size_t>(nz) * static_cast<size_t>(w);
                    for (int dx = -homeCr; dx <= homeCr; ++dx) {
                        const int nx = cx + dx;
                        if (nx <= 0 || nx >= w - 1) continue;
                        const size_t idx = rowBase + static_cast<size_t>(nx);
                        const uint8_t v = cells_[idx];
                        if (v == 0 || v > 30 || baseComponentId_[idx] != homeComp) continue;
                        const Vec2 wp = CellToWorld(nx, nz);
                        const float d = Dist2D(wp.x - rb.x, wp.z - rb.z);
                        if (d > homeR) continue;
                        const bool touchesWater =
                            cells_[idx - 1] == 0 || cells_[idx + 1] == 0 ||
                            cells_[idx - static_cast<size_t>(w)] == 0 ||
                            cells_[idx + static_cast<size_t>(w)] == 0;
                        const float sc = d + (touchesWater ? 0.0f : 18.0f);
                        if (sc < bestHomeScore) {
                            bestHomeScore = sc;
                            homeX = nx;
                            homeZ = nz;
                        }
                    }
                }
                if (homeX >= 0) {
                    float hUx = 0.0f, hUz = 0.0f;
                    const bool hasHomeDir = ComputeRoadStubOutDir(
                        cells_, baseComponentId_, w, h, homeX, homeZ, homeComp, hUx, hUz);
                    const float scanR = rb.radius + 84.0f;
                    const int scanCr =
                        std::max(4, static_cast<int>(std::ceil(scanR * invCellMeters_)));
                    int bestOtherX = -1, bestOtherZ = -1;
                    float bestOtherScore = 1e30f;
                    for (int dz = -scanCr; dz <= scanCr; ++dz) {
                        const int nz = cz + dz;
                        if (nz <= 0 || nz >= h - 1) continue;
                        const size_t rowBase = static_cast<size_t>(nz) * static_cast<size_t>(w);
                        for (int dx = -scanCr; dx <= scanCr; ++dx) {
                            const int nx = cx + dx;
                            if (nx <= 0 || nx >= w - 1) continue;
                            const size_t idx = rowBase + static_cast<size_t>(nx);
                            const uint8_t v = cells_[idx];
                            if (v == 0 || v > 30) continue;
                            const uint16_t oc = baseComponentId_[idx];
                            if (oc == 0u || oc == homeComp || oc >= compSizes.size() ||
                                compSizes[oc] < kMinMajorCompCells) {
                                continue;
                            }
                            const Vec2 wp = CellToWorld(nx, nz);
                            const float distFromRb = Dist2D(wp.x - rb.x, wp.z - rb.z);
                            if (distFromRb > scanR) continue;
                            const float sdx = static_cast<float>(nx - homeX);
                            const float sdz = static_cast<float>(nz - homeZ);
                            const float spanCells = std::hypot(sdx, sdz);
                            const float spanMeters = spanCells * cellMeters_;
                            if (spanCells < 2.0f || spanMeters > 108.0f) continue;
                            const float dirx = sdx / spanCells;
                            const float dirz = sdz / spanCells;
                            float oUx = 0.0f, oUz = 0.0f;
                            if (!ComputeRoadStubOutDir(cells_, baseComponentId_, w, h, nx, nz, oc,
                                                       oUx, oUz)) {
                                continue;
                            }
                            const float alignOther = -(oUx * dirx + oUz * dirz);
                            if (alignOther < 0.42f) continue;
                            float alignHome = 0.5f;
                            if (hasHomeDir) {
                                alignHome = hUx * dirx + hUz * dirz;
                                if (alignHome < 0.25f) continue;
                            }
                            const int water = CountSpanWaterAndCheckClean(
                                cells_, baseComponentId_, w, h, homeX, homeZ, nx, nz, homeComp, oc);
                            if (water < 2) continue;
                            const float sc =
                                spanMeters + (2.0f - alignOther - std::max(0.0f, alignHome)) * 24.0f;
                            if (sc < bestOtherScore) {
                                bestOtherScore = sc;
                                bestOtherX = nx;
                                bestOtherZ = nz;
                            }
                        }
                    }
                    if (bestOtherX >= 0) {
                        const Vec2 wh = CellToWorld(homeX, homeZ);
                        const Vec2 wo = CellToWorld(bestOtherX, bestOtherZ);
                        const float vx = wo.x - wh.x;
                        const float vz = wo.z - wh.z;
                        const float len = std::max(Dist2D(vx, vz), 1e-4f);
                        const float ext = cellMeters_ * 1.20f;
                        const float ax = wh.x - (vx / len) * ext;
                        const float az = wh.z - (vz / len) * ext;
                        const float bx = wo.x + (vx / len) * ext;
                        const float bz = wo.z + (vz / len) * ext;
                        deck = std::move(rb.deckCells);
                        addCapsule(ax, az, bx, bz, deckHalfWidth);
                        std::sort(deck.begin(), deck.end());
                        deck.erase(std::unique(deck.begin(), deck.end()), deck.end());
                        rb.deckCells = std::move(deck);
                        refreshDeckComponents();
                    }
                }
            }
        }
    }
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
    if (!ReadPod(data, size, off, version) || (version != 1 && version != 2)) return false;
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
        rb.questIdUpper = ToUpperAscii(rb.questId);
        rb.questIdLower = ToLowerAscii(rb.questId);
        rb.x = bx;
        rb.z = bz;
        rb.radius = brad;
        off += qlen;
        blockers_.push_back(std::move(rb));
    }
    const size_t maskBits = std::min<size_t>(blockers_.size(), 64);
    allBlockerMask_ = (maskBits >= 64) ? ~0ULL : ((1ULL << maskBits) - 1ULL);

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
    off += rleLen;

    // v2 extension: real snow/water/mud layer RLEs (each pair = runLen u8, value u8).
    if (version >= 2 && off + 12 <= size) {
        uint32_t snowLen = 0, waterLen = 0, mudLen = 0;
        if (ReadPod(data, size, off, snowLen) && ReadPod(data, size, off, waterLen) &&
            ReadPod(data, size, off, mudLen) && off + snowLen + waterLen + mudLen <= size &&
            (snowLen & 1u) == 0 && (waterLen & 1u) == 0 && (mudLen & 1u) == 0) {
            auto decodeLayer = [&](size_t srcOff, uint32_t len, std::vector<uint8_t>& dst,
                                   uint8_t maxV) -> bool {
                dst.assign(totalCells, 0);
                size_t wp = 0;
                for (uint32_t i = 0; i + 1 < len; i += 2) {
                    const uint8_t run = data[srcOff + i];
                    const uint8_t val = data[srcOff + i + 1];
                    const uint8_t clamped = std::min(val, maxV);
                    if (wp + run > totalCells) return false;
                    std::memset(dst.data() + wp, clamped, run);
                    wp += run;
                }
                return wp == totalCells;
            };
            const size_t snowOff = off;
            const size_t waterOff = off + snowLen;
            const size_t mudOff = off + snowLen + waterLen;
            std::vector<uint8_t> sc, wc, mc;
            const bool snowOk = snowLen == 0 || decodeLayer(snowOff, snowLen, sc, 3);
            const bool waterOk = waterLen == 0 || decodeLayer(waterOff, waterLen, wc, 2);
            const bool mudOk = mudLen == 0 || decodeLayer(mudOff, mudLen, mc, 2);
            if (snowOk && waterOk && mudOk) {
                hasTerrainLayers_ = true;
                snowClass_ = std::move(sc);
                waterClass_ = std::move(wc);
                mudClass_ = std::move(mc);
            }
        }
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
    baseCosts_.resize(totalCells);
    searchBaseCosts_.resize(totalCells);
    float minCost = 1e30f;
    for (size_t i = 0; i < totalCells; ++i) {
        const float bc = cellCostLut_[cells_[i]];
        baseCosts_[i] = bc;
        const float sc = (cells_[i] > 30) ? (bc * kOffroadScale) : bc;
        searchBaseCosts_[i] = sc;
        if (sc > 0.0f && sc < minCost) minCost = sc;
    }
    minPassableCost_ = (minCost < 1e20f && minCost >= 0.5f) ? minCost : 1.0f;

    PrecomputeBaseComponents();
    HealPermanentBridgeGaps();
    PrecomputeBlockerDecks();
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

bool RoadNavGrid::IsBlockerCleared(const RoadBlocker& rb, size_t idx,
                                   const std::set<std::string>* finishedQuests,
                                   uint64_t extraClearedMask) const {
    if (idx < 64 && (extraClearedMask & (1ULL << idx)) != 0ULL) return true;
    if (!finishedQuests || finishedQuests->empty()) return false;
    // O(log F) exact / UPPER_SNAKE_CASE / lower_snake_case tree lookups instead of O(F) linear scan.
    if (finishedQuests->count(rb.questId)) return true;
    if (rb.questIdUpper != rb.questId && finishedQuests->count(rb.questIdUpper)) return true;
    if (rb.questIdLower != rb.questId && rb.questIdLower != rb.questIdUpper &&
        finishedQuests->count(rb.questIdLower)) {
        return true;
    }
    return false;
}

uint64_t RoadNavGrid::ComputeClearedMask(const std::set<std::string>* finishedQuests,
                                         uint64_t extraClearedMask) const {
    if (blockers_.empty()) return 0ULL;
    const size_t limit = std::min<size_t>(blockers_.size(), 64);
    uint64_t mask = extraClearedMask & allBlockerMask_;
    if (!finishedQuests || finishedQuests->empty() || mask == allBlockerMask_) {
        return mask;
    }
    for (size_t i = 0; i < limit; ++i) {
        const uint64_t bit = (1ULL << i);
        if ((mask & bit) != 0ULL) continue;
        if (IsBlockerCleared(blockers_[i], i, finishedQuests, 0ULL)) {
            mask |= bit;
        }
    }
    return mask;
}

BlockerMasks RoadNavGrid::MasksFromCleared(uint64_t clearedMask,
                                           bool respectRoadblocks) const noexcept {
    if (allBlockerMask_ == 0ULL) return BlockerMasks{};
    if (!respectRoadblocks) {
        return BlockerMasks{0ULL, allBlockerMask_};
    }
    const uint64_t built = clearedMask & allBlockerMask_;
    return BlockerMasks{allBlockerMask_ & ~built, built};
}

BlockerMasks RoadNavGrid::ComputeBlockerMasks(const std::set<std::string>* finishedQuests,
                                              bool respectRoadblocks,
                                              uint64_t extraClearedMask) const {
    if (allBlockerMask_ == 0ULL) return BlockerMasks{};
    if (!respectRoadblocks) return BlockerMasks{0ULL, allBlockerMask_};
    return MasksFromCleared(ComputeClearedMask(finishedQuests, extraClearedMask), true);
}

uint64_t RoadNavGrid::ComputeBlockerMask(const std::set<std::string>* finishedQuests,
                                         bool respectRoadblocks,
                                         uint64_t extraClearedMask) const {
    return ComputeBlockerMasks(finishedQuests, respectRoadblocks, extraClearedMask).activeMask;
}

uint64_t RoadNavGrid::ComputeBuiltMask(const std::set<std::string>* finishedQuests,
                                       bool respectRoadblocks,
                                       uint64_t extraClearedMask) const {
    return ComputeBlockerMasks(finishedQuests, respectRoadblocks, extraClearedMask).builtMask;
}

uint64_t RoadNavGrid::ComputeRouteBlockerMaskFromCleared(float startX, float startZ, float goalX,
                                                         float goalZ,
                                                         uint64_t clearedMask) const {
    uint64_t candidateMask = allBlockerMask_ & ~clearedMask;
    if (candidateMask == 0ULL) return 0ULL;
    uint64_t mask = 0ULL;
    const size_t limit = std::min<size_t>(blockers_.size(), 64);
    for (size_t i = 0; i < limit; ++i) {
        const uint64_t bit = (1ULL << i);
        if ((candidateMask & bit) == 0ULL) continue;
        const RoadBlocker& rb = blockers_[i];
        const float thresh = rb.radius + 14.0f;
        const float threshSq = thresh * thresh;
        const float dsx = startX - rb.x;
        const float dsz = startZ - rb.z;
        const float dgx = goalX - rb.x;
        const float dgz = goalZ - rb.z;
        if (dsx * dsx + dsz * dsz <= threshSq || dgx * dgx + dgz * dgz <= threshSq) {
            continue;  // Delivering to or standing at this unbuilt bridge/roadblock itself
        }
        mask |= bit;
    }
    return mask;
}

std::shared_ptr<const RoadNavGrid::TerrainCostLayer> RoadNavGrid::GetOrBuildCostLayer(
    uint64_t activeMask, uint64_t builtMask) const {
    builtMask &= ~activeMask;  // An active unbuilt blocker cannot simultaneously be paved as built
    if (activeMask == 0ULL && builtMask == 0ULL) return nullptr;

    const LayerKey key{activeMask, builtMask};
    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (const auto it = layerMemo_.find(key); it != layerMemo_.end()) {
            layerHits_.fetch_add(1, std::memory_order_relaxed);
            layerLru_.splice(layerLru_.begin(), layerLru_, it->second.lruIt);
            return it->second.layer;
        }
    }

    layerMisses_.fetch_add(1, std::memory_order_relaxed);

    const size_t total = searchBaseCosts_.size();
    auto layer = std::make_shared<TerrainCostLayer>();
    layer->key = key;
    layer->blockerIds.assign(total, 0);
    layer->builtBridgeIds.assign(total, 0);
    layer->hardCosts = searchBaseCosts_;
    layer->softCosts = searchBaseCosts_;
    std::vector<uint8_t> offroadPadded(total, 0);

    const size_t limit = std::min<size_t>(blockers_.size(), 64);

    // Step 1: Pave built/completed bridge & roadblock decks so pre-build water gaps and rubble
    // walls become smooth drivable road cells.
    for (size_t i = 0; i < limit; ++i) {
        if ((builtMask & (1ULL << i)) == 0ULL) continue;
        const RoadBlocker& rb = blockers_[i];
        const uint8_t tag = static_cast<uint8_t>(std::min<size_t>(254, i + 1));
        for (int32_t cellIdxSigned : rb.deckCells) {
            const size_t cellIdx = static_cast<size_t>(cellIdxSigned);
            if (cellIdx >= total) continue;
            if (layer->builtBridgeIds[cellIdx] == 0) {
                layer->builtBridgeIds[cellIdx] = tag;
            }
            const float cur = layer->hardCosts[cellIdx];
            const float paved = (cur > 0.0f && cur < kBuiltBridgeDeckCost) ? cur : kBuiltBridgeDeckCost;
            layer->hardCosts[cellIdx] = paved;
            layer->softCosts[cellIdx] = paved;
        }
    }

    // Step 2: Apply unfinished blockers (hard-block core, offroad pad around perimeter).
    for (size_t i = 0; i < limit; ++i) {
        if ((activeMask & (1ULL << i)) == 0ULL) continue;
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
                    layer->builtBridgeIds[cellIdx] = 0;
                    layer->hardCosts[cellIdx] = 0.0f;
                    if (layer->softCosts[cellIdx] > 0.0f) {
                        layer->softCosts[cellIdx] += kBlockerCoreSoftPenalty;
                    }
                } else if (cells_[cellIdx] > 30 && layer->builtBridgeIds[cellIdx] == 0 &&
                           offroadPadded[cellIdx] == 0) {
                    offroadPadded[cellIdx] = 1;
                    if (layer->hardCosts[cellIdx] > 0.0f) {
                        layer->hardCosts[cellIdx] += kBlockerOffroadPadPenalty;
                    }
                    if (layer->softCosts[cellIdx] > 0.0f) {
                        layer->softCosts[cellIdx] += kBlockerOffroadPadPenalty;
                    }
                }
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(memoMutex_);
        if (const auto it = layerMemo_.find(key); it != layerMemo_.end()) {
            layerLru_.splice(layerLru_.begin(), layerLru_, it->second.lruIt);
            return it->second.layer;
        }
        if (layerMemo_.size() >= kMaxMemoCostLayers && !layerLru_.empty()) {
            const LayerKey evictKey = layerLru_.back();
            layerLru_.pop_back();
            layerMemo_.erase(evictKey);
        }
        layerLru_.push_front(key);
        layerMemo_.emplace(key, CostLayerEntry{layer, layerLru_.begin()});
    }
    return layer;
}

float RoadNavGrid::SampleCostAt(float wx, float wz) const {
    if (!loaded_) return 0.0f;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    return baseCosts_[static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix)];
}

uint8_t RoadNavGrid::SampleSnowClassAt(float wx, float wz) const {
    if (!loaded_ || !hasTerrainLayers_ || snowClass_.empty()) return 0;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    return snowClass_[static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix)];
}

uint8_t RoadNavGrid::SampleWaterClassAt(float wx, float wz) const {
    if (!loaded_ || !hasTerrainLayers_ || waterClass_.empty()) return 0;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    return waterClass_[static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix)];
}

float RoadNavGrid::SampleWaterDepthAt(float wx, float wz) const {
    switch (SampleWaterClassAt(wx, wz)) {
        case 2: return 2.5f;
        case 1: return 1.0f;
        default: return 0.0f;
    }
}

uint8_t RoadNavGrid::SampleMudClassAt(float wx, float wz) const {
    if (!loaded_ || !hasTerrainLayers_ || mudClass_.empty()) return 0;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    return mudClass_[static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix)];
}

float RoadNavGrid::SampleEffectiveCostAt(float wx, float wz, uint64_t blockerMask,
                                         uint64_t builtMask) const {
    if (!loaded_) return 0.0f;
    int ix = 0, iz = 0;
    WorldToCell(wx, wz, ix, iz);
    const size_t idx = static_cast<size_t>(iz) * gridW_ + static_cast<size_t>(ix);
    if (blockerMask == 0ULL && builtMask == 0ULL) return baseCosts_[idx];
    const auto layer = GetOrBuildCostLayer(blockerMask, builtMask);
    return layer ? layer->softCosts[idx] : baseCosts_[idx];
}

bool RoadNavGrid::SnapToPassable(int& ix, int& iz, const TerrainCostLayer* layer) const {
    const uint8_t* blockerIds = layer ? layer->blockerIds.data() : nullptr;
    const uint8_t* builtIds = layer ? layer->builtBridgeIds.data() : nullptr;
    auto isRoadCell = [&](int x, int z) -> bool {
        if (x < 0 || x >= gridW_ || z < 0 || z >= gridH_) return false;
        const size_t idx = static_cast<size_t>(z) * gridW_ + static_cast<size_t>(x);
        if (blockerIds && blockerIds[idx] != 0) return false;
        if (builtIds && builtIds[idx] != 0) return true;
        if (cells_[idx] == 0 || cells_[idx] > 30) return false;
        return true;
    };
    auto isAnyPassable = [&](int x, int z) -> bool {
        if (x < 0 || x >= gridW_ || z < 0 || z >= gridH_) return false;
        const size_t idx = static_cast<size_t>(z) * gridW_ + static_cast<size_t>(x);
        if (blockerIds && blockerIds[idx] != 0) return false;
        if (builtIds && builtIds[idx] != 0) return true;
        if (cells_[idx] == 0) return false;
        return true;
    };
    if (isRoadCell(ix, iz)) return true;

    const uint32_t rawCell =
        static_cast<uint32_t>(iz) * static_cast<uint32_t>(gridW_) + static_cast<uint32_t>(ix);
    const SnapKey memoKey{layer ? layer->key.activeMask : 0ULL,
                          layer ? layer->key.builtMask : 0ULL, rawCell};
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
    auto scanRings = [&](int minR, int maxR, auto&& pred) {
        for (int r = minR; r <= maxR; ++r) {
            int bestX = -1, bestZ = -1;
            float bestCost = 1e30f;
            for (int dz = -r; dz <= r; ++dz) {
                for (int dx = -r; dx <= r; ++dx) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    const int nx = ix + dx;
                    const int nz = iz + dz;
                    if (!pred(nx, nz)) continue;
                    const size_t nIdx = static_cast<size_t>(nz) * gridW_ + static_cast<size_t>(nx);
                    const float cellVal =
                        (builtIds && builtIds[nIdx] != 0) ? 12.0f : static_cast<float>(cells_[nIdx]);
                    const float c =
                        cellVal + std::hypot(static_cast<float>(dx), static_cast<float>(dz));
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
                return;
            }
        }
    };
    // Pass 1: snap to nearest road/trail or built bridge deck within 12 cells (48m)
    scanRings(1, 12, isRoadCell);
    // Pass 2: off-road fallback when endpoint lies beyond 48m from any road
    if (resolved < 0) {
        scanRings(0, 18, isAnyPassable);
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
                                     bool respectRoadblocks, uint64_t extraClearedMask) const {
    const uint64_t clearedMask =
        respectRoadblocks ? ComputeClearedMask(finishedQuests, extraClearedMask) : allBlockerMask_;
    return FindPathWithClearedMask(startX, startZ, goalX, goalZ, clearedMask, respectRoadblocks);
}

RoadPathResult RoadNavGrid::FindPathWithClearedMask(float startX, float startZ, float goalX,
                                                    float goalZ, uint64_t clearedMask,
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
        respectRoadblocks
            ? ComputeRouteBlockerMaskFromCleared(startX, startZ, goalX, goalZ, clearedMask)
            : 0ULL;
    const uint64_t builtMask = MasksFromCleared(clearedMask, respectRoadblocks).builtMask;
    const std::shared_ptr<const TerrainCostLayer> costLayer =
        (routeBlockerMask != 0ULL || builtMask != 0ULL)
            ? GetOrBuildCostLayer(routeBlockerMask, builtMask)
            : nullptr;

    thread_local AStarScratch s_scratch;

    // Exact Bidirectional A* with Goldberg-Harrelson consistent average potential
    // (p_f = 0.5*(h_goal - h_start), p_r = -p_f; exact termination when openF[0].f + openR[0].f >= bestMu),
    // 12-byte cache-packed 4-ary heap, closed stamps, and zero-idiv cardinal-gated diagonal expansion.
    auto runAStar = [&](const float* costGrid, const TerrainCostLayer* snapLayer,
                        std::vector<int32_t>& outCells, float& outWeighted,
                        uint8_t* hitBlockerId, const TerrainCostLayer* detectHitLayer,
                        float minCellCost, uint64_t activeBuiltMask, float costCutoff = 1e30f,
                        bool* softFallbackPossibleOut = nullptr) -> bool {
        outCells.clear();
        outWeighted = 0.0f;
        if (softFallbackPossibleOut) *softFallbackPossibleOut = true;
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
        if (!CanReachByComponents(startIdx, goalIdx, activeBuiltMask)) {
            if (softFallbackPossibleOut) *softFallbackPossibleOut = false;
            return false;
        }
        uint32_t openStamp = 0u, closedStamp = 0u;
        s_scratch.Prepare(total, openStamp, closedStamp);
        uint32_t* __restrict seenF = s_scratch.seenF.data();
        float* __restrict gF = s_scratch.gF.data();
        int32_t* __restrict parentF = s_scratch.parentF.data();
        auto& openF = s_scratch.openF;

        uint32_t* __restrict seenR = s_scratch.seenR.data();
        float* __restrict gR = s_scratch.gR.data();
        int32_t* __restrict parentR = s_scratch.parentR.data();
        auto& openR = s_scratch.openR;

        const float cardH = cellMeters_ * minCellCost;
        const float diagH = kDiagDelta * cellMeters_ * minCellCost;
        const float halfCard = 0.5f * cellMeters_;
        const float halfDiag = 0.5f * 1.41421356f * cellMeters_;

        auto octile = [&](int x0, int z0, int x1, int z1) noexcept -> float {
            const int dx = std::abs(x1 - x0);
            const int dz = std::abs(z1 - z0);
            const int hi = dx > dz ? dx : dz;
            const int lo = dx > dz ? dz : dx;
            return static_cast<float>(hi) * cardH + static_cast<float>(lo) * diagH;
        };

        const float hStartGoal = octile(sx, sz, gx, gz);
        if (hStartGoal >= costCutoff) return false;

        seenF[static_cast<size_t>(startIdx)] = openStamp;
        gF[static_cast<size_t>(startIdx)] = 0.0f;
        parentF[static_cast<size_t>(startIdx)] = -1;
        Heap4Push(openF, AStarNode{0.5f * hStartGoal, startIdx,
                                   static_cast<uint16_t>(sx), static_cast<uint16_t>(sz)});

        seenR[static_cast<size_t>(goalIdx)] = openStamp;
        gR[static_cast<size_t>(goalIdx)] = 0.0f;
        parentR[static_cast<size_t>(goalIdx)] = -1;
        Heap4Push(openR, AStarNode{0.5f * hStartGoal, goalIdx,
                                   static_cast<uint16_t>(gx), static_cast<uint16_t>(gz)});

        float bestMu = costCutoff;
        int32_t meetIdx = -1;
        const uint8_t* __restrict hardBlockerIds =
            (softFallbackPossibleOut && snapLayer) ? snapLayer->blockerIds.data() : nullptr;
        const uint8_t* __restrict baseCells = cells_.data();
        bool touchedBlockerF = false;
        bool touchedBlockerR = false;

        auto discardStale = [&](std::vector<AStarNode>& heap, const uint32_t* seenArr) {
            while (!heap.empty() && seenArr[static_cast<size_t>(heap[0].idx)] == closedStamp) {
                Heap4Pop(heap);
            }
        };

        auto expandFrontier = [&](std::vector<AStarNode>& openSelf, uint32_t* __restrict seenSelf,
                                  float* __restrict gSelf, int32_t* __restrict parentSelf,
                                  const uint32_t* __restrict seenOther,
                                  const float* __restrict gOther, int tx, int tz, int ox, int oz,
                                  bool& touchedBlockerSelf) {
            const AStarNode top = Heap4Pop(openSelf);
            const size_t curU = static_cast<size_t>(top.idx);
            if (seenSelf[curU] == closedStamp) return;
            seenSelf[curU] = closedStamp;

            const float gCur = gSelf[curU];
            const int cx = static_cast<int>(top.x);
            const int cz = static_cast<int>(top.z);
            const float cCur = costGrid[curU];

            auto relax = [&](size_t nIdx, int nx, int nz, float cNext, float halfScale) {
                if (seenSelf[nIdx] == closedStamp) return;
                const float candG = gCur + (cCur + cNext) * halfScale;
                const uint32_t st = seenSelf[nIdx];
                if (st == openStamp && candG >= gSelf[nIdx]) return;

                // Admissible direct-bound pruning: reject any cell whose lower bound >= bestMu.
                const float hToTarget = octile(nx, nz, tx, tz);
                if (candG + hToTarget >= bestMu) return;

                seenSelf[nIdx] = openStamp;
                gSelf[nIdx] = candG;
                parentSelf[nIdx] = top.idx;

                const uint32_t otherSt = seenOther[nIdx];
                if (otherSt == openStamp || otherSt == closedStamp) {
                    const float totalVia = candG + gOther[nIdx];
                    if (totalVia < bestMu) {
                        bestMu = totalVia;
                        meetIdx = static_cast<int32_t>(nIdx);
                    }
                }

                const float hFromOrigin = octile(nx, nz, ox, oz);
                const float candKey = candG + 0.5f * (hToTarget - hFromOrigin);
                Heap4Push(openSelf,
                          AStarNode{candKey, static_cast<int32_t>(nIdx),
                                    static_cast<uint16_t>(nx), static_cast<uint16_t>(nz)});
            };

            const float cW = (cx > 0) ? costGrid[curU - 1] : 0.0f;
            const float cE = (cx + 1 < w) ? costGrid[curU + 1] : 0.0f;
            const float cN = (cz > 0) ? costGrid[curU - static_cast<size_t>(w)] : 0.0f;
            const float cS = (cz + 1 < h) ? costGrid[curU + static_cast<size_t>(w)] : 0.0f;

            const bool okW = cW > 0.0f;
            const bool okE = cE > 0.0f;
            const bool okN = cN > 0.0f;
            const bool okS = cS > 0.0f;

            if (okW) relax(curU - 1, cx - 1, cz, cW, halfCard);
            else if (hardBlockerIds && !touchedBlockerSelf && cx > 0 &&
                     hardBlockerIds[curU - 1] != 0 && baseCells[curU - 1] > 0) {
                touchedBlockerSelf = true;
            }
            if (okE) relax(curU + 1, cx + 1, cz, cE, halfCard);
            else if (hardBlockerIds && !touchedBlockerSelf && cx + 1 < w &&
                     hardBlockerIds[curU + 1] != 0 && baseCells[curU + 1] > 0) {
                touchedBlockerSelf = true;
            }
            if (okN) relax(curU - static_cast<size_t>(w), cx, cz - 1, cN, halfCard);
            else if (hardBlockerIds && !touchedBlockerSelf && cz > 0 &&
                     hardBlockerIds[curU - static_cast<size_t>(w)] != 0 &&
                     baseCells[curU - static_cast<size_t>(w)] > 0) {
                touchedBlockerSelf = true;
            }
            if (okS) relax(curU + static_cast<size_t>(w), cx, cz + 1, cS, halfCard);
            else if (hardBlockerIds && !touchedBlockerSelf && cz + 1 < h &&
                     hardBlockerIds[curU + static_cast<size_t>(w)] != 0 &&
                     baseCells[curU + static_cast<size_t>(w)] > 0) {
                touchedBlockerSelf = true;
            }

            if (okN) {
                const size_t nRow = curU - static_cast<size_t>(w);
                if (okW) {
                    const float c = costGrid[nRow - 1];
                    if (c > 0.0f) relax(nRow - 1, cx - 1, cz - 1, c, halfDiag);
                }
                if (okE) {
                    const float c = costGrid[nRow + 1];
                    if (c > 0.0f) relax(nRow + 1, cx + 1, cz - 1, c, halfDiag);
                }
            }
            if (okS) {
                const size_t sRow = curU + static_cast<size_t>(w);
                if (okW) {
                    const float c = costGrid[sRow - 1];
                    if (c > 0.0f) relax(sRow - 1, cx - 1, cz + 1, c, halfDiag);
                }
                if (okE) {
                    const float c = costGrid[sRow + 1];
                    if (c > 0.0f) relax(sRow + 1, cx + 1, cz + 1, c, halfDiag);
                }
            }
        };

        while (!openF.empty() && !openR.empty()) {
            discardStale(openF, seenF);
            discardStale(openR, seenR);
            if (openF.empty() || openR.empty()) break;

            // Exact Goldberg-Harrelson stopping criterion: since p_f(u) + p_r(u) == 0 and both
            // potentials are consistent, no unexamined path can have cost < openF[0].f + openR[0].f.
            if (openF[0].f + openR[0].f >= bestMu) break;

            // Expand the smaller frontier to balance around lakes, rivers, and bridge bottlenecks
            // and fail fast when either endpoint sits on a disconnected island.
            if (openF.size() <= openR.size()) {
                expandFrontier(openF, seenF, gF, parentF, seenR, gR, gx, gz, sx, sz,
                               touchedBlockerF);
            } else {
                expandFrontier(openR, seenR, gR, parentR, seenF, gF, sx, sz, gx, gz,
                               touchedBlockerR);
            }
        }

        if (meetIdx < 0) {
            // If an entire connected component exhausted without ever touching a soft-passable
            // roadblock cell, softCosts has the exact same impassable water/cliff boundary.
            if (softFallbackPossibleOut &&
                ((openF.empty() && !touchedBlockerF) || (openR.empty() && !touchedBlockerR))) {
                *softFallbackPossibleOut = false;
            }
            return false;
        }
        outWeighted = bestMu;

        int32_t cur = meetIdx;
        while (cur >= 0) {
            outCells.push_back(cur);
            if (cur == startIdx) break;
            cur = parentF[static_cast<size_t>(cur)];
        }
        std::reverse(outCells.begin(), outCells.end());
        cur = parentR[static_cast<size_t>(meetIdx)];
        while (cur >= 0) {
            outCells.push_back(cur);
            if (cur == goalIdx) break;
            cur = parentR[static_cast<size_t>(cur)];
        }

        if (hitBlockerId && detectHitLayer) {
            const uint8_t* detectIds = detectHitLayer->blockerIds.data();
            for (int32_t cell : outCells) {
                if (detectIds[static_cast<size_t>(cell)] != 0) {
                    *hitBlockerId = detectIds[static_cast<size_t>(cell)];
                    break;
                }
            }
        }
        return !outCells.empty();
    };

    const float pass1MinCost =
        (builtMask != 0ULL) ? std::min(minPassableCost_, kBuiltBridgeDeckCost) : minPassableCost_;

    std::vector<int32_t> pathCells;
    float weightedCost = 0.0f;
    bool usedSoftFallback = false;
    bool softFallbackPossible = true;
    const float* pass1Grid = costLayer ? costLayer->hardCosts.data() : searchBaseCosts_.data();
    if (!runAStar(pass1Grid, costLayer.get(), pathCells, weightedCost, nullptr, nullptr,
                  pass1MinCost, builtMask, 1e30f, &softFallbackPossible)) {
        if (!costLayer || !softFallbackPossible ||
            !runAStar(costLayer->softCosts.data(), nullptr, pathCells, weightedCost, nullptr,
                      nullptr, pass1MinCost, builtMask)) {
            return res;
        }
        usedSoftFallback = true;
    }

    // Triangle-inequality blocker ellipse culling + admissible branch-and-bound cutoff:
    // Compare against a fully-built road layer (all blockers paved) so even water-gap bridges
    // accurately report detours when unbuilt.
    if (!usedSoftFallback && costLayer != nullptr && !costLayer->activeBlockers.empty() &&
        weightedCost > 35.0f) {
        const float unblockedMinCost =
            (allBlockerMask_ != 0ULL) ? std::min(minPassableCost_, kBuiltBridgeDeckCost)
                                      : minPassableCost_;
        bool blockerInEllipse = false;
        for (int32_t bi : costLayer->activeBlockers) {
            const RoadBlocker& rb = blockers_[static_cast<size_t>(bi)];
            const float rawVia = Dist2D(startX - rb.x, startZ - rb.z) +
                                 Dist2D(goalX - rb.x, goalZ - rb.z) -
                                 (rb.radius * 2.0f + 120.0f);
            const float minViaBlocker = std::max(0.0f, rawVia) * unblockedMinCost;
            if (minViaBlocker + 35.0f < weightedCost) {
                blockerInEllipse = true;
                break;
            }
        }
        if (!blockerInEllipse) {
            secondPassCulled_.fetch_add(1, std::memory_order_relaxed);
        } else {
            const auto unblockedLayer = GetOrBuildCostLayer(0ULL, allBlockerMask_);
            const float* unblockedGrid =
                unblockedLayer ? unblockedLayer->hardCosts.data() : searchBaseCosts_.data();
            std::vector<int32_t> unblockedCells;
            float unblockedWeighted = 0.0f;
            uint8_t hitTag = 0;
            const float unblockedCutoff = weightedCost - 35.0f;
            if (runAStar(unblockedGrid, unblockedLayer.get(), unblockedCells, unblockedWeighted,
                         &hitTag, costLayer.get(), unblockedMinCost, allBlockerMask_,
                         unblockedCutoff) &&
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
    const uint8_t* builtBridgeIds = costLayer ? costLayer->builtBridgeIds.data() : nullptr;
    uint64_t crossedBuiltSeen = 0ULL;

    for (size_t i = 0; i < pathCells.size(); ++i) {
        const int idx = pathCells[i];
        const size_t uIdx = static_cast<size_t>(idx);
        const int ix = idx % gridW_;
        const int iz = idx / gridW_;
        const Vec2 wp = CellToWorld(ix, iz);
        const bool isBuiltDeck = (builtBridgeIds != nullptr && builtBridgeIds[uIdx] != 0);
        if (isBuiltDeck) {
            const size_t bIdx = static_cast<size_t>(builtBridgeIds[uIdx] - 1);
            if (bIdx < blockers_.size() && bIdx < 64 &&
                (crossedBuiltSeen & (1ULL << bIdx)) == 0ULL) {
                crossedBuiltSeen |= (1ULL << bIdx);
                const std::string& qid = blockers_[bIdx].questId;
                if (std::find(res.crossedBuiltBlockerQuestIds.begin(),
                              res.crossedBuiltBlockerQuestIds.end(),
                              qid) == res.crossedBuiltBlockerQuestIds.end()) {
                    res.crossedBuiltBlockerQuestIds.push_back(qid);
                }
            }
        }
        const bool isRoad = isBuiltDeck || (cells_[uIdx] <= 30 && cells_[uIdx] > 0);
        if (isRoad) ++roadCellHits;
        if (i > 0) {
            const Vec2& prev = rawPts.back();
            const float seg = Dist2D(wp.x - prev.x, wp.z - prev.z);
            if (!isRoad) offroadLen += seg;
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

const RoadPathResult& RoadRouteCache::GetOrComputeWithClearedMask(
    const RoadNavGrid& grid, float startX, float startZ, float goalX, float goalZ,
    uint64_t clearedMask, bool respectRoadblocks, bool staticEndpoints) {
    // Grid identity guard: a different RoadNavGrid object (map reload, sibling level, or a
    // synthetic grid in a test harness) or a reloaded grid with a new cell/stamp invalidates
    // the whole cache so coordinates from one map can never alias another map's paths.
    const uint64_t gridSignature = grid.CacheSignature();
    if (gridPtr_ != &grid || gridSignature != gridStamp_) {
        Clear();
        gridPtr_ = &grid;
        gridStamp_ = gridSignature;
        gridId_ = nextGridId_++;
    }
    Key k;
    const float startScale = staticEndpoints ? 0.25f : 0.125f;  // 4m static vs 8m moving truck
    k.sx = static_cast<int32_t>(std::lround(startX * startScale));
    k.sz = static_cast<int32_t>(std::lround(startZ * startScale));
    k.gx = static_cast<int32_t>(std::lround(goalX * 0.25f));
    k.gz = static_cast<int32_t>(std::lround(goalZ * 0.25f));
    const BlockerMasks masks = grid.MasksFromCleared(clearedMask, respectRoadblocks);
    k.blockerMask = masks.activeMask;
    k.builtMask = masks.builtMask;
    k.flags = static_cast<uint8_t>((respectRoadblocks ? 1u : 0u) | (staticEndpoints ? 2u : 0u));
    k.gridId = gridId_;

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
    RoadPathResult computed = grid.FindPathWithClearedMask(startX, startZ, goalX, goalZ,
                                                           clearedMask, respectRoadblocks);
    return InsertLru(k, std::move(computed));
}

const RoadPathResult& RoadRouteCache::GetOrCompute(const RoadNavGrid& grid, float startX,
                                                   float startZ, float goalX, float goalZ,
                                                   const std::set<std::string>* finishedQuests,
                                                   bool respectRoadblocks, bool staticEndpoints,
                                                   uint64_t extraClearedMask) {
    const uint64_t clearedMask =
        respectRoadblocks ? grid.ComputeClearedMask(finishedQuests, extraClearedMask) : ~0ULL;
    return GetOrComputeWithClearedMask(grid, startX, startZ, goalX, goalZ, clearedMask,
                                       respectRoadblocks, staticEndpoints);
}

PolylineProximity EvalPolylineProximity(const std::vector<Vec2>& polyline, float px, float pz,
                                        float corridorMeters) {
    PolylineProximity out;
    const size_t n = polyline.size();
    if (n < 2) return out;

    float accum = 0.0f;
    float bestDistSq = 1e30f;
    float bestCoveredLen = 0.0f;
    float bestX = 0.0f;
    float bestZ = 0.0f;
    bool found = false;

    for (size_t i = 1; i < n; ++i) {
        const Vec2& a = polyline[i - 1];
        const Vec2& b = polyline[i];
        const float dx = b.x - a.x;
        const float dz = b.z - a.z;
        const float lenSq = dx * dx + dz * dz;
        if (lenSq < 1e-6f) continue;

        const float segLen = std::sqrt(lenSq);
        const float t = std::clamp(((px - a.x) * dx + (pz - a.z) * dz) / lenSq, 0.0f, 1.0f);
        const float qx = a.x + t * dx;
        const float qz = a.z + t * dz;
        const float ex = px - qx;
        const float ez = pz - qz;
        const float dSq = ex * ex + ez * ez;
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            bestCoveredLen = accum + t * segLen;
            bestX = qx;
            bestZ = qz;
            found = true;
        }
        accum += segLen;
    }

    if (!found || accum < 1.0f) return out;
    out.minDistanceMeters = std::sqrt(bestDistSq);
    out.progressFraction = bestCoveredLen / accum;
    out.nearestX = bestX;
    out.nearestZ = bestZ;
    out.remainingMeters = std::max(0.0f, accum - bestCoveredLen);
    out.withinCorridor = (bestDistSq <= corridorMeters * corridorMeters);
    return out;
}

RouteSurfaceProfile ComputeRouteSurfaceProfile(const std::vector<Vec2>& polyline, float playerX,
                                               float playerZ, bool hasPlayerPos,
                                               const RoadNavGrid& grid,
                                               uint64_t activeBlockerMask,
                                               uint64_t builtBlockerMask) {
    RouteSurfaceProfile prof;
    const size_t n = polyline.size();
    if (n < 2 || !grid.loaded()) return prof;

    // Locate where along the polyline the player currently is so we only profile the
    // REMAINING route ahead of the truck.
    size_t startSeg = 1;
    float startT = 0.0f;
    if (hasPlayerPos) {
        float bestDistSq = 1e30f;
        for (size_t i = 1; i < n; ++i) {
            const Vec2& a = polyline[i - 1];
            const Vec2& b = polyline[i];
            const float dx = b.x - a.x;
            const float dz = b.z - a.z;
            const float lenSq = dx * dx + dz * dz;
            if (lenSq < 1e-6f) continue;
            const float t =
                std::clamp(((playerX - a.x) * dx + (playerZ - a.z) * dz) / lenSq, 0.0f, 1.0f);
            const float qx = a.x + t * dx;
            const float qz = a.z + t * dz;
            const float dSq = (playerX - qx) * (playerX - qx) + (playerZ - qz) * (playerZ - qz);
            if (dSq < bestDistSq) {
                bestDistSq = dSq;
                startSeg = i;
                startT = t;
            }
        }
    }

    constexpr float kStepMeters = 14.0f;
    for (size_t i = startSeg; i < n; ++i) {
        const Vec2& a = polyline[i - 1];
        const Vec2& b = polyline[i];
        const float segT0 = (i == startSeg) ? startT : 0.0f;
        const float ax = a.x + (b.x - a.x) * segT0;
        const float az = a.z + (b.z - a.z) * segT0;
        const float dx = b.x - ax;
        const float dz = b.z - az;
        const float segLen = std::hypot(dx, dz);
        if (segLen < 0.25f) continue;

        const int steps = std::max(1, static_cast<int>(std::ceil(segLen / kStepMeters)));
        const float subLen = segLen / static_cast<float>(steps);
        for (int s = 0; s < steps; ++s) {
            const float midFrac = (static_cast<float>(s) + 0.5f) / static_cast<float>(steps);
            const float mx = ax + dx * midFrac;
            const float mz = az + dz * midFrac;
            const float cost =
                grid.SampleEffectiveCostAt(mx, mz, activeBlockerMask, builtBlockerMask);
            const RoadSurfaceKind kind = ClassifyRoadSurfaceCost(cost);
            if (kind == RoadSurfaceKind::Tarmac) {
                prof.tarmacMeters += subLen;
            } else if (kind == RoadSurfaceKind::Dirt) {
                prof.dirtMeters += subLen;
            } else {
                if (!prof.hasNearestMud) {
                    prof.nearestMudAheadMeters = prof.totalMeters;
                    prof.nearestMudX = mx;
                    prof.nearestMudZ = mz;
                    prof.hasNearestMud = true;
                }
                prof.mudMeters += subLen;
            }
            prof.totalMeters += subLen;
        }
    }
    return prof;
}

void TrimPolylineFromPlayerInto(const std::vector<Vec2>& polyline, float playerX, float playerZ,
                                std::vector<Vec2>& out, float maxSnapMeters) {
    out.clear();
    const size_t n = polyline.size();
    if (n < 2) {
        out.assign(polyline.begin(), polyline.end());
        return;
    }

    size_t bestSeg = 1;
    float bestDistSq = 1e30f;
    float bestQx = polyline[0].x;
    float bestQz = polyline[0].z;

    for (size_t i = 1; i < n; ++i) {
        const Vec2& a = polyline[i - 1];
        const Vec2& b = polyline[i];
        const float dx = b.x - a.x;
        const float dz = b.z - a.z;
        const float lenSq = dx * dx + dz * dz;
        if (lenSq < 1e-6f) continue;
        const float t =
            std::clamp(((playerX - a.x) * dx + (playerZ - a.z) * dz) / lenSq, 0.0f, 1.0f);
        const float qx = a.x + t * dx;
        const float qz = a.z + t * dz;
        const float dSq = (playerX - qx) * (playerX - qx) + (playerZ - qz) * (playerZ - qz);
        if (dSq < bestDistSq) {
            bestDistSq = dSq;
            bestSeg = i;
            bestQx = qx;
            bestQz = qz;
        }
    }

    // If off-route beyond maxSnapMeters, preserve the full polyline intact so the road corridor
    // remains visible while the off-route dashed line guides the driver back.
    if (bestDistSq > maxSnapMeters * maxSnapMeters) {
        out.assign(polyline.begin(), polyline.end());
        return;
    }

    if (out.capacity() < n - bestSeg + 2) {
        out.reserve(n - bestSeg + 2);
    }
    out.push_back(Vec2{bestQx, bestQz});
    for (size_t i = bestSeg; i < n; ++i) {
        const Vec2& p = polyline[i];
        if (std::hypot(p.x - out.back().x, p.z - out.back().z) >= 0.5f) {
            out.push_back(p);
        }
    }
    // Guarantee at least 2 points if we're right on the very last vertex
    if (out.size() < 2) {
        out.clear();
        out.push_back(Vec2{bestQx, bestQz});
        out.push_back(polyline.back());
    }
}

std::vector<Vec2> TrimPolylineFromPlayer(const std::vector<Vec2>& polyline, float playerX,
                                         float playerZ, float maxSnapMeters) {
    std::vector<Vec2> out;
    TrimPolylineFromPlayerInto(polyline, playerX, playerZ, out, maxSnapMeters);
    return out;
}




// SPDX-License-Identifier: MIT
// Pure C++20 road & terrain navigation graph + multi-tier memoized A* pathfinder.
// Designed for zero-hitch runtime routing along actual SnowRunner roads, trails,
// and bridges while avoiding lakes, cliffs, and unfinished roadblocks.
#pragma once

#include "types.h"

#include <atomic>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

struct Vec2 {
    float x = 0.0f;
    float z = 0.0f;
};

struct RoadBlocker {
    std::string questId;
    float x = 0.0f;
    float z = 0.0f;
    float radius = 24.0f;
};

struct RoadPathResult {
    bool valid = false;
    bool usedRoadNetwork = false;
    bool detouredAroundBlocker = false;
    std::string avoidedBlockerQuestId;
    float straightMeters = 0.0f;
    float roadMeters = 0.0f;
    float offroadMeters = 0.0f;
    float weightedCost = 0.0f;
    std::vector<Vec2> points;  // Smoothed world-space (x, z) polyline from start -> goal
};

struct PolylineProximity {
    bool withinCorridor = false;
    float minDistanceMeters = 1e30f;
    float progressFraction = 0.0f;  // 0.0 = start of route, 1.0 = end of route
    float nearestX = 0.0f;
    float nearestZ = 0.0f;
    float remainingMeters = 0.0f;
};

struct TerrainMemoStats {
    uint64_t layerHits = 0;
    uint64_t layerMisses = 0;
    uint64_t snapHits = 0;
    uint64_t snapMisses = 0;
    uint64_t secondPassCulled = 0;
};

class RoadNavGrid {
public:
    bool LoadFromMemory(const uint8_t* data, size_t size);
    bool LoadFromFile(const std::string& path);
    void Clear();

    bool loaded() const { return loaded_; }
    uint16_t gridW() const { return gridW_; }
    uint16_t gridH() const { return gridH_; }
    float cellMeters() const { return cellMeters_; }
    float mapX() const { return mapX_; }
    float mapZ() const { return mapZ_; }
    const std::vector<RoadBlocker>& blockers() const { return blockers_; }

    // Exact bitmask of active (unfinished) blockers in `blockers_` for cache invalidation.
    // Returns 0 when `respectRoadblocks` is false or all blockers are completed.
    uint64_t ComputeBlockerMask(const std::set<std::string>* finishedQuests,
                                bool respectRoadblocks = true) const;

    // Base cost multiplier at world (x, z): 0.0f = impassable, 1.0f = paved road,
    // ~1.4f = dirt road, >=10.0f = offroad. Backed by precomputed float terrain table.
    float SampleCostAt(float wx, float wz) const;

    // Blocker-aware memoized terrain cost lookup (includes +45.0f obstruction penalty for
    // unfinished bridges/roadblocks active in `blockerMask`).
    float SampleEffectiveCostAt(float wx, float wz, uint64_t blockerMask) const;

    bool IsRoadAt(float wx, float wz) const {
        const float c = SampleCostAt(wx, wz);
        return c > 0.0f && c <= 2.6f;
    }

    // Compute road-following path from (startX, startZ) to (goalX, goalZ).
    // Uses memoized blocker-cost layers, snap-to-passable cache, generation-stamped
    // zero-allocation A* scratchpad, and triangle-inequality blocker ellipse culling.
    RoadPathResult FindPath(float startX, float startZ, float goalX, float goalZ,
                            const std::set<std::string>* finishedQuests = nullptr,
                            bool respectRoadblocks = true) const;

    TerrainMemoStats GetMemoStats() const;
    void ClearMemoCaches() const;

private:
    // Memoized terrain cost layer for a specific active blocker bitmask.
    // Eliminates per-query blocker rasterization and removes blocker branches from A* inner loop.
    struct TerrainCostLayer {
        uint64_t blockerMask = 0;
        std::vector<uint8_t> blockerIds;      // 0 = unblocked, 1..N = 1-based index into blockers_
        std::vector<float> effectiveCosts;    // soft cost mirror for public queries
        std::vector<float> hardCosts;         // Pass 1: 0 inside core, +400 off-road pad
        std::vector<float> softCosts;         // Pass 2: +60 inside core, +400 off-road pad
        std::vector<int32_t> activeBlockers;  // indices into blockers_ set in blockerMask
    };

    bool loaded_ = false;
    uint16_t gridW_ = 0;
    uint16_t gridH_ = 0;
    float cellMeters_ = 4.0f;
    float invCellMeters_ = 0.25f;
    float halfMapX_ = 0.0f;
    float halfMapZ_ = 0.0f;
    float mapX_ = 0.0f;
    float mapZ_ = 0.0f;
    float cellCostLut_[256]{};
    float edgeHalfScale_[8]{};
    std::vector<uint8_t> cells_;            // row-major [iz * gridW_ + ix], 0=impassable, >=10 = cost * 10
    std::vector<float> baseCosts_;          // unscaled float terrain cost per cell
    std::vector<float> searchBaseCosts_;    // A* search base costs (off-road >30 scaled 8.0x)
    std::vector<RoadBlocker> blockers_;

    struct SnapKey {
        uint64_t blockerMask = 0;
        uint32_t rawCell = 0;
        bool operator==(const SnapKey& o) const noexcept {
            return blockerMask == o.blockerMask && rawCell == o.rawCell;
        }
    };
    struct SnapKeyHash {
        size_t operator()(const SnapKey& k) const noexcept {
            uint64_t h = k.blockerMask * 11400714819323198485ULL;
            h ^= static_cast<uint64_t>(k.rawCell) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return static_cast<size_t>(h);
        }
    };

    // Thread-safe memoization layer for repetitive terrain cost & passable-cell lookups
    struct CostLayerEntry {
        std::shared_ptr<const TerrainCostLayer> layer;
        std::list<uint64_t>::iterator lruIt;
    };
    mutable std::mutex memoMutex_;
    mutable std::unordered_map<uint64_t, CostLayerEntry> layerMemo_;
    mutable std::list<uint64_t> layerLru_;
    mutable std::unordered_map<SnapKey, int32_t, SnapKeyHash> snapMemo_;
    mutable std::atomic<uint64_t> layerHits_{0};
    mutable std::atomic<uint64_t> layerMisses_{0};
    mutable std::atomic<uint64_t> snapHits_{0};
    mutable std::atomic<uint64_t> snapMisses_{0};
    mutable std::atomic<uint64_t> secondPassCulled_{0};

    void WorldToCell(float wx, float wz, int& ix, int& iz) const;
    Vec2 CellToWorld(int ix, int iz) const;
    uint64_t ComputeRouteBlockerMask(float startX, float startZ, float goalX, float goalZ,
                                     const std::set<std::string>* finishedQuests) const;
    std::shared_ptr<const TerrainCostLayer> GetOrBuildCostLayer(uint64_t blockerMask) const;
    bool SnapToPassable(int& ix, int& iz, const TerrainCostLayer* layer) const;
};

// Frame-rate safe true-LRU route memoization cache so rendering, warehouse sourcing,
// quick-win scoring, and TSP edge matrices run in O(1) (~0.2 us).
// Supports exact blocker-state invalidation and symmetric static-endpoint reuse (B->A reverses A->B).
class RoadRouteCache {
public:
    explicit RoadRouteCache(size_t maxEntries = 512) : maxEntries_(maxEntries) {}

    void Clear();
    void SetLevel(const std::string& levelId);

    const RoadPathResult& GetOrCompute(const RoadNavGrid& grid, float startX, float startZ,
                                       float goalX, float goalZ,
                                       const std::set<std::string>* finishedQuests = nullptr,
                                       bool respectRoadblocks = true,
                                       bool staticEndpoints = false);

    size_t size() const { return index_.size(); }
    uint64_t hits() const { return hits_; }
    uint64_t misses() const { return misses_; }
    uint64_t symmetricHits() const { return symmetricHits_; }
    uint64_t evictions() const { return evictions_; }

private:
    struct Key {
        int32_t sx = 0;
        int32_t sz = 0;
        int32_t gx = 0;
        int32_t gz = 0;
        uint64_t blockerMask = 0;
        uint8_t flags = 0;  // bit 0: respectBlockers, bit 1: staticEndpoints

        bool operator==(const Key& o) const {
            return sx == o.sx && sz == o.sz && gx == o.gx && gz == o.gz &&
                   blockerMask == o.blockerMask && flags == o.flags;
        }
    };

    struct KeyHash {
        size_t operator()(const Key& k) const noexcept {
            uint64_t h = 1469598103934665603ULL;
            auto mix = [&](uint64_t v) {
                h ^= v;
                h *= 1099511628211ULL;
            };
            mix(static_cast<uint32_t>(k.sx));
            mix(static_cast<uint32_t>(k.sz));
            mix(static_cast<uint32_t>(k.gx));
            mix(static_cast<uint32_t>(k.gz));
            mix(k.blockerMask);
            mix(k.flags);
            return static_cast<size_t>(h);
        }
    };

    using Entry = std::pair<Key, RoadPathResult>;
    using EntryList = std::list<Entry>;

    size_t maxEntries_ = 512;
    std::string levelId_;
    EntryList lru_;
    std::unordered_map<Key, EntryList::iterator, KeyHash> index_;
    uint64_t hits_ = 0;
    uint64_t misses_ = 0;
    uint64_t symmetricHits_ = 0;
    uint64_t evictions_ = 0;

    const RoadPathResult& InsertLru(const Key& k, RoadPathResult&& val);
};

// Evaluate shortest distance from world point (px, pz) to an actual road-following polyline
// (replacing straight-line Euclidean corridor checks across lakes/mountains).
PolylineProximity EvalPolylineProximity(const std::vector<Vec2>& polyline, float px, float pz,
                                        float corridorMeters);

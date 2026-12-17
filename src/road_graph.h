// SPDX-License-Identifier: MIT
// Pure C++20 road & terrain navigation graph + multi-tier memoized A* pathfinder.
// Designed for zero-hitch runtime routing along actual SnowRunner roads, trails,
// and bridges while avoiding lakes, cliffs, and unfinished roadblocks.
#pragma once

#include "types.h"

#include <atomic>
#include <cstdint>
#include <cstring>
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
    std::string questIdUpper;
    std::string questIdLower;
    float x = 0.0f;
    float z = 0.0f;
    float radius = 24.0f;
    // Precomputed grid cell indices forming a road-width bridge deck across this blocker's span.
    // Applied ONLY when this blocker's quest/stage is completed (built), bridging water/rubble
    // gaps baked into static pre-build map imagery.
    std::vector<int32_t> deckCells;
    // Distinct base-terrain connected component IDs touched by this bridge's deck/abutments.
    std::vector<uint16_t> deckComponents;
};

struct BlockerMasks {
    uint64_t activeMask = 0ULL;  // Unfinished blockers that should obstruct routing
    uint64_t builtMask = 0ULL;   // Completed/built blockers whose decks should be paved
};

struct RoadPathResult {
    bool valid = false;
    bool usedRoadNetwork = false;
    bool detouredAroundBlocker = false;
    std::string avoidedBlockerQuestId;
    std::vector<std::string> crossedBuiltBlockerQuestIds;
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
    // Identity of the loaded grid contents (dims, cell size, map bounds, cost-pointer). Used by
    // RoadRouteCache to invalidate when the grid object is reused for different map data.
    uint64_t CacheSignature() const {
        uint64_t h = 14695981039346656037ULL;
        auto mix = [&](uint64_t v) {
            h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
        };
        mix(loaded_ ? 1u : 0u);
        mix(static_cast<uint64_t>(gridW_) << 16 | gridH_);
        float cm = cellMeters_, mx = mapX_, mz = mapZ_;
        uint32_t b[3];
        std::memcpy(b, &cm, 4);
        std::memcpy(b + 1, &mx, 4);
        std::memcpy(b + 2, &mz, 4);
        mix(b[0]);
        mix(b[1]);
        mix(b[2]);
        mix(reinterpret_cast<uintptr_t>(cells_.data()));
        mix(cells_.size());
        return h;
    }
    uint16_t gridH() const { return gridH_; }
    float cellMeters() const { return cellMeters_; }
    float mapX() const { return mapX_; }
    float mapZ() const { return mapZ_; }
    const std::vector<RoadBlocker>& blockers() const { return blockers_; }

    // ---- Real terrain-physics layers (rnav v2, from level pak *_map.pct rasters) ----
    // snow_/water_ store quantized per-cell classes; empty when the map grid is v1 or the
    // raster is absent. `HasTerrainLayers()` is true only when real data was loaded.
    bool HasTerrainLayers() const { return hasTerrainLayers_; }
    // Snow depth class at world (x, z): 0 none, 1 light (<64), 2 medium (<128), 3 deep (>=128).
    uint8_t SampleSnowClassAt(float wx, float wz) const;
    // Water class from real (water_height - height) depth: 0 dry, 1 shallow ford (<=1.6 m),
    // 2 deep water (>1.6 m). Returns 0 when layers are absent.
    uint8_t SampleWaterClassAt(float wx, float wz) const;
    // Water depth in metres at world (x, z); 0 when dry or layers absent.
    float SampleWaterDepthAt(float wx, float wz) const;
    // Real mud/extrude depth class at world (x, z): 0 none/hard, 1 light, 2 deep mud.
    // Summer maps: real mud depth (extrude_map). Winter maps: soft-deformable ground mask
    // (snow-covered material), not beach-mud.
    uint8_t SampleMudClassAt(float wx, float wz) const;
    // True when the grid was built from a winter/snow map (snow_map.pct present at build time);
    // supplied by the caller (IsSnowRegionOrLevel) for hazard interpretation.
    std::vector<uint8_t>& mutableSnowClassRef() { return snowClass_; }

    // Single-pass bitmask of blockers cleared by `finishedQuests` or `extraClearedMask` in O(B log F).
    // Compute once per logistics tick and pass to `MasksFromCleared` / `GetOrComputeWithClearedMask`
    // for O(1) route cache lookups and frame-rate-safe minimap rendering.
    uint64_t ComputeClearedMask(const std::set<std::string>* finishedQuests,
                                uint64_t extraClearedMask = 0ULL) const;

    // O(1) bitwise derivation of active (unfinished) and built (paved) masks from `clearedMask`.
    BlockerMasks MasksFromCleared(uint64_t clearedMask, bool respectRoadblocks = true) const noexcept;

    // Single-pass computation of both active and built blocker masks.
    BlockerMasks ComputeBlockerMasks(const std::set<std::string>* finishedQuests,
                                     bool respectRoadblocks = true,
                                     uint64_t extraClearedMask = 0ULL) const;

    // Exact bitmask of active (unfinished) blockers in `blockers_` for cache invalidation.
    // Returns 0 when `respectRoadblocks` is false or all blockers are completed.
    uint64_t ComputeBlockerMask(const std::set<std::string>* finishedQuests,
                                bool respectRoadblocks = true,
                                uint64_t extraClearedMask = 0ULL) const;

    // Exact bitmask of completed/built blockers in `blockers_` whose bridge decks should be paved.
    uint64_t ComputeBuiltMask(const std::set<std::string>* finishedQuests,
                              bool respectRoadblocks = true,
                              uint64_t extraClearedMask = 0ULL) const;

    // Base cost multiplier at world (x, z): 0.0f = impassable, 1.0f = paved road,
    // ~1.4f = dirt road, >=10.0f = offroad. Backed by precomputed float terrain table.
    float SampleCostAt(float wx, float wz) const;

    // Blocker-aware memoized terrain cost lookup (includes obstruction penalty for
    // unfinished bridges/roadblocks active in `blockerMask` and paved road cost for built bridges).
    float SampleEffectiveCostAt(float wx, float wz, uint64_t blockerMask,
                                uint64_t builtMask = 0ULL) const;

    bool IsRoadAt(float wx, float wz) const {
        const float c = SampleCostAt(wx, wz);
        return c > 0.0f && c <= 2.6f;
    }

    // Compute road-following path from (startX, startZ) to (goalX, goalZ) using a precomputed
    // `clearedMask` (zero std::set lookups).
    RoadPathResult FindPathWithClearedMask(float startX, float startZ, float goalX, float goalZ,
                                           uint64_t clearedMask,
                                           bool respectRoadblocks = true) const;

    // Compute road-following path from (startX, startZ) to (goalX, goalZ).
    // Uses memoized blocker/built-bridge cost layers, snap-to-passable cache, generation-stamped
    // zero-allocation A* scratchpad, and triangle-inequality blocker ellipse culling.
    RoadPathResult FindPath(float startX, float startZ, float goalX, float goalZ,
                            const std::set<std::string>* finishedQuests = nullptr,
                            bool respectRoadblocks = true,
                            uint64_t extraClearedMask = 0ULL) const;

    TerrainMemoStats GetMemoStats() const;
    size_t healedPermanentBridgeCount() const { return healedPermanentBridgeCount_; }
    void ClearMemoCaches() const;

private:
    struct LayerKey {
        uint64_t activeMask = 0;
        uint64_t builtMask = 0;
        bool operator==(const LayerKey& o) const noexcept {
            return activeMask == o.activeMask && builtMask == o.builtMask;
        }
    };
    struct LayerKeyHash {
        size_t operator()(const LayerKey& k) const noexcept {
            uint64_t h = k.activeMask * 11400714819323198485ULL;
            h ^= k.builtMask + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return static_cast<size_t>(h);
        }
    };

    // Memoized terrain cost layer for a specific (activeBlockerMask, builtBridgeMask) pair.
    // Eliminates per-query blocker rasterization and removes blocker branches from A* inner loop.
    struct TerrainCostLayer {
        LayerKey key{};
        std::vector<uint8_t> blockerIds;      // 0 = unblocked, 1..N = 1-based index into blockers_
        std::vector<uint8_t> builtBridgeIds;  // 0 = none, 1..N = 1-based built blocker deck
        std::vector<float> hardCosts;         // Pass 1: 0 inside unbuilt core, 1.2f on built decks
        std::vector<float> softCosts;         // Pass 2 & public queries: +60 inside unbuilt core, 1.2f on built decks
        std::vector<int32_t> activeBlockers;  // indices into blockers_ set in activeMask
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
    float minPassableCost_ = 1.0f;
    float cellCostLut_[256]{};
    std::vector<uint8_t> cells_;            // row-major [iz * gridW_ + ix], 0=impassable, >=10 = cost * 10
    // Real terrain layers (empty for v1 .rnav): quantized classes per cell.
    bool hasTerrainLayers_ = false;
    std::vector<uint8_t> snowClass_;        // 0..3
    std::vector<uint8_t> waterClass_;       // 0..2
    std::vector<uint8_t> mudClass_;         // 0..2
    std::vector<uint16_t> baseComponentId_; // 4-connected passable terrain component ID (0=impassable)
    std::vector<float> baseCosts_;          // unscaled float terrain cost per cell
    std::vector<float> searchBaseCosts_;    // A* search base costs (off-road >30 scaled 8.0x)
    std::vector<RoadBlocker> blockers_;
    uint64_t allBlockerMask_ = 0ULL;
    size_t healedPermanentBridgeCount_ = 0;

    struct SnapKey {
        uint64_t activeMask = 0;
        uint64_t builtMask = 0;
        uint32_t rawCell = 0;
        bool operator==(const SnapKey& o) const noexcept {
            return activeMask == o.activeMask && builtMask == o.builtMask && rawCell == o.rawCell;
        }
    };
    struct SnapKeyHash {
        size_t operator()(const SnapKey& k) const noexcept {
            uint64_t h = k.activeMask * 11400714819323198485ULL;
            h ^= k.builtMask + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            h ^= static_cast<uint64_t>(k.rawCell) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return static_cast<size_t>(h);
        }
    };

    // Thread-safe memoization layer for repetitive terrain cost & passable-cell lookups
    struct CostLayerEntry {
        std::shared_ptr<const TerrainCostLayer> layer;
        std::list<LayerKey>::iterator lruIt;
    };
    mutable std::mutex memoMutex_;
    mutable std::unordered_map<LayerKey, CostLayerEntry, LayerKeyHash> layerMemo_;
    mutable std::list<LayerKey> layerLru_;
    mutable std::unordered_map<SnapKey, int32_t, SnapKeyHash> snapMemo_;
    mutable std::atomic<uint64_t> layerHits_{0};
    mutable std::atomic<uint64_t> layerMisses_{0};
    mutable std::atomic<uint64_t> snapHits_{0};
    mutable std::atomic<uint64_t> snapMisses_{0};
    mutable std::atomic<uint64_t> secondPassCulled_{0};

    void WorldToCell(float wx, float wz, int& ix, int& iz) const;
    Vec2 CellToWorld(int ix, int iz) const;
    void PrecomputeBaseComponents();
    void HealPermanentBridgeGaps();
    void PrecomputeBlockerDecks();
    bool CanReachByComponents(int32_t startIdx, int32_t goalIdx, uint64_t builtMask) const noexcept;
    bool IsBlockerCleared(const RoadBlocker& rb, size_t idx,
                          const std::set<std::string>* finishedQuests,
                          uint64_t extraClearedMask) const;
    uint64_t ComputeRouteBlockerMaskFromCleared(float startX, float startZ, float goalX,
                                                float goalZ, uint64_t clearedMask) const;
    std::shared_ptr<const TerrainCostLayer> GetOrBuildCostLayer(uint64_t activeMask,
                                                                uint64_t builtMask) const;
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

    // Zero-scan O(1) lookup using a `clearedMask` precomputed once per logistics tick via
    // `RoadNavGrid::ComputeClearedMask`.
    const RoadPathResult& GetOrComputeWithClearedMask(const RoadNavGrid& grid, float startX,
                                                      float startZ, float goalX, float goalZ,
                                                      uint64_t clearedMask,
                                                      bool respectRoadblocks = true,
                                                      bool staticEndpoints = false);

    const RoadPathResult& GetOrCompute(const RoadNavGrid& grid, float startX, float startZ,
                                       float goalX, float goalZ,
                                       const std::set<std::string>* finishedQuests = nullptr,
                                       bool respectRoadblocks = true,
                                       bool staticEndpoints = false,
                                       uint64_t extraClearedMask = 0ULL);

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
        uint64_t builtMask = 0;
        uint8_t flags = 0;  // bit 0: respectBlockers, bit 1: staticEndpoints
        uint32_t gridId = 0;

        bool operator==(const Key& o) const {
            return sx == o.sx && sz == o.sz && gx == o.gx && gz == o.gz &&
                   blockerMask == o.blockerMask && builtMask == o.builtMask && flags == o.flags &&
                   gridId == o.gridId;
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
            mix(k.builtMask);
            mix(k.flags);
            mix(k.gridId);
            return static_cast<size_t>(h);
        }
    };

    using Entry = std::pair<Key, RoadPathResult>;
    using EntryList = std::list<Entry>;

    // Identity of the RoadNavGrid the cached entries were computed against. Two grids can
    // share a level id (reloaded map, sibling with same id, synthetic harness) without sharing
    // a coordinate space; -- see EnsureGrid().
    const RoadNavGrid* gridPtr_ = nullptr;
    uint64_t gridStamp_ = 0;
    uint32_t gridId_ = 0;
    uint32_t nextGridId_ = 1;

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

// Sample the remaining portion of a road-following polyline against the binary .rnav grid
// to break down upcoming tarmac, dirt/gravel, and mud/off-road meters for surface-aware ETA
// and terrain-coded route visualization.
RouteSurfaceProfile ComputeRouteSurfaceProfile(const std::vector<Vec2>& polyline, float playerX,
                                               float playerZ, bool hasPlayerPos,
                                               const RoadNavGrid& grid,
                                               uint64_t activeBlockerMask = 0ULL,
                                               uint64_t builtBlockerMask = 0ULL);

// Trim already-driven segments behind the player's closest projection along the active road
// polyline (within maxSnapMeters), writing a clean forward-only polyline into `out` (reusing
// its heap capacity across frames for zero per-frame allocations).
void TrimPolylineFromPlayerInto(const std::vector<Vec2>& polyline, float playerX, float playerZ,
                                std::vector<Vec2>& out, float maxSnapMeters = 85.0f);

std::vector<Vec2> TrimPolylineFromPlayer(const std::vector<Vec2>& polyline, float playerX,
                                         float playerZ, float maxSnapMeters = 85.0f);




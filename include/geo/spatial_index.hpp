#pragma once

#include <cstddef>
#include <cstdint>
#include <shared_mutex>
#include <unordered_map>
#include <vector>

#include "geo/event.hpp"
#include "geo/geometry.hpp"

namespace geo {

// Spatial index for proximity queries.
//
// Design notes (this is the hot path):
//
//  * Cells are a discretized lat/lon grid whose longitude step is
//    scaled by cos(lat) at the cell's latitude, so cells stay roughly
//    square in metres. This is the cheap analogue of S2 cell levels and
//    keeps false-positive fanout bounded near the poles.
//  * Each cell stores *tuples* (event id + cached lat/lon) contiguously
//    rather than pointers. Query scans are therefore sequential in
//    memory: no per-element indirection, no cache-line hop per
//    candidate. This is the single biggest win versus a naive
//    vector<Event*> layout.
//  * Batch removal uses the swap-erase trick; `order` records which
//    slot each id occupies so removal stays O(1) and does not scan.
//  * Reads take a shared lock; writes take a unique lock. Snapshot
//    queries (snapshot_of) copy under a shared lock and release it
//    before scanning, so long scans never block ingestion.
class SpatialIndex {
public:
    struct IndexedEvent {
        std::uint64_t id;
        float lat;
        float lon;
    };

    // `cell_degrees` is the latitude step; longitude step is derived
    // per cell as cell_degrees / cos(lat).
    explicit SpatialIndex(double cell_degrees = 0.01);

    void insert(const Event& e);
    void remove(std::uint64_t id);
    void clear();

    // Point-in-radius query. Returns ids in unspecified order.
    [[nodiscard]] std::vector<std::uint64_t> query_radius(
        const Point& center, double radius_m) const;

    // Same as query_radius, but the candidate scan runs outside the
    // lock. Prefer this under concurrent ingestion.
    [[nodiscard]] std::vector<std::uint64_t> query_radius_snapshot(
        const Point& center, double radius_m) const;

    [[nodiscard]] std::size_t size() const;
    [[nodiscard]] std::size_t cell_count() const;
    [[nodiscard]] std::size_t collision_buckets() const;  // buckets >1 element

    // Duplicate id detection counter (inserts rejected as duplicates).
    [[nodiscard]] std::uint64_t rejected_duplicates() const noexcept {
        return rejected_duplicates_;
    }

private:
    struct CellKey {
        std::int32_t lat_cell;
        std::int32_t lon_cell;
        bool operator==(const CellKey& o) const noexcept {
            return lat_cell == o.lat_cell && lon_cell == o.lon_cell;
        }
    };

    struct CellKeyHash {
        std::size_t operator()(const CellKey& k) const noexcept {
            // SplitMix-ish mix of the two int32 fields.
            std::uint64_t x = (static_cast<std::uint64_t>(
                                   static_cast<std::uint32_t>(k.lat_cell)) << 32) |
                              static_cast<std::uint32_t>(k.lon_cell);
            x ^= x >> 33;
            x *= 0xff51afd7ed558ccdULL;
            x ^= x >> 33;
            return static_cast<std::size_t>(x);
        }
    };

    struct Cell {
        std::vector<IndexedEvent> items;
    };

    // Map of occupied cells only: empty cells cost nothing.
    using CellMap = std::unordered_map<CellKey, Cell, CellKeyHash>;

    [[nodiscard]] CellKey key_for(const Point& p) const noexcept;
    [[nodiscard]] std::vector<std::uint64_t> scan(const CellMap& cells,
                                                  const Point& center,
                                                  double radius_m) const;

    double cell_degrees_;
    mutable std::shared_mutex mutex_;
    CellMap cells_;
    // id -> (cell, slot) so removal is O(1) and never scans cells.
    std::unordered_map<std::uint64_t, std::pair<CellKey, std::size_t>> order_;
    std::uint64_t rejected_duplicates_ = 0;
};

} // namespace geo

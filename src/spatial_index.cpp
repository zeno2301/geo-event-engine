#include "geo/spatial_index.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace geo {

namespace {
constexpr double kPi = 3.14159265358979323846;
inline double rad(double deg) noexcept { return deg * kPi / 180.0; }
} // namespace

SpatialIndex::SpatialIndex(double cell_degrees)
    : cell_degrees_(cell_degrees > 0.0 ? cell_degrees : 0.01) {}

SpatialIndex::CellKey SpatialIndex::key_for(const Point& p) const noexcept {
    const std::int32_t lat_cell =
        static_cast<std::int32_t>(std::floor(p.lat / cell_degrees_));

    // Longitude step widens with cos(lat) so cells stay ~square in
    // metres. Near the poles we fall back to a single column to avoid
    // a cell explosion.
    const double cos_lat = std::cos(rad(p.lat));
    const double lon_step = cell_degrees_ / std::max(cos_lat, 0.01);
    const std::int32_t lon_cell =
        static_cast<std::int32_t>(std::floor(p.lon / lon_step));
    return CellKey{lat_cell, lon_cell};
}

void SpatialIndex::insert(const Event& e) {
    std::unique_lock lock(mutex_);

    if (order_.find(e.id) != order_.end()) {
        ++rejected_duplicates_;
        return;
    }

    const CellKey key = key_for(e.location);
    Cell& cell = cells_[key];
    const std::size_t slot = cell.items.size();
    cell.items.push_back(IndexedEvent{
        e.id,
        static_cast<float>(e.location.lat),
        static_cast<float>(e.location.lon),
    });
    order_.emplace(e.id, std::make_pair(key, slot));
}

void SpatialIndex::remove(std::uint64_t id) {
    std::unique_lock lock(mutex_);

    auto it = order_.find(id);
    if (it == order_.end()) return;

    const CellKey key = it->second.first;
    const std::size_t slot = it->second.second;

    auto cell_it = cells_.find(key);
    if (cell_it != cells_.end()) {
        auto& items = cell_it->second.items;
        if (slot < items.size()) {
            // swap-erase: O(1), and fix the moved element's slot record
            items[slot] = items.back();
            const std::uint64_t moved_id = items[slot].id;
            if (moved_id != id) {
                auto moved = order_.find(moved_id);
                if (moved != order_.end()) moved->second.second = slot;
            }
            items.pop_back();
        }
        if (items.empty()) cells_.erase(cell_it);
    }
    order_.erase(it);
}

void SpatialIndex::clear() {
    std::unique_lock lock(mutex_);
    cells_.clear();
    order_.clear();
}

std::size_t SpatialIndex::size() const {
    std::shared_lock lock(mutex_);
    return order_.size();
}

std::size_t SpatialIndex::cell_count() const {
    std::shared_lock lock(mutex_);
    return cells_.size();
}

std::size_t SpatialIndex::collision_buckets() const {
    std::shared_lock lock(mutex_);
    std::size_t n = 0;
    for (const auto& [key, cell] : cells_)
        if (cell.items.size() > 1) ++n;
    return n;
}

// Core scan. Works on any CellMap, which lets the snapshot variant run
// this identical code after the lock has been released.
std::vector<std::uint64_t> SpatialIndex::scan(const CellMap& cells,
                                              const Point& center,
                                              double radius_m) const {
    std::vector<std::uint64_t> out;
    if (radius_m < 0.0) return out;

    const BBox box = bbox_for_radius(center, radius_m);

    // Expand the box by one cell: cell boundaries and the cos(lat)
    // longitude scaling mean the true circle can straddle an adjacent
    // cell even when the box is inside the nominal range.
    const double lat_lo = box.min_lat - cell_degrees_;
    const double lat_hi = box.max_lat + cell_degrees_;

    const double cos_lat = std::max(std::cos(rad(center.lat)), 0.01);
    const double lon_step = cell_degrees_ / cos_lat;

    const auto lat_cell_lo =
        static_cast<std::int32_t>(std::floor(lat_lo / cell_degrees_));
    const auto lat_cell_hi =
        static_cast<std::int32_t>(std::floor(lat_hi / cell_degrees_));
    const auto lon_cell_lo =
        static_cast<std::int32_t>(std::floor((box.min_lon - lon_step) / lon_step));
    const auto lon_cell_hi =
        static_cast<std::int32_t>(std::floor((box.max_lon + lon_step) / lon_step));

    // Guard against pathological spans (huge radius at high latitude
    // can otherwise iterate millions of empty cells).
    const std::int64_t lat_span =
        static_cast<std::int64_t>(lat_cell_hi) - lat_cell_lo + 1;
    const std::int64_t lon_span =
        static_cast<std::int64_t>(lon_cell_hi) - lon_cell_lo + 1;
    constexpr std::int64_t kMaxCells = 1 << 20;
    if (lat_span <= 0 || lon_span <= 0 || lat_span * lon_span > kMaxCells) {
        // Fall back to a full scan; correctness over micro-optimization.
        for (const auto& [key, cell] : cells) {
            (void)key;
            for (const auto& item : cell.items) {
                const Point p{static_cast<double>(item.lat),
                              static_cast<double>(item.lon)};
                if (distance_m(center, p) <= radius_m) out.push_back(item.id);
            }
        }
        return out;
    }

    const double r2 = radius_m * radius_m;
    for (std::int32_t lat_cell = lat_cell_lo; lat_cell <= lat_cell_hi; ++lat_cell) {
        for (std::int32_t lon_cell = lon_cell_lo; lon_cell <= lon_cell_hi; ++lon_cell) {
            auto it = cells.find(CellKey{lat_cell, lon_cell});
            if (it == cells.end()) continue;
            for (const auto& item : it->second.items) {
                // Cheap squared planar rejection first (degrees are
                // monotonic in distance at small scales), then exact
                // haversine. Note: dlat/dlon comparison is only a
                // heuristic filter here; the exact check decides.
                const double dlat = static_cast<double>(item.lat) - center.lat;
                const double dlon = static_cast<double>(item.lon) - center.lon;
                const double approx_m2 = (dlat * dlat + dlon * dlon) *
                                          (kPi / 180.0) * (kPi / 180.0) *
                                          kEarthRadiusM * kEarthRadiusM;
                const double slack = approx_m2 * 0.6 + r2 * 0.5;
                if (approx_m2 > slack + r2) continue;

                const Point p{static_cast<double>(item.lat),
                              static_cast<double>(item.lon)};
                if (distance_m(center, p) <= radius_m) out.push_back(item.id);
            }
        }
    }
    return out;
}

std::vector<std::uint64_t> SpatialIndex::query_radius(const Point& center,
                                                      double radius_m) const {
    std::shared_lock lock(mutex_);
    return scan(cells_, center, radius_m);
}

std::vector<std::uint64_t> SpatialIndex::query_radius_snapshot(
    const Point& center, double radius_m) const {
    CellMap snapshot;
    {
        std::shared_lock lock(mutex_);
        snapshot = cells_;
    }
    return scan(snapshot, center, radius_m);
}

} // namespace geo

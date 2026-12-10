#pragma once

#include <cmath>
#include <cstdint>
#include <string>

namespace geo {

// Geographic point in WGS84 degrees. Coordinates are doubles; all
// distance math is done on the unit sphere (haversine), which is
// accurate to ~0.5% versus ellipsoidal geometry — adequate for
// geofencing and nearest-node matching, and much cheaper.
struct Point {
    double lat = 0.0;  // [-90, 90]
    double lon = 0.0;  // [-180, 180]

    [[nodiscard]] bool valid() const noexcept {
        return std::isfinite(lat) && std::isfinite(lon) &&
               lat >= -90.0 && lat <= 90.0 && lon >= -180.0 && lon <= 180.0;
    }
};

// Axis-aligned bounding box in degrees.
struct BBox {
    double min_lat = 0.0;
    double min_lon = 0.0;
    double max_lat = 0.0;
    double max_lon = 0.0;

    [[nodiscard]] bool contains(const Point& p) const noexcept {
        return p.lat >= min_lat && p.lat <= max_lat &&
               p.lon >= min_lon && p.lon <= max_lon;
    }
    [[nodiscard]] bool intersects(const BBox& o) const noexcept {
        return !(o.min_lat > max_lat || o.max_lat < min_lat ||
                 o.min_lon > max_lon || o.max_lon < min_lon);
    }
    [[nodiscard]] double center_lat() const noexcept { return (min_lat + max_lat) * 0.5; }
    [[nodiscard]] double center_lon() const noexcept { return (min_lon + max_lon) * 0.5; }
};

inline constexpr double kEarthRadiusM = 6'371'008.8;

// Great-circle distance in metres (haversine).
[[nodiscard]] double distance_m(const Point& a, const Point& b) noexcept;

// Bounding box covering a circle of `radius_m` around `center`.
// Longitude span is widened by 1/cos(lat) to stay correct at high
// latitudes and is clamped at the poles.
[[nodiscard]] BBox bbox_for_radius(const Point& center, double radius_m) noexcept;

// True if `p` is within `radius_m` of `center`. Uses the cheap bbox
// rejection first, then exact haversine.
[[nodiscard]] bool within_radius(const Point& center, double radius_m,
                                 const Point& p) noexcept;

} // namespace geo

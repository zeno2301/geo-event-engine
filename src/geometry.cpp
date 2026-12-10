#include "geo/geometry.hpp"

#include <algorithm>

namespace geo {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr double kDegToRad = kPi / 180.0;

inline double rad(double deg) noexcept { return deg * kDegToRad; }
} // namespace

double distance_m(const Point& a, const Point& b) noexcept {
    const double lat1 = rad(a.lat), lat2 = rad(b.lat);
    const double dlat = lat2 - lat1;
    const double dlon = rad(b.lon - a.lon);

    const double sin_dlat = std::sin(dlat * 0.5);
    const double sin_dlon = std::sin(dlon * 0.5);
    const double h = sin_dlat * sin_dlat +
                     std::cos(lat1) * std::cos(lat2) * sin_dlon * sin_dlon;
    // clamp guards against h slightly >1 from rounding
    const double c = 2.0 * std::asin(std::sqrt(std::min(1.0, h)));
    return kEarthRadiusM * c;
}

BBox bbox_for_radius(const Point& center, double radius_m) noexcept {
    const double angular = radius_m / kEarthRadiusM;          // radians
    const double dlat_deg = angular / kDegToRad;

    BBox box;
    box.min_lat = std::max(-90.0, center.lat - dlat_deg);
    box.max_lat = std::min(90.0, center.lat + dlat_deg);

    // Longitude degrees shrink as we approach the poles. Guard the
    // cosine against zero so the box spans the whole globe there.
    const double cos_lat = std::cos(rad(center.lat));
    if (cos_lat < 1e-12) {
        box.min_lon = -180.0;
        box.max_lon = 180.0;
        return box;
    }
    const double dlon_deg = dlat_deg / cos_lat;
    if (dlon_deg >= 180.0) {
        box.min_lon = -180.0;
        box.max_lon = 180.0;
        return box;
    }
    // Deliberately not wrapping across the antimeridian: a box that
    // wrapped would need split representation; instead we clamp, and
    // within_radius() still answers correctly via haversine.
    box.min_lon = std::max(-180.0, center.lon - dlon_deg);
    box.max_lon = std::min(180.0, center.lon + dlon_deg);
    return box;
}

bool within_radius(const Point& center, double radius_m, const Point& p) noexcept {
    if (radius_m < 0.0) return false;
    const BBox box = bbox_for_radius(center, radius_m);
    if (!box.contains(p)) return false;
    return distance_m(center, p) <= radius_m;
}

} // namespace geo

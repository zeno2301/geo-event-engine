#pragma once

#include <atomic>
#include <cstdint>
#include <string>

#include "geo/geometry.hpp"

namespace geo {

// Event categories. Kept as a fixed enum so a hot-path filter is a
// single integer compare rather than a string match.
enum class EventType : std::uint8_t {
    Unknown    = 0,
    Traffic    = 1,
    Weather    = 2,
    Incidents  = 3,
    Transport  = 4,
    Utilities  = 5,
};

[[nodiscard]] const char* to_string(EventType t) noexcept;
[[nodiscard]] EventType event_type_from(std::string_view name) noexcept;

// A single geo-spatial event flowing through the engine.
struct Event {
    std::uint64_t id = 0;
    std::int64_t  timestamp_ms = 0;  // epoch millis, UTC
    EventType     type = EventType::Unknown;
    Point         location{};
    double        severity = 0.0;    // [0, 1], feed-dependent
    std::string   source;            // ingest origin, for tracing
};

} // namespace geo

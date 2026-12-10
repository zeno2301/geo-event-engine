#include "geo/event.hpp"

#include <string_view>

namespace geo {

const char* to_string(EventType t) noexcept {
    switch (t) {
        case EventType::Traffic:   return "traffic";
        case EventType::Weather:   return "weather";
        case EventType::Incidents: return "incidents";
        case EventType::Transport: return "transport";
        case EventType::Utilities: return "utilities";
        case EventType::Unknown:   break;
    }
    return "unknown";
}

EventType event_type_from(std::string_view name) noexcept {
    if (name == "traffic")   return EventType::Traffic;
    if (name == "weather")   return EventType::Weather;
    if (name == "incidents") return EventType::Incidents;
    if (name == "transport") return EventType::Transport;
    if (name == "utilities") return EventType::Utilities;
    return EventType::Unknown;
}

} // namespace geo

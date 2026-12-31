#include "router/road_rules.hpp"

#include <array>
#include <cmath>

namespace router {
namespace {

struct ClassInfo {
    std::string_view highway;
    double speed_kmh;
};

// Indexed by RoadClass.
constexpr std::array<ClassInfo, 10> kClasses{{
    {"motorway", 80}, {"motorway_link", 50}, {"trunk", 65}, {"trunk_link", 40},
    {"primary", 55}, {"primary_link", 35}, {"secondary", 45}, {"secondary_link", 30},
    {"tertiary", 35}, {"tertiary_link", 25},
}};

bool open_to_cars(const TagLookup& tag) {
    // The most specific access tag present decides.
    for (const char* key : {"motorcar", "motor_vehicle", "vehicle", "access"}) {
        if (const auto value = tag(key)) return *value != "no" && *value != "private";
    }
    return true;
}

Direction direction_of(const TagLookup& tag, RoadClass road_class) {
    const std::string_view oneway = tag("oneway").value_or("");
    if (oneway == "yes" || oneway == "true" || oneway == "1") return Direction::forward;
    if (oneway == "-1" || oneway == "reverse") return Direction::backward;
    if (oneway == "no" || oneway == "false" || oneway == "0") return Direction::both;
    const std::string_view junction = tag("junction").value_or("");
    if (junction == "roundabout" || junction == "circular" || road_class == RoadClass::motorway) {
        return Direction::forward;
    }
    return Direction::both;
}

}  // namespace

std::optional<WayRule> classify_way(const TagLookup& tag) {
    const auto highway = tag("highway");
    if (!highway) return std::nullopt;
    for (std::size_t i = 0; i < kClasses.size(); ++i) {
        if (kClasses[i].highway != *highway) continue;
        if (tag("area").value_or("") == "yes" || !open_to_cars(tag)) return std::nullopt;
        const auto road_class = static_cast<RoadClass>(i);
        return WayRule{road_class, direction_of(tag, road_class)};
    }
    return std::nullopt;
}

double speed_kmh(RoadClass road_class) noexcept {
    return kClasses[static_cast<std::size_t>(road_class)].speed_kmh;
}

Weight length_dm(double metres) noexcept { return static_cast<Weight>(std::ceil(metres * 10)); }

Weight time_ms(double metres, RoadClass road_class) noexcept {
    return static_cast<Weight>(std::ceil(metres * 3600 / speed_kmh(road_class)));
}

}  // namespace router

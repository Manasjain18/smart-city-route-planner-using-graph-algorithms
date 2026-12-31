#pragma once

#include <functional>
#include <optional>
#include <string_view>

#include "router/road_network.hpp"
#include "router/types.hpp"

namespace router {

/// How OpenStreetMap tags become roads. The rules match tools/count_tier_a.py,
/// and a test compares the two.

enum class RoadClass {
    motorway, motorway_link, trunk, trunk_link, primary, primary_link,
    secondary, secondary_link, tertiary, tertiary_link,
};

/// What a way's tags say about it.
struct WayRule {
    RoadClass road_class;
    Direction direction;
};

/// Returns a tag's value, or nullopt if the way does not have it.
using TagLookup = std::function<std::optional<std::string_view>(const char* key)>;

/// The road a way describes, or nullopt if it is not one of the ten classes, is
/// an area, or is closed to ordinary cars.
[[nodiscard]] std::optional<WayRule> classify_way(const TagLookup& tag);

/// Recorded in each graph file. Change it whenever speed_kmh changes.
inline constexpr std::string_view kSpeedTableVersion = "speeds-v1";

/// ASSUMED free-flow car speeds, not measurements.
[[nodiscard]] double speed_kmh(RoadClass road_class) noexcept;

/// Arc weights for a straight segment, rounded up: a short segment must not cost
/// zero, which would destroy the straight-line bound.
[[nodiscard]] Weight length_dm(double metres) noexcept;
[[nodiscard]] Weight time_ms(double metres, RoadClass road_class) noexcept;

}  // namespace router

#pragma once

#include "router/graph.hpp"

namespace router {

/// Great-circle distance in metres on a spherical Earth (haversine formula).
[[nodiscard]] double great_circle_m(Coordinate a, Coordinate b) noexcept;

}  // namespace router

#pragma once

#include <array>

#include "router/geo.hpp"
#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

/// The largest k such that every arc costs at least k per metre of straight-line
/// distance between its ends. Computed from the graph rather than from an assumed
/// top speed, so the A* bound stays valid even if the data is inconsistent.
/// Returns 0 (no guidance) without coordinates, or if some arc spans distance for
/// free. O(m).
[[nodiscard]] double straight_line_scale(const Graph& graph, Metric metric) noexcept;

/// Both metrics' scales, indexed by Metric, computing each arc's distance once.
[[nodiscard]] std::array<double, 2> straight_line_scales(const Graph& graph) noexcept;

/// A* lower bound: scale times the great-circle distance to the target.
/// Consistent because great-circle distance obeys the triangle inequality and
/// every arc weight is an integer of at least scale times its ends' distance.
class StraightLineBound {
public:
    StraightLineBound(const Graph& graph, double scale, NodeId target) noexcept
        : coordinates_(graph.coordinates()), scale_(scale), target_(target) {}

    Cost operator()(NodeId v) const noexcept {
        if (scale_ == 0.0) return 0;
        return static_cast<Cost>(scale_ * great_circle_m(coordinates_[v], coordinates_[target_]));
    }

private:
    std::span<const Coordinate> coordinates_;
    double scale_;
    NodeId target_;
};

}  // namespace router

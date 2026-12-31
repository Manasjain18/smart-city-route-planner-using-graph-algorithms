#include "router/straight_line.hpp"

#include <algorithm>
#include <limits>

namespace router {

std::array<double, 2> straight_line_scales(const Graph& graph) noexcept {
    if (!graph.has_coordinates()) return {0.0, 0.0};
    constexpr double kNone = std::numeric_limits<double>::infinity();
    const auto coordinates = graph.coordinates();
    std::array<double, 2> scales{kNone, kNone};
    for (NodeId v = 0; v < graph.node_count(); ++v) {
        for (ArcId a = graph.first_arc(v); a != graph.end_arc(v); ++a) {
            const Arc& arc = graph.arc(a);
            const double metres = great_circle_m(coordinates[v], coordinates[arc.head]);
            if (!(metres > 0)) continue;
            scales[0] = std::min(scales[0], arc.time_ms / metres);
            scales[1] = std::min(scales[1], arc.length_dm / metres);
        }
    }
    // Shave off a hair so floating-point rounding cannot push a bound too high.
    for (double& scale : scales) scale = scale == kNone ? 0.0 : scale * (1.0 - 1e-9);
    return scales;
}

double straight_line_scale(const Graph& graph, Metric metric) noexcept {
    return straight_line_scales(graph)[static_cast<std::size_t>(metric)];
}

}  // namespace router

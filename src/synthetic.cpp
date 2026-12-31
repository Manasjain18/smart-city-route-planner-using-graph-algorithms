#include "router/synthetic.hpp"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include "router/geo.hpp"

namespace router {

Graph make_grid_graph(const GridOptions& o) {
    if (o.width == 0 || o.height == 0 || o.width > 10'000 || o.height > 10'000) {
        throw GraphError("grid sides must be between 1 and 10000");
    }
    const std::size_t n = o.width * o.height;
    Random random(o.seed);

    constexpr double kSpacingDegrees = 0.0045;  // about 500 m
    std::vector<Coordinate> coordinates(n);
    for (std::size_t y = 0; y < o.height; ++y) {
        for (std::size_t x = 0; x < o.width; ++x) {
            const double lat = 20.0 + (static_cast<double>(y) + 0.6 * random.unit()) * kSpacingDegrees;
            const double lon = 75.0 + (static_cast<double>(x) + 0.6 * random.unit()) * kSpacingDegrees;
            coordinates[y * o.width + x] = {static_cast<std::int32_t>(std::llround(lat * 1e7)),
                                            static_cast<std::int32_t>(std::llround(lon * 1e7))};
        }
    }

    std::vector<InputArc> arcs;
    arcs.reserve(4 * n);
    RoadId road = 0;
    const auto connect = [&](std::size_t from, std::size_t to, bool highway) {
        if (!highway && random.unit() < o.missing_fraction) return;
        const double speed_kmh = highway ? 80.0 : (random.below(4) == 0 ? 50.0 : 30.0);
        const double metres = great_circle_m(coordinates[from], coordinates[to]) *
                              (1.0 + 0.25 * random.unit());  // roads wind
        const auto length = static_cast<Weight>(std::llround(metres * 10));
        const auto time = static_cast<Weight>(std::llround(metres / (speed_kmh / 3.6) * 1000));
        auto a = static_cast<NodeId>(from);
        auto b = static_cast<NodeId>(to);
        const bool one_way = !highway && random.unit() < o.one_way_fraction;
        if (one_way && random.below(2) == 0) std::swap(a, b);
        arcs.push_back({a, b, time, length, road});
        if (!one_way) arcs.push_back({b, a, time, length, road});
        ++road;
    };

    const auto is_highway = [&o](std::size_t line) {
        return o.highway_every != 0 && line % o.highway_every == 0;
    };
    for (std::size_t y = 0; y < o.height; ++y) {
        for (std::size_t x = 0; x < o.width; ++x) {
            const std::size_t v = y * o.width + x;
            if (x + 1 < o.width) connect(v, v + 1, is_highway(y));
            if (y + 1 < o.height) connect(v, v + o.width, is_highway(x));
        }
    }
    return Graph::from_arcs(n, arcs, std::move(coordinates));
}

}  // namespace router

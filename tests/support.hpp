#pragma once

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

#include "router/graph.hpp"
#include "router/search.hpp"
#include "router/synthetic.hpp"

namespace router::test {

/// The reference solver: Bellman-Ford. Deliberately shares no logic with the
/// search under test, and is obviously right for non-negative weights.
inline std::vector<Cost> bellman_ford(const Graph& g, Metric metric, NodeId source) {
    std::vector<Cost> dist(g.node_count(), kUnreachable);
    dist.at(source) = 0;
    for (bool changed = true; changed;) {
        changed = false;
        for (NodeId v = 0; v < g.node_count(); ++v) {
            if (dist[v] == kUnreachable) continue;
            for (ArcId a = g.first_arc(v); a != g.end_arc(v); ++a) {
                const Cost candidate = dist[v] + g.arc(a).weight(metric);
                if (candidate < dist[g.arc(a).head]) {
                    dist[g.arc(a).head] = candidate;
                    changed = true;
                }
            }
        }
    }
    return dist;
}

/// Checks that a route is a real walk through the graph with the stated cost.
inline void expect_valid_route(const Graph& g, Metric metric, const Route& route, NodeId source,
                               NodeId target) {
    ASSERT_TRUE(route.found());
    ASSERT_FALSE(route.nodes.empty());
    EXPECT_EQ(route.nodes.front(), source);
    EXPECT_EQ(route.nodes.back(), target);
    ASSERT_EQ(route.arcs.size() + 1, route.nodes.size());
    Cost total = 0;
    for (std::size_t i = 0; i < route.arcs.size(); ++i) {
        const ArcId a = route.arcs[i];
        const NodeId from = route.nodes[i];
        ASSERT_GE(a, g.first_arc(from));
        ASSERT_LT(a, g.end_arc(from));
        ASSERT_EQ(g.arc(a).head, route.nodes[i + 1]);
        total += g.arc(a).weight(metric);
    }
    EXPECT_EQ(total, route.cost);
}

/// A small random directed multigraph, including self-loops, parallel arcs and
/// (usually) disconnected parts.
///
/// geometric == false: tiny random weights, so zero-weight arcs and ties abound.
/// geometric == true: weights at least proportional to straight-line distance, so
/// the A* bound is non-zero and actually steers the search.
inline Graph random_graph(std::uint64_t seed, bool geometric) {
    Random random(seed);
    const std::size_t n = 1 + random.below(30);
    const std::size_t m = random.below(3 * n + 1);
    std::vector<Coordinate> coordinates(n);
    for (Coordinate& c : coordinates) {
        c = {static_cast<std::int32_t>(200'000'000 + random.below(1'000'000)),
             static_cast<std::int32_t>(750'000'000 + random.below(1'000'000))};
    }
    std::vector<InputArc> arcs;
    for (std::size_t i = 0; i < m; ++i) {
        const auto from = static_cast<NodeId>(random.below(n));
        const auto to = static_cast<NodeId>(random.below(n));
        Weight time = static_cast<Weight>(random.below(6));
        Weight length = static_cast<Weight>(random.below(6));
        if (geometric) {
            // One unit of coordinate is about 1 cm, so this is roughly metres.
            const auto span = [](std::int32_t a, std::int32_t b) {
                return static_cast<Weight>(a > b ? a - b : b - a);
            };
            const Weight base = (span(coordinates[from].lat_e7, coordinates[to].lat_e7) +
                                 span(coordinates[from].lon_e7, coordinates[to].lon_e7)) /
                                    50 + 1;
            time = base + static_cast<Weight>(random.below(base));
            length = base + static_cast<Weight>(random.below(base));
        }
        arcs.push_back({from, to, time, length, static_cast<RoadId>(i)});
    }
    return Graph::from_arcs(n, arcs, coordinates);
}

}  // namespace router::test

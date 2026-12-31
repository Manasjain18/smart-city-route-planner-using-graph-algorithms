// Every algorithm must return the reference solver's cost on every query.

#include <array>
#include <vector>

#include "router/engine.hpp"
#include "router/straight_line.hpp"
#include "support.hpp"

namespace router {
namespace {

using test::bellman_ford;
using test::expect_valid_route;
using test::random_graph;

constexpr std::array kAlgorithms{Algorithm::dijkstra, Algorithm::astar, Algorithm::alt};
constexpr std::array kMetrics{Metric::time, Metric::distance};

RoutingEngine with_landmarks(Graph g, std::size_t count) {
    std::vector<LandmarkTable> tables;
    for (const Metric m : kMetrics) {
        const auto chosen = select_landmarks_farthest(g, m, count);
        if (!chosen.empty()) tables.push_back(build_landmarks(g, m, chosen));
    }
    RoutingEngine engine(std::move(g));
    for (LandmarkTable& t : tables) engine.set_landmarks(std::move(t));
    return engine;
}

void check_all_pairs(bool geometric) {
    SearchWorkspace ws;
    std::size_t queries = 0;
    std::size_t unreachable = 0;
    std::size_t informed_graphs = 0;
    for (std::uint64_t seed = 1; seed <= 400; ++seed) {
        SCOPED_TRACE(seed);
        const RoutingEngine engine = with_landmarks(random_graph(seed, geometric), 1 + seed % 4);
        const Graph& g = engine.graph();
        informed_graphs += straight_line_scale(g, Metric::time) > 0;
        for (const Metric m : kMetrics) {
            if (engine.landmarks(m) == nullptr) continue;  // a graph with no arcs
            for (NodeId s = 0; s < g.node_count(); ++s) {
                const auto exact = bellman_ford(g, m, s);
                for (NodeId t = 0; t < g.node_count(); ++t) {
                    for (const Algorithm a : kAlgorithms) {
                        SCOPED_TRACE(to_string(a));
                        const Route r = engine.route(s, t, m, a, ws);
                        ASSERT_EQ(r.cost, exact[t]) << s << " -> " << t;
                        if (r.found()) expect_valid_route(g, m, r, s, t);
                        ++queries;
                        unreachable += !r.found();
                    }
                }
            }
        }
    }
    EXPECT_GT(queries, 100'000U);
    EXPECT_GT(unreachable, 1000U);
    if (geometric) {
        EXPECT_GT(informed_graphs, 300U) << "A* was mostly unguided";
    }
}

TEST(Differential, RandomGraphsWithTiesAndZeroWeights) { check_all_pairs(false); }

TEST(Differential, RandomGraphsWithGeometricWeights) { check_all_pairs(true); }

TEST(Differential, SyntheticRoadGridAndGuidedSearchesSettleLess) {
    GridOptions options;
    options.width = 60;
    options.height = 60;
    const RoutingEngine engine = with_landmarks(make_grid_graph(options), 4);
    const auto n = engine.graph().node_count();
    Random random(99);
    SearchWorkspace ws;
    for (const Metric m : kMetrics) {
        std::array<std::size_t, 3> settled{};
        for (int q = 0; q < 200; ++q) {
            const auto s = static_cast<NodeId>(random.below(n));
            const auto t = static_cast<NodeId>(random.below(n));
            const Route base = engine.route(s, t, m, Algorithm::dijkstra, ws);
            settled[0] += base.stats.settled;
            for (const std::size_t i : {std::size_t{1}, std::size_t{2}}) {
                const Route r = engine.route(s, t, m, kAlgorithms[i], ws);
                ASSERT_EQ(r.cost, base.cost) << s << " -> " << t;
                settled[i] += r.stats.settled;
            }
        }
        EXPECT_LT(settled[1], settled[0]) << "A* bound had no effect";
        EXPECT_LT(settled[2], settled[0]) << "ALT bound had no effect";
    }
}

}  // namespace
}  // namespace router

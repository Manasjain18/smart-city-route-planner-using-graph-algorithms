#include <algorithm>
#include <numeric>
#include <set>
#include <vector>

#include "router/graph_ops.hpp"
#include "support.hpp"

namespace router {
namespace {

using test::bellman_ford;
using test::random_graph;

TEST(StrongComponents, MatchMutualReachabilityOnRandomGraphs) {
    for (std::uint64_t seed = 1; seed <= 500; ++seed) {
        SCOPED_TRACE(seed);
        const Graph g = random_graph(seed, false);
        std::vector<std::vector<Cost>> reach;
        for (NodeId v = 0; v < g.node_count(); ++v) {
            reach.push_back(bellman_ford(g, Metric::time, v));
        }
        std::set<std::set<NodeId>> expected;
        for (NodeId v = 0; v < g.node_count(); ++v) {
            std::set<NodeId> component;
            for (NodeId w = 0; w < g.node_count(); ++w) {
                if (reach[v][w] != kUnreachable && reach[w][v] != kUnreachable) {
                    component.insert(w);
                }
            }
            expected.insert(component);
        }
        const std::size_t largest =
            std::max_element(expected.begin(), expected.end(), [](const auto& a, const auto& b) {
                return a.size() < b.size();
            })->size();

        const StrongComponents found = strong_components(g);
        EXPECT_EQ(found.count, expected.size());
        EXPECT_EQ(found.largest.size(), largest);
        EXPECT_TRUE(
            expected.contains(std::set<NodeId>(found.largest.begin(), found.largest.end())));
    }
}

TEST(StrongComponents, LongChainDoesNotOverflowTheStack) {
    constexpr NodeId n = 1'000'000;
    std::vector<InputArc> arcs;
    for (NodeId v = 0; v < n; ++v) arcs.push_back({v, (v + 1) % n, 1, 1, v});
    const StrongComponents found = strong_components(Graph::from_arcs(n, arcs));
    EXPECT_EQ(found.count, 1U);
    EXPECT_EQ(found.largest.size(), n);
}

TEST(InducedSubgraph, PermutationKeepsEveryDistance) {
    for (std::uint64_t seed = 1; seed <= 100; ++seed) {
        SCOPED_TRACE(seed);
        const Graph g = random_graph(seed, true);
        std::vector<NodeId> order = spatial_order(g);
        const Graph moved = induced_subgraph(g, order);
        ASSERT_EQ(moved.node_count(), g.node_count());
        ASSERT_EQ(moved.arc_count(), g.arc_count());
        for (NodeId i = 0; i < order.size(); ++i) {
            EXPECT_EQ(moved.coordinates()[i], g.coordinates()[order[i]]);
            const auto before = bellman_ford(g, Metric::time, order[i]);
            const auto after = bellman_ford(moved, Metric::time, i);
            for (NodeId j = 0; j < order.size(); ++j) ASSERT_EQ(after[j], before[order[j]]);
        }
        std::sort(order.begin(), order.end());
        std::vector<NodeId> all(g.node_count());
        std::iota(all.begin(), all.end(), NodeId{0});
        EXPECT_EQ(order, all) << "not a permutation";
    }
}

TEST(InducedSubgraph, DropsArcsLeavingTheSetAndRejectsBadLists) {
    const std::vector<InputArc> arcs{{0, 1, 1, 1, 0}, {1, 2, 1, 1, 1}, {2, 0, 1, 1, 2}};
    const Graph g = Graph::from_arcs(3, arcs);
    const std::vector<NodeId> keep{2, 0};
    const Graph sub = induced_subgraph(g, keep);
    ASSERT_EQ(sub.arc_count(), 1U);
    EXPECT_EQ(sub.arc(sub.first_arc(0)), (Arc{1, 1, 1, 2}));
    const std::vector<NodeId> twice{0, 0};
    const std::vector<NodeId> unknown{3};
    EXPECT_THROW(static_cast<void>(induced_subgraph(g, twice)), GraphError);
    EXPECT_THROW(static_cast<void>(induced_subgraph(g, unknown)), GraphError);
    EXPECT_THROW(static_cast<void>(spatial_order(g)), GraphError);
}

}  // namespace
}  // namespace router

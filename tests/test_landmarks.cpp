#include <algorithm>
#include <set>
#include <stdexcept>
#include <vector>

#include "router/engine.hpp"
#include "router/landmarks.hpp"
#include "support.hpp"

namespace router {
namespace {

using test::bellman_ford;
using test::random_graph;

TEST(Landmarks, TableHoldsDistancesBothWays) {
    const std::vector<InputArc> arcs{{0, 1, 3, 3, 0}, {1, 2, 4, 4, 1}};
    const Graph g = Graph::from_arcs(3, arcs);
    const std::vector<NodeId> at{1};
    const LandmarkTable t = build_landmarks(g, Metric::time, at);
    EXPECT_EQ(std::vector<std::uint32_t>(t.from_landmark().begin(), t.from_landmark().end()),
              (std::vector<std::uint32_t>{kNoLandmarkPath, 0, 4}));
    EXPECT_EQ(std::vector<std::uint32_t>(t.to_landmark().begin(), t.to_landmark().end()),
              (std::vector<std::uint32_t>{3, 0, kNoLandmarkPath}));
}

// The properties ALT's correctness rests on, checked against the reference solver
// for every landmark set size, target, node and arc.
TEST(Landmarks, BoundIsAdmissibleConsistentAndHonestAboutUnreachability) {
    std::size_t infinite_bounds = 0;
    std::size_t positive_bounds = 0;
    for (std::uint64_t seed = 1; seed <= 300; ++seed) {
        SCOPED_TRACE(seed);
        const Graph g = random_graph(seed, seed % 2 == 0);
        const auto chosen = select_landmarks_farthest(g, Metric::time, 1 + seed % 5);
        if (chosen.empty()) continue;
        const LandmarkTable table = build_landmarks(g, Metric::time, chosen);

        std::vector<std::vector<Cost>> exact;
        for (NodeId v = 0; v < g.node_count(); ++v) {
            exact.push_back(bellman_ford(g, Metric::time, v));
        }
        for (NodeId t = 0; t < g.node_count(); ++t) {
            const LandmarkBound h(table, t);
            EXPECT_EQ(h(t), 0U);
            for (NodeId u = 0; u < g.node_count(); ++u) {
                const Cost hu = h(u);
                if (hu == kUnreachable) {
                    ++infinite_bounds;
                    ASSERT_EQ(exact[u][t], kUnreachable) << u << " can in fact reach " << t;
                } else {
                    positive_bounds += hu > 0;
                    ASSERT_LE(hu, exact[u][t]) << "overestimate from " << u << " to " << t;
                }
                for (ArcId a = g.first_arc(u); a != g.end_arc(u); ++a) {
                    const Cost hv = h(g.arc(a).head);
                    if (hv == kUnreachable) continue;  // infinity bounds anything
                    ASSERT_NE(hu, kUnreachable);
                    ASSERT_LE(hu, g.arc(a).time_ms + hv) << "inconsistent on arc " << a;
                }
            }
        }
    }
    // Guard against the test passing because the bound never did anything.
    EXPECT_GT(infinite_bounds, 100U);
    EXPECT_GT(positive_bounds, 1000U);
}

TEST(Landmarks, FarthestSelectionIsDeterministicDistinctAndCoversComponents) {
    // Two separate two-way pairs: {0,1} and {2,3}. Node 4 has no arcs.
    const std::vector<InputArc> arcs{
        {0, 1, 5, 5, 0}, {1, 0, 5, 5, 0}, {2, 3, 5, 5, 1}, {3, 2, 5, 5, 1}};
    const Graph g = Graph::from_arcs(5, arcs);
    const auto two = select_landmarks_farthest(g, Metric::time, 2);
    ASSERT_EQ(two.size(), 2U);
    EXPECT_NE(two[0] / 2, two[1] / 2) << "both landmarks in one component";
    EXPECT_EQ(two, select_landmarks_farthest(g, Metric::time, 2));

    const auto all = select_landmarks_farthest(g, Metric::time, 10);
    EXPECT_EQ(std::set<NodeId>(all.begin(), all.end()), (std::set<NodeId>{0, 1, 2, 3}));
    EXPECT_EQ(all.size(), 4U);
    EXPECT_TRUE(select_landmarks_farthest(g, Metric::time, 0).empty());
    EXPECT_TRUE(select_landmarks_farthest(Graph::from_arcs(3, {}), Metric::time, 2).empty());
}

TEST(Landmarks, RejectsDistancesThatDoNotFit) {
    constexpr Weight big = 4'000'000'000U;
    const std::vector<InputArc> arcs{{0, 1, big, 1, 0}, {1, 2, big, 1, 1}};
    const Graph g = Graph::from_arcs(3, arcs);
    const std::vector<NodeId> at{0};
    EXPECT_THROW(static_cast<void>(build_landmarks(g, Metric::time, at)), GraphError);
    EXPECT_NO_THROW(static_cast<void>(build_landmarks(g, Metric::distance, at)));
}

TEST(Landmarks, RejectsBadSelections) {
    const Graph g = Graph::from_arcs(2, {});
    const std::vector<NodeId> outside{2};
    EXPECT_THROW(static_cast<void>(build_landmarks(g, Metric::time, outside)), std::out_of_range);
    EXPECT_THROW(static_cast<void>(build_landmarks(g, Metric::time, {})), GraphError);
}

TEST(Landmarks, EngineRefusesATableFromAnotherGraph) {
    const std::vector<InputArc> before{{0, 1, 5, 5, 0}};
    const std::vector<InputArc> after{{0, 1, 2, 5, 0}};  // same shape, faster road
    const std::vector<NodeId> at{0};
    RoutingEngine engine(Graph::from_arcs(2, after));
    EXPECT_THROW(
        engine.set_landmarks(build_landmarks(Graph::from_arcs(2, before), Metric::time, at)),
        GraphError);
    EXPECT_THROW(engine.set_landmarks(LandmarkTable{}), GraphError);
    EXPECT_EQ(engine.landmarks(Metric::time), nullptr);
}

}  // namespace
}  // namespace router

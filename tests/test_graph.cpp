#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

#include "router/geo.hpp"
#include "router/graph.hpp"
#include "router/synthetic.hpp"

namespace router {
namespace {

TEST(Graph, StoresArcsByTailKeepingInputOrder) {
    const std::vector<InputArc> arcs{{2, 0, 1, 1, 0}, {0, 1, 2, 2, 1}, {0, 2, 3, 3, 2}};
    const Graph g = Graph::from_arcs(3, arcs);
    ASSERT_EQ(g.node_count(), 3U);
    ASSERT_EQ(g.arc_count(), 3U);
    EXPECT_EQ(g.end_arc(0) - g.first_arc(0), 2U);
    EXPECT_EQ(g.end_arc(1) - g.first_arc(1), 0U);
    EXPECT_EQ(g.arc(g.first_arc(0)).head, 1U);
    EXPECT_EQ(g.arc(g.first_arc(0) + 1).head, 2U);
    EXPECT_EQ(g.arc(g.first_arc(2)).head, 0U);
}

TEST(Graph, EmptyGraphIsValid) {
    const Graph g = Graph::from_arcs(0, {});
    EXPECT_EQ(g.node_count(), 0U);
    EXPECT_EQ(Graph{}.node_count(), 0U);
}

TEST(Graph, RejectsBadInput) {
    const std::vector<InputArc> bad_head{{0, 2, 1, 1, 0}};
    const std::vector<InputArc> bad_tail{{2, 0, 1, 1, 0}};
    EXPECT_THROW(Graph::from_arcs(2, bad_head), GraphError);
    EXPECT_THROW(Graph::from_arcs(2, bad_tail), GraphError);
    EXPECT_THROW(Graph::from_arcs(2, {}, {Coordinate{}}), GraphError);
    EXPECT_THROW(Graph::from_arcs(1, {}, {Coordinate{910'000'000, 0}}), GraphError);
}

TEST(Graph, FromCsrValidatesEveryInvariant) {
    EXPECT_NO_THROW(Graph::from_csr({0, 1, 1}, {Arc{1, 5, 5, 0}}));
    EXPECT_THROW(Graph::from_csr({}, {}), GraphError);
    EXPECT_THROW(Graph::from_csr({1, 1}, {Arc{0, 1, 1, 0}}), GraphError);   // starts past 0
    EXPECT_THROW(Graph::from_csr({0, 0}, {Arc{0, 1, 1, 0}}), GraphError);   // ends early
    EXPECT_THROW(Graph::from_csr({0, 2, 1}, {Arc{0, 1, 1, 0}}), GraphError);  // decreases
    EXPECT_THROW(Graph::from_csr({0, 1}, {Arc{1, 1, 1, 0}}), GraphError);   // head outside
}

TEST(Graph, ReversedFlipsEveryArc) {
    const std::vector<InputArc> arcs{{0, 1, 7, 8, 3}, {1, 1, 1, 1, 4}};
    const Graph back = Graph::from_arcs(2, arcs).reversed();
    ASSERT_EQ(back.arc_count(), 2U);
    EXPECT_EQ(back.end_arc(0) - back.first_arc(0), 0U);
    EXPECT_EQ(back.arc(back.first_arc(1)), (Arc{0, 7, 8, 3}));
}

TEST(Graph, FingerprintChangesWithWeights) {
    const std::vector<InputArc> a{{0, 1, 5, 5, 0}};
    const std::vector<InputArc> b{{0, 1, 6, 5, 0}};
    EXPECT_EQ(Graph::from_arcs(2, a).fingerprint(), Graph::from_arcs(2, a).fingerprint());
    EXPECT_NE(Graph::from_arcs(2, a).fingerprint(), Graph::from_arcs(2, b).fingerprint());
}

TEST(Geo, GreatCircleMatchesKnownDistances) {
    const Coordinate origin{0, 0};
    const Coordinate one_degree_east{0, 10'000'000};
    EXPECT_NEAR(great_circle_m(origin, one_degree_east), 111'195.0, 1.0);
    EXPECT_DOUBLE_EQ(great_circle_m(origin, origin), 0.0);
}

TEST(Synthetic, SameSeedGivesSameGraph) {
    GridOptions options;
    options.width = 20;
    options.height = 15;
    const Graph a = make_grid_graph(options);
    const Graph b = make_grid_graph(options);
    EXPECT_EQ(a.node_count(), 300U);
    EXPECT_EQ(a.fingerprint(), b.fingerprint());
    options.seed = 2;
    EXPECT_NE(a.fingerprint(), make_grid_graph(options).fingerprint());
    options.width = 0;
    EXPECT_THROW(static_cast<void>(make_grid_graph(options)), GraphError);
}

}  // namespace
}  // namespace router

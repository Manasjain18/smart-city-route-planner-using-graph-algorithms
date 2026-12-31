// Hand-made graphs with answers worked out on paper.

#include <stdexcept>
#include <vector>

#include "router/engine.hpp"
#include "support.hpp"

namespace router {
namespace {

using test::expect_valid_route;

// 0 -10-> 1 -10-> 2 -10-> 3, a slow direct arc 0 -100-> 3, and node 4 alone.
Graph chain() {
    const std::vector<InputArc> arcs{
        {0, 1, 10, 100, 0}, {1, 2, 10, 100, 1}, {2, 3, 10, 100, 2}, {0, 3, 100, 50, 3}};
    return Graph::from_arcs(5, arcs);
}

TEST(Dijkstra, FindsKnownShortestPath) {
    const Graph g = chain();
    SearchWorkspace ws;
    const Route r = dijkstra(g, Metric::time, 0, 3, ws);
    EXPECT_EQ(r.cost, 30U);
    EXPECT_EQ(r.nodes, (std::vector<NodeId>{0, 1, 2, 3}));
    expect_valid_route(g, Metric::time, r, 0, 3);
}

TEST(Dijkstra, MetricChoosesTheWeight) {
    const Graph g = chain();
    SearchWorkspace ws;
    const Route r = dijkstra(g, Metric::distance, 0, 3, ws);
    EXPECT_EQ(r.cost, 50U);
    EXPECT_EQ(r.nodes, (std::vector<NodeId>{0, 3}));
}

TEST(Dijkstra, ArcsAreOneWay) {
    const Graph g = chain();
    SearchWorkspace ws;
    const Route r = dijkstra(g, Metric::time, 3, 0, ws);
    EXPECT_FALSE(r.found());
    EXPECT_EQ(r.cost, kUnreachable);
    EXPECT_TRUE(r.nodes.empty());
    EXPECT_TRUE(r.arcs.empty());
}

TEST(Dijkstra, DisconnectedTargetIsUnreachable) {
    const Graph g = chain();
    SearchWorkspace ws;
    EXPECT_FALSE(dijkstra(g, Metric::time, 0, 4, ws).found());
    EXPECT_FALSE(dijkstra(g, Metric::time, 4, 0, ws).found());
}

TEST(Dijkstra, SourceEqualsTarget) {
    const Graph g = chain();
    SearchWorkspace ws;
    for (const NodeId v : {0U, 4U}) {
        const Route r = dijkstra(g, Metric::time, v, v, ws);
        EXPECT_EQ(r.cost, 0U);
        EXPECT_EQ(r.nodes, (std::vector<NodeId>{v}));
        EXPECT_TRUE(r.arcs.empty());
    }
}

TEST(Dijkstra, RejectsInvalidNodeIds) {
    const Graph g = chain();
    SearchWorkspace ws;
    EXPECT_THROW(dijkstra(g, Metric::time, 5, 0, ws), std::out_of_range);
    EXPECT_THROW(dijkstra(g, Metric::time, 0, 5, ws), std::out_of_range);
    EXPECT_THROW(dijkstra(g, Metric::time, kNoNode, 0, ws), std::out_of_range);
    EXPECT_THROW(dijkstra(Graph{}, Metric::time, 0, 0, ws), std::out_of_range);
}

TEST(Dijkstra, EqualCostPathsGiveOneRepeatableAnswer) {
    // A diamond with two paths of cost 2.
    const std::vector<InputArc> arcs{
        {0, 1, 1, 1, 0}, {0, 2, 1, 1, 1}, {1, 3, 1, 1, 2}, {2, 3, 1, 1, 3}};
    const Graph g = Graph::from_arcs(4, arcs);
    SearchWorkspace ws;
    const Route first = dijkstra(g, Metric::time, 0, 3, ws);
    EXPECT_EQ(first.cost, 2U);
    expect_valid_route(g, Metric::time, first, 0, 3);
    for (int i = 0; i < 5; ++i) {
        EXPECT_EQ(dijkstra(g, Metric::time, 0, 3, ws).nodes, first.nodes);
    }
}

TEST(Dijkstra, PicksTheCheaperOfParallelArcs) {
    const std::vector<InputArc> arcs{{0, 1, 9, 1, 0}, {0, 1, 4, 2, 1}, {0, 1, 7, 3, 2}};
    const Graph g = Graph::from_arcs(2, arcs);
    SearchWorkspace ws;
    const Route r = dijkstra(g, Metric::time, 0, 1, ws);
    EXPECT_EQ(r.cost, 4U);
    ASSERT_EQ(r.arcs.size(), 1U);
    EXPECT_EQ(g.arc(r.arcs[0]).road, 1U);  // the path names which parallel road
}

TEST(Dijkstra, HandlesZeroWeightArcsAndCycles) {
    const std::vector<InputArc> arcs{
        {0, 0, 0, 0, 0}, {0, 1, 0, 0, 1}, {1, 0, 0, 0, 2}, {1, 2, 0, 0, 3}};
    const Graph g = Graph::from_arcs(3, arcs);
    SearchWorkspace ws;
    const Route r = dijkstra(g, Metric::time, 0, 2, ws);
    EXPECT_EQ(r.cost, 0U);
    expect_valid_route(g, Metric::time, r, 0, 2);
}

TEST(Dijkstra, CostsBeyond32BitsDoNotOverflow) {
    constexpr Weight big = 4'000'000'000U;
    const std::vector<InputArc> arcs{{0, 1, big, big, 0}, {1, 2, big, big, 1}};
    const Graph g = Graph::from_arcs(3, arcs);
    SearchWorkspace ws;
    EXPECT_EQ(dijkstra(g, Metric::time, 0, 2, ws).cost, Cost{8'000'000'000ULL});
}

TEST(Dijkstra, WorkspaceReuseLeavesNoStaleLabels) {
    const Graph g = chain();
    const Graph other = Graph::from_arcs(5, {});  // same size, no arcs
    SearchWorkspace ws;
    EXPECT_TRUE(dijkstra(g, Metric::time, 0, 3, ws).found());
    EXPECT_FALSE(dijkstra(other, Metric::time, 0, 3, ws).found());
    EXPECT_EQ(ws.distance(1), kUnreachable);
    EXPECT_TRUE(dijkstra(g, Metric::time, 1, 3, ws).found());
    EXPECT_EQ(ws.distance(0), kUnreachable);
}

TEST(Dijkstra, UnusedWorkspaceReportsEverythingUnreached) {
    const SearchWorkspace ws;
    EXPECT_EQ(ws.distance(0), kUnreachable);
    EXPECT_EQ(ws.distance(kNoNode), kUnreachable);
}

TEST(Search, AdmissibleButInconsistentBoundStillFindsTheShortestPath) {
    // 0->1 (1), 1->2 (1), 0->2 (5), 2->3 (10). True costs to 3: 12, 11, 10, 0.
    const std::vector<InputArc> arcs{
        {0, 1, 1, 1, 0}, {1, 2, 1, 1, 1}, {0, 2, 5, 5, 2}, {2, 3, 10, 10, 3}};
    const Graph g = Graph::from_arcs(4, arcs);
    // Admissible everywhere, but h(1) = 11 > w(1,2) + h(2) = 1, so node 2 is first
    // settled through the expensive arc and must be improved afterwards.
    const auto bound = [](NodeId v) -> Cost { return v == 1 ? 11 : 0; };
    SearchWorkspace ws;
    const Route r = search(g, Metric::time, 0, 3, bound, ws);
    EXPECT_EQ(r.cost, 12U);
    EXPECT_EQ(r.nodes, (std::vector<NodeId>{0, 1, 2, 3}));
}

TEST(Engine, ReportsMissingDataAndBadIds) {
    const RoutingEngine engine(chain());
    SearchWorkspace ws;
    EXPECT_THROW(static_cast<void>(engine.route(0, 3, Metric::time, Algorithm::astar, ws)),
                 GraphError);
    EXPECT_THROW(static_cast<void>(engine.route(0, 3, Metric::time, Algorithm::alt, ws)),
                 GraphError);
    for (const Algorithm a : {Algorithm::dijkstra, Algorithm::astar, Algorithm::alt}) {
        EXPECT_THROW(static_cast<void>(engine.route(0, 9, Metric::time, a, ws)),
                     std::out_of_range);
    }
    EXPECT_EQ(engine.route(0, 3, Metric::time, Algorithm::dijkstra, ws).cost, 30U);
}

}  // namespace
}  // namespace router

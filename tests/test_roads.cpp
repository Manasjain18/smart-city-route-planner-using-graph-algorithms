// Merging, routing between places partway along roads, and closures, each checked
// against a plain reference on the unmerged or cut-up graph.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <thread>
#include <vector>

#include "router/closures.hpp"
#include "router/engine.hpp"
#include "router/geo.hpp"
#include "router/landmarks.hpp"
#include "router/road_network.hpp"
#include "router/synthetic.hpp"
#include "support.hpp"

namespace router {
namespace {

/// A random road map with long chains: junctions on a small area, each road
/// broken into a run of pieces. Weights follow the distance, so bounds steer.
struct Chains {
    std::vector<Coordinate> points;
    std::vector<RoadInput> roads;
};

Chains random_chains(std::uint64_t seed) {
    Random random(seed);
    Chains out;
    const auto place = [&](std::int32_t lat, std::int32_t lon) {
        out.points.push_back({lat, lon});
        return static_cast<NodeId>(out.points.size() - 1);
    };
    const std::size_t junctions = 2 + random.below(10);
    for (std::size_t i = 0; i < junctions; ++i) {
        place(static_cast<std::int32_t>(200'000'000 + random.below(1'000'000)),
              static_cast<std::int32_t>(750'000'000 + random.below(1'000'000)));
    }
    const std::size_t chains = 1 + random.below(18);
    for (std::size_t c = 0; c < chains; ++c) {
        const auto a = static_cast<NodeId>(random.below(junctions));
        const auto b = static_cast<NodeId>(random.below(junctions));
        const auto direction = random.below(3) == 0 ? Direction::forward : Direction::both;
        const auto kind = static_cast<std::uint32_t>(random.below(2));
        const std::size_t pieces = 1 + random.below(5);
        NodeId at = a;
        for (std::size_t i = 0; i < pieces; ++i) {
            const Coordinate from = out.points[at];
            NodeId next = b;
            if (i + 1 < pieces) {
                next = place(from.lat_e7 + static_cast<std::int32_t>(random.below(40'000)) - 20'000,
                             from.lon_e7 + static_cast<std::int32_t>(random.below(40'000)) - 20'000);
            }
            const auto length =
                static_cast<Weight>(great_circle_m(from, out.points[next]) * 10) + 1;
            RoadInput road{at, next, length * 2 + 1, length, direction, kind, {}};
            // Some pieces are stored against their direction of travel.
            if (random.below(2) == 0) {
                std::swap(road.from, road.to);
                if (direction == Direction::forward) road.direction = Direction::backward;
            }
            out.roads.push_back(road);
            at = next;
        }
    }
    return out;
}

TEST(Merging, KeepsShortestCostsBetweenEveryPairOfKeptNodes) {
    std::size_t removed = 0;
    for (std::uint64_t seed = 1; seed <= 600; ++seed) {
        SCOPED_TRACE(seed);
        const Chains map = random_chains(seed);
        const Network raw = build_network(map.points.size(), map.roads, map.points);
        const MergedRoads merged = merge_pass_through(map.points.size(), map.roads, map.points);
        std::vector<Coordinate> coordinates;
        for (const NodeId v : merged.nodes) coordinates.push_back(map.points[v]);
        const Network small = build_network(merged.nodes.size(), merged.roads, coordinates);
        removed += map.points.size() - merged.nodes.size();

        std::size_t points = 0;
        for (RoadId r = 0; r < small.roads.road_count(); ++r) points += small.roads.shape(r).size();
        ASSERT_EQ(points, map.points.size() - merged.nodes.size());

        for (const Metric metric : {Metric::time, Metric::distance}) {
            for (NodeId s = 0; s < small.graph.node_count(); ++s) {
                const auto before = test::bellman_ford(raw.graph, metric, merged.nodes[s]);
                const auto after = test::bellman_ford(small.graph, metric, s);
                for (NodeId t = 0; t < small.graph.node_count(); ++t) {
                    ASSERT_EQ(after[t], before[merged.nodes[t]]) << s << " to " << t;
                }
            }
        }
    }
    EXPECT_GT(removed, 3000U);
}

TEST(Merging, TurnsAOneWayChainForwardAndKeepsItsShapeInOrder) {
    // 0 <- 1 <- 2 written as two backward pieces, plus junction roads at the ends.
    const std::vector<Coordinate> points{{0, 0}, {0, 10}, {0, 20}, {10, 0}, {10, 20}};
    const std::vector<RoadInput> roads{{0, 1, 5, 5, Direction::backward, 0, {}},
                                       {1, 2, 7, 7, Direction::backward, 0, {}},
                                       {0, 3, 1, 1, Direction::both, 1, {}},
                                       {2, 4, 1, 1, Direction::both, 1, {}}};
    const MergedRoads merged = merge_pass_through(points.size(), roads, points);
    EXPECT_EQ(merged.nodes, (std::vector<NodeId>{0, 2, 3, 4}));
    EXPECT_EQ(merged.kept_for_kind, 0U);  // nodes 0 and 2 stay as junctions of unlike roads
    const auto chain = std::find_if(merged.roads.begin(), merged.roads.end(),
                                    [](const RoadInput& r) { return r.time_ms == 12; });
    ASSERT_NE(chain, merged.roads.end());
    EXPECT_EQ(chain->direction, Direction::forward);
    EXPECT_EQ(merged.nodes[chain->from], 2U);
    EXPECT_EQ(merged.nodes[chain->to], 0U);
    EXPECT_EQ(chain->shape, (std::vector<Coordinate>{points[1]}));
}

TEST(Merging, ReducesARingToOneLoop) {
    const std::vector<Coordinate> points{{0, 0}, {0, 10}, {10, 10}, {10, 0}};
    std::vector<RoadInput> roads;
    for (NodeId v = 0; v < 4; ++v) roads.push_back({v, (v + 1) % 4, 5, 5, Direction::both, 0, {}});
    const MergedRoads merged = merge_pass_through(points.size(), roads, points);
    ASSERT_EQ(merged.nodes, std::vector<NodeId>{0});
    ASSERT_EQ(merged.roads.size(), 1U);
    EXPECT_EQ(merged.roads[0].time_ms, 20U);
    EXPECT_EQ(merged.roads[0].shape.size(), 3U);
}

TEST(Geometry, SimplifyingAndSlicing) {
    const std::vector<Coordinate> line{
        {200'000'000, 750'000'000}, {200'000'010, 750'010'000}, {200'000'000, 750'020'000},
        {200'010'000, 750'030'000}, {200'000'000, 750'040'000}};
    const auto simple = simplify_line(line, 5);
    EXPECT_EQ(simple, (std::vector<Coordinate>{line[0], line[2], line[3], line[4]}));
    EXPECT_EQ(simplify_line(line, 0).size(), line.size());

    const std::vector<Coordinate> straight{line[0], {200'000'000, 750'040'000}};
    const auto middle = slice_line(straight, 0.25, 0.75);
    ASSERT_EQ(middle.size(), 2U);
    EXPECT_EQ(middle[0], (Coordinate{200'000'000, 750'010'000}));
    EXPECT_EQ(middle[1], (Coordinate{200'000'000, 750'030'000}));
    const auto back = slice_line(straight, 0.75, 0.25);
    EXPECT_EQ(back.front(), middle.back());
    EXPECT_EQ(back.back(), middle.front());
}

/// The reference for place-to-place routing: cut each place's road at the place,
/// making it a node, and run Bellman-Ford on the result.
Cost by_cutting(const Network& network, RoadPoint from, RoadPoint to, Metric metric,
                const ClosureSnapshot& closures) {
    const Graph& g = network.graph;
    std::vector<InputArc> arcs;
    const auto n = static_cast<NodeId>(g.node_count());
    const NodeId start = n;
    const NodeId goal = n + 1;
    const auto share = [](Cost whole, double part) {
        return static_cast<Weight>(std::ceil(static_cast<double>(whole) * part - 1e-6));
    };
    for (RoadId r = 0; r < network.roads.road_count(); ++r) {
        const Road& road = network.roads.road(r);
        std::vector<std::pair<double, NodeId>> stops{{0.0, road.from}, {1.0, road.to}};
        if (from.road == r) stops.push_back({from.fraction, start});
        if (to.road == r) stops.push_back({to.fraction, goal});
        std::sort(stops.begin(), stops.end());
        for (const ArcId a : {road.forward, road.backward}) {
            if (a == kNoArc) continue;
            const auto whole = closures.cost(g.arc(a), metric);
            if (!whole) continue;
            for (std::size_t i = 0; i + 1 < stops.size(); ++i) {
                auto tail = stops[i];
                auto head = stops[i + 1];
                if (a == road.backward) std::swap(tail, head);
                const auto weight = share(*whole, std::abs(head.first - tail.first));
                arcs.push_back({tail.second, head.second, weight, weight, r});
            }
        }
    }
    // Two places at one spot are joined, whatever the road allows.
    if (from.road == to.road && from.fraction == to.fraction) arcs.push_back({start, goal, 0, 0, 0});
    const Graph cut = Graph::from_arcs(std::size_t{n} + 2, arcs);
    // A place on a junction is that junction.
    const auto node_of = [&](RoadPoint p, NodeId inside) {
        const Road& road = network.roads.road(p.road);
        if (p.fraction == 0) return road.from;
        if (p.fraction == 1) return road.to;
        return inside;
    };
    return test::bellman_ford(cut, Metric::time, node_of(from, start))[node_of(to, goal)];
}

/// The pieces must join up, respect directions and closures, and add up.
void expect_drivable(const Network& network, const Trip& trip, Metric metric,
                     const ClosureSnapshot& closures) {
    Cost total = 0;
    std::optional<NodeId> at;
    for (const Piece& p : trip.pieces) {
        if (p.from == p.to) continue;
        const Road& road = network.roads.road(p.road);
        const ArcId a = p.to > p.from ? road.forward : road.backward;
        ASSERT_NE(a, kNoArc);
        const auto whole = closures.cost(network.graph.arc(a), metric);
        ASSERT_TRUE(whole);
        total += static_cast<Cost>(
            std::ceil(static_cast<double>(*whole) * std::abs(p.to - p.from) - 1e-6));
        if (at && (p.from == 0 || p.from == 1)) {
            ASSERT_EQ(*at, p.from == 0 ? road.from : road.to);
        }
        at.reset();
        if (p.to == 0 || p.to == 1) at = p.to == 0 ? road.from : road.to;
    }
    EXPECT_EQ(total, trip.cost);
}

Network merged_network(const Chains& map) {
    const MergedRoads merged = merge_pass_through(map.points.size(), map.roads, map.points);
    std::vector<Coordinate> coordinates;
    for (const NodeId v : merged.nodes) coordinates.push_back(map.points[v]);
    return build_network(merged.nodes.size(), merged.roads, coordinates);
}

TEST(Between, MatchesTheCutGraphWithAndWithoutClosures) {
    std::size_t found = 0;
    std::size_t unreachable = 0;
    std::size_t long_loops = 0;
    // Every map twice: as drawn, and merged, which makes long loops and roads
    // with shape.
    for (std::uint64_t run = 2; run < 802; ++run) {
        const std::uint64_t seed = run / 2;
        SCOPED_TRACE(run);
        const Chains map = random_chains(seed);
        const Network network = run % 2 == 0 ? build_network(map.points.size(), map.roads, map.points)
                                             : merged_network(map);
        for (RoadId r = 0; r < network.roads.road_count(); ++r) {
            long_loops += network.roads.road(r).from == network.roads.road(r).to &&
                          !network.roads.shape(r).empty();
        }
        const std::size_t roads = network.roads.road_count();
        RoutingEngine engine(network.graph, network.roads);
        for (const Metric metric : {Metric::time, Metric::distance}) {
            engine.set_landmarks(build_landmarks(
                network.graph, metric, select_landmarks_farthest(network.graph, metric, 3)));
        }

        Random random(seed * 977);
        ClosureStore store(roads);
        if (seed % 2 == 0) {
            std::vector<RoadChange> changes;
            for (std::size_t i = 0; i < 1 + roads / 6; ++i) {
                const auto road = static_cast<RoadId>(random.below(roads));
                const auto factor = static_cast<RoadFactor>(
                    random.below(2) == 0 ? kClosed : kNormal + random.below(500));
                changes.push_back({road, factor});
            }
            store.apply(changes);
        }
        const auto closures = store.current();

        const auto somewhere = [&] {
            const double fractions[] = {0.0, 0.3, 0.5, 0.7, 1.0};
            return RoadPoint{static_cast<RoadId>(random.below(roads)), fractions[random.below(5)]};
        };
        // Keep clear of the one-metre junction tolerance, which the reference has not.
        const auto settled = [&](RoadPoint p) {
            const Road& road = network.roads.road(p.road);
            const ArcId a = road.forward != kNoArc ? road.forward : road.backward;
            if (network.graph.arc(a).length_dm < 100) p.fraction = 0;
            return p;
        };
        SearchWorkspace ws;
        for (int q = 0; q < 20; ++q) {
            const RoadPoint from = settled(somewhere());
            RoadPoint to = somewhere();
            if (q % 4 == 0) to.road = from.road;
            to = settled(to);
            for (const Metric metric : {Metric::time, Metric::distance}) {
                const Cost expected = by_cutting(network, from, to, metric, *closures);
                for (const Algorithm algorithm :
                     {Algorithm::dijkstra, Algorithm::astar, Algorithm::alt}) {
                    const Trip trip =
                        engine.between(from, to, metric, algorithm, ws, closures.get());
                    ASSERT_EQ(trip.cost, expected)
                        << to_string(algorithm) << " " << to_string(metric) << " road "
                        << from.road << "@" << from.fraction << " to " << to.road << "@"
                        << to.fraction;
                    if (trip.found()) expect_drivable(network, trip, metric, *closures);
                }
                expected == kUnreachable ? ++unreachable : ++found;
            }
        }
    }
    EXPECT_GT(found, 10000U);
    EXPECT_GT(unreachable, 500U);
    EXPECT_GT(long_loops, 50U);
}

// Node 0 carries a one-way loop (road 0, 4000 ms). Roads 1 and 2 both join nodes
// 0 and 1: road 1 one-way 0 -> 1 (1000 ms), road 2 two-way (3000 ms).
Network loop_and_pair() {
    const std::vector<Coordinate> points{{200'000'000, 750'000'000}, {200'000'000, 750'100'000}};
    const std::vector<RoadInput> roads{
        {0, 0, 4000, 4000, Direction::forward, 0,
         {{200'100'000, 750'000'000}, {200'100'000, 749'900'000}, {200'000'000, 749'900'000}}},
        {0, 1, 1000, 1000, Direction::forward, 0, {}},
        {0, 1, 3000, 3000, Direction::both, 0, {{199'900'000, 750'050'000}}}};
    return build_network(2, roads, points);
}

struct Case {
    RoadPoint from;
    RoadPoint to;
    Cost cost;
    std::vector<RoadId> roads;  // driven, in order
};

void expect_cases(const Network& network, const std::vector<Case>& cases,
                  const ClosureSnapshot* closures = nullptr) {
    const RoutingEngine engine(network.graph, network.roads);
    SearchWorkspace ws;
    for (std::size_t i = 0; i < cases.size(); ++i) {
        SCOPED_TRACE(i);
        const Case& c = cases[i];
        for (const Algorithm algorithm : {Algorithm::dijkstra, Algorithm::astar}) {
            const Trip trip =
                engine.between(c.from, c.to, Metric::time, algorithm, ws, closures);
            ASSERT_EQ(trip.cost, c.cost);
            std::vector<RoadId> driven;
            if (c.cost != kUnreachable && c.cost != 0) {
                for (const Piece& p : trip.pieces) driven.push_back(p.road);
                EXPECT_EQ(driven, c.roads);
            }
        }
    }
}

TEST(Between, LoopsOneWayAndParallelRoads) {
    expect_cases(loop_and_pair(), {
        // Along the one-way loop, and the long way round when the target is behind.
        {{0, 0.2}, {0, 0.7}, 2000, {0}},
        {{0, 0.7}, {0, 0.2}, 2000, {0, 0}},
        // From the loop to the pair and back.
        {{0, 0.75}, {1, 0.5}, 1500, {0, 1}},
        // Behind you on a one-way road: out by it, back by the two-way road, and
        // round again.
        {{1, 0.8}, {1, 0.3}, 3500, {1, 2, 1}},
        // Either way along the two-way road.
        {{2, 0.9}, {2, 0.6}, 900, {2}},
        {{2, 0.6}, {2, 0.9}, 900, {2}},
        // Node 1 to node 0 cannot use the one-way road.
        {{1, 1.0}, {1, 0.0}, 3000, {2}},
    });
}

TEST(Between, APlaceWithinAMetreOfAJunctionIsTheJunction) {
    // Road 1 is 1000 dm long, so a metre is 0.01 of it. From just inside that, any
    // road at the junction may be taken; from just outside, the one-way road must
    // be followed forwards first.
    expect_cases(loop_and_pair(), {
        {{1, 0.009}, {0, 0.5}, 2000, {0}},
        {{1, 0.02}, {0, 0.5}, 980 + 3000 + 2000, {1, 2, 0}},
        {{1, 0.991}, {2, 1.0}, 0, {}},
    });
}

TEST(Between, ClosuresOnTheStartRoadAndTheOnlyWayBack) {
    const Network network = loop_and_pair();
    ClosureStore store(3);
    store.apply({{2, kClosed}});
    expect_cases(network, {
        // Without road 2 there is no way back from node 1.
        {{1, 0.8}, {1, 0.3}, kUnreachable, {}},
        {{1, 0.3}, {1, 0.8}, 500, {1}},
        // A place at a junction can leave even though its road is closed.
        {{2, 0.0}, {1, 0.5}, 500, {1}},
        // A place partway along a closed road can neither leave nor be reached.
        {{2, 0.5}, {1, 0.5}, kUnreachable, {}},
        {{1, 0.5}, {2, 0.5}, kUnreachable, {}},
    }, store.current().get());
}

TEST(Between, DrawsTheTripAndRefusesBadInput) {
    const std::vector<Coordinate> points{
        {200'000'000, 750'000'000}, {200'000'000, 750'100'000}, {200'000'000, 750'200'000}};
    const std::vector<RoadInput> roads{{0, 1, 1000, 1000, Direction::both, 0, {}},
                                       {1, 2, 1000, 1000, Direction::both, 0, {}}};
    const Network network = build_network(3, roads, points);
    const RoutingEngine engine(network.graph, network.roads);
    SearchWorkspace ws;
    const Trip trip =
        engine.between({0, 0.5}, {1, 0.5}, Metric::time, Algorithm::astar, ws);
    ASSERT_TRUE(trip.found());
    EXPECT_EQ(trip.cost, 1000U);
    EXPECT_EQ(trip.length_dm, 1000U);
    EXPECT_EQ(engine.line(trip), (std::vector<Coordinate>{{200'000'000, 750'050'000},
                                                          points[1],
                                                          {200'000'000, 750'150'000}}));
    const Trip still = engine.between({0, 0.5}, {0, 0.5}, Metric::time, Algorithm::astar, ws);
    EXPECT_EQ(still.cost, 0U);
    EXPECT_EQ(engine.line(still).front(), (Coordinate{200'000'000, 750'050'000}));
    EXPECT_THROW(static_cast<void>(engine.between({2, 0}, {0, 0}, Metric::time,
                                                  Algorithm::dijkstra, ws)),
                 std::out_of_range);
    EXPECT_THROW(static_cast<void>(RoutingEngine(network.graph)
                                       .between({0, 0}, {1, 0}, Metric::time,
                                                Algorithm::dijkstra, ws)),
                 GraphError);
}

TEST(Between, RefusesNonsenseAndDoesNotSearchForTheImpossible) {
    const Network network = loop_and_pair();
    const RoutingEngine engine(network.graph, network.roads);
    SearchWorkspace ws;
    for (const double bad : {std::nan(""), static_cast<double>(INFINITY), -static_cast<double>(INFINITY)}) {
        EXPECT_THROW(static_cast<void>(engine.between({0, bad}, {1, 0.5}, Metric::time,
                                                      Algorithm::dijkstra, ws)),
                     std::invalid_argument);
        EXPECT_THROW(static_cast<void>(engine.between({0, 0.5}, {1, bad}, Metric::time,
                                                      Algorithm::dijkstra, ws)),
                     std::invalid_argument);
    }
    // A destination partway along a closed road has no way in: nothing is searched.
    ClosureStore store(3);
    store.apply({{2, kClosed}});
    const Trip trip = engine.between({1, 0.5}, {2, 0.5}, Metric::time, Algorithm::dijkstra, ws,
                                     store.current().get());
    EXPECT_FALSE(trip.found());
    EXPECT_EQ(trip.stats.settled, 0U);

    // Closures for another graph, or for a graph without roads, are refused.
    const ClosureSnapshot other(7);
    EXPECT_THROW(static_cast<void>(engine.route(0, 1, Metric::time, Algorithm::dijkstra, ws,
                                                &other)),
                 GraphError);
    const RoutingEngine bare(network.graph);
    EXPECT_THROW(static_cast<void>(bare.route(0, 1, Metric::time, Algorithm::dijkstra, ws,
                                              store.current().get())),
                 GraphError);
}

TEST(Between, RefusesClosuresFromAnotherGraphBeforeReadingThem) {
    const Network network = loop_and_pair();
    const RoutingEngine engine(network.graph, network.roads);
    SearchWorkspace ws;
    const auto trip = [&](const ClosureSnapshot& closures) {
        static_cast<void>(engine.between({1, 0.5}, {2, 0.5}, Metric::time, Algorithm::dijkstra,
                                         ws, &closures));
    };
    // Too few roads: pricing the ends of the trip would read past the factors.
    const ClosureSnapshot none(0);
    EXPECT_THROW(trip(none), GraphError);
    // Too many, with the destination's road closed: there would be nothing to
    // search for, and the mismatch would pass unnoticed as "no route".
    ClosureStore bigger(7);
    bigger.apply({{2, kClosed}});
    EXPECT_THROW(trip(*bigger.current()), GraphError);
}

TEST(Closures, ReadersKeepTheirSnapshotWhileWritersReplaceIt) {
    ClosureStore store(100);
    const auto before = store.current();
    store.apply({{3, kClosed}, {7, 250}});
    const auto after = store.current();
    EXPECT_TRUE(before->affected().empty());
    EXPECT_EQ(after->affected(), (std::vector<RoadId>{3, 7}));
    EXPECT_FALSE(after->cost({0, 10, 10, 3}, Metric::time));
    EXPECT_EQ(after->cost({0, 3, 3, 7}, Metric::time), Cost{8});  // rounds up
    EXPECT_EQ(after->cost({0, 3, 3, 7}, Metric::distance), Cost{3});
    store.apply({{3, kNormal}, {7, kNormal}});
    EXPECT_TRUE(store.current()->affected().empty());

    EXPECT_THROW(store.apply({{1, kClosed}, {100, kClosed}}), std::out_of_range);
    EXPECT_THROW(store.apply({{1, 99}}), std::invalid_argument);
    EXPECT_THROW(store.apply({{1, kSlowest + 1}}), std::invalid_argument);
    EXPECT_TRUE(store.current()->affected().empty());  // nothing was half applied

    // Every change closes or restores a pair, so no reader may see just one.
    std::thread writer([&store] {
        for (int i = 0; i < 2000; ++i) {
            const RoadFactor f = i % 2 == 0 ? kClosed : kNormal;
            store.apply({{10, f}, {90, f}});
        }
    });
    for (int i = 0; i < 2000; ++i) {
        const auto snapshot = store.current();
        ASSERT_EQ(snapshot->factor(10), snapshot->factor(90));
    }
    writer.join();
}

}  // namespace
}  // namespace router

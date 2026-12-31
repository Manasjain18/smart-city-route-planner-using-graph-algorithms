// The road index must never miss a nearer road than checking every segment finds.

#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <vector>

#include "router/road_index.hpp"
#include "router/synthetic.hpp"

namespace router {
namespace {

struct Nearest {
    RoadId road;
    double units;  // distance on the flat map
};

constexpr double kRadians = 1e-7 * std::numbers::pi / 180.0;

/// Distance on the flat map from q to the nearest segment of one road.
double brute_force_road(const Network& network, Coordinate q, RoadId r) {
        const double shrink = std::max(0.0, std::cos(q.lat_e7 * kRadians));
        double best = 1e300;
        const auto line = network.roads.line(network.graph, r);
        for (std::size_t i = 0; i + 1 < line.size(); ++i) {
            const double ax = (static_cast<double>(line[i].lon_e7) - q.lon_e7) * shrink;
            const double ay = static_cast<double>(line[i].lat_e7) - q.lat_e7;
            const double dx =
                (static_cast<double>(line[i + 1].lon_e7) - line[i].lon_e7) * shrink;
            const double dy = static_cast<double>(line[i + 1].lat_e7) - line[i].lat_e7;
            const double squared = dx * dx + dy * dy;
            const double t =
                squared > 0 ? std::clamp(-(ax * dx + ay * dy) / squared, 0.0, 1.0) : 0.0;
            best = std::min(best, std::hypot(ax + t * dx, ay + t * dy));
        }
        return best;
}

std::optional<Nearest> brute_force(const Network& network, Coordinate q, double max_metres) {
    const double limit = max_metres / (6'371'008.8 * kRadians);
    std::optional<Nearest> best;
    for (RoadId r = 0; r < network.roads.road_count(); ++r) {
        const double d = brute_force_road(network, q, r);
        if (d <= limit && (!best || d < best->units)) best = Nearest{r, d};
    }
    return best;
}

std::int32_t around(Random& random, std::int64_t centre, std::int64_t spread) {
    return static_cast<std::int32_t>(
        centre - spread +
        static_cast<std::int64_t>(random.below(static_cast<std::uint64_t>(2 * spread + 1))));
}

Network random_network(Random& random, std::int64_t lat, std::int64_t spread) {
    const std::size_t n = 2 + random.below(80);
    std::vector<Coordinate> nodes(n);
    for (Coordinate& c : nodes) c = {around(random, lat, spread), around(random, 750'000'000, spread)};
    std::vector<RoadInput> roads(1 + random.below(300));
    for (RoadInput& r : roads) {
        r.from = static_cast<NodeId>(random.below(n));
        r.to = static_cast<NodeId>(random.below(n));
        r.time_ms = r.length_dm = 100;
        r.shape.resize(random.below(30));  // long roads span several index runs
        for (Coordinate& c : r.shape) {
            c = {around(random, nodes[r.from].lat_e7, spread / 10 + 1),
                 around(random, nodes[r.from].lon_e7, spread / 10 + 1)};
        }
    }
    return build_network(n, roads, nodes);
}

TEST(RoadIndex, AgreesWithBruteForce) {
    std::size_t hits = 0;
    std::size_t misses = 0;
    for (std::uint64_t seed = 1; seed <= 100; ++seed) {
        SCOPED_TRACE(seed);
        Random random(seed);
        const std::int64_t spread = seed % 3 == 0 ? 200 : seed % 3 == 1 ? 2'000'000 : 150'000'000;
        const std::int64_t lat = seed % 5 == 0 ? 600'000'000 : 200'000'000;
        const Network network = random_network(random, lat, spread);
        const RoadIndex index = RoadIndex::build(network.graph, network.roads);
        for (int q = 0; q < 100; ++q) {
            const Coordinate query{around(random, lat, spread + 500'000),
                                   around(random, 750'000'000, spread + 500'000)};
            const double radius = q % 4 == 0 ? 2e7 : q % 4 == 1 ? 50'000 : q % 4 == 2 ? 5000 : 1;
            const auto expected = brute_force(network, query, radius);
            const auto found =
                index.nearest(network.graph, network.roads, query, radius);
            ASSERT_EQ(found.has_value(), expected.has_value()) << "query " << q;
            if (!expected) {
                ++misses;
                continue;
            }
            ++hits;
            // Roads meeting at the nearest point tie, so compare distances: the road
            // found must be as near as the nearest one.
            const RoadIndex::Accept only = [](const void* wanted, RoadId road) {
                return road == *static_cast<const RoadId*>(wanted);
            };
            const auto alone =
                index.nearest(network.graph, network.roads, query, radius, only, &found->road);
            ASSERT_TRUE(alone);
            const auto line = brute_force_road(network, query, found->road);
            ASSERT_NEAR(line, expected->units, 1e-6 * (1 + expected->units)) << "query " << q;
            ASSERT_GE(found->fraction, 0);
            ASSERT_LE(found->fraction, 1);
        }
    }
    EXPECT_GT(hits, 2000U);
    EXPECT_GT(misses, 2000U);
}

TEST(RoadIndex, SnapsPartwayAlongAndSkipsRejectedRoads) {
    // Two parallel roads running east, the second 0.001 degrees further north.
    const std::vector<Coordinate> nodes{{200'000'000, 750'000'000},
                                        {200'000'000, 750'100'000},
                                        {200'010'000, 750'000'000},
                                        {200'010'000, 750'100'000}};
    const std::vector<RoadInput> roads{{0, 1, 100, 100, Direction::both, 0, {}},
                                       {2, 3, 100, 100, Direction::both, 0, {}}};
    const Network network = build_network(4, roads, nodes);
    const RoadIndex index = RoadIndex::build(network.graph, network.roads);
    const Coordinate query{200'002'000, 750'025'000};
    const auto near = index.nearest(network.graph, network.roads, query, 5000);
    ASSERT_TRUE(near);
    EXPECT_EQ(near->road, 0U);
    EXPECT_NEAR(near->fraction, 0.25, 1e-6);
    EXPECT_EQ(near->point, (Coordinate{200'000'000, 750'025'000}));
    EXPECT_NEAR(near->distance_m, 22.2, 0.1);

    const RoadIndex::Accept not_first = [](const void*, RoadId road) { return road != 0; };
    const auto other =
        index.nearest(network.graph, network.roads, query, 5000, not_first, nullptr);
    ASSERT_TRUE(other);
    EXPECT_EQ(other->road, 1U);
    EXPECT_FALSE(index.nearest(network.graph, network.roads, query, 10));
    EXPECT_FALSE(RoadIndex{}.nearest(network.graph, network.roads, query, 10));
}

}  // namespace
}  // namespace router

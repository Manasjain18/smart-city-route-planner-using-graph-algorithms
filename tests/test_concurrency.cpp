// Run under ThreadSanitizer (the tsan preset) to check that sharing is safe.

#include <gtest/gtest.h>

#include <atomic>
#include <thread>
#include <vector>

#include "router/engine.hpp"
#include "router/synthetic.hpp"

namespace router {
namespace {

TEST(Concurrency, ThreadsShareOneEngineWithTheirOwnWorkspaces) {
    GridOptions options;
    options.width = 30;
    options.height = 30;
    Graph graph = make_grid_graph(options);
    const auto chosen = select_landmarks_farthest(graph, Metric::time, 4);
    LandmarkTable table = build_landmarks(graph, Metric::time, chosen);
    RoutingEngine engine(std::move(graph));
    engine.set_landmarks(std::move(table));

    std::atomic<int> mismatches{0};
    const auto worker = [&engine, &mismatches](std::uint64_t seed) {
        Random random(seed);
        SearchWorkspace ws;
        const auto n = engine.graph().node_count();
        for (int q = 0; q < 50; ++q) {
            const auto s = static_cast<NodeId>(random.below(n));
            const auto t = static_cast<NodeId>(random.below(n));
            const Cost base =
                engine.route(s, t, Metric::time, Algorithm::dijkstra, ws).cost;
            for (const Algorithm a : {Algorithm::astar, Algorithm::alt}) {
                if (engine.route(s, t, Metric::time, a, ws).cost != base) ++mismatches;
            }
        }
    };
    std::vector<std::thread> threads;
    for (std::uint64_t i = 0; i < 4; ++i) threads.emplace_back(worker, i + 1);
    for (std::thread& t : threads) t.join();
    EXPECT_EQ(mismatches.load(), 0);
}

}  // namespace
}  // namespace router

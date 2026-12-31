#include "router/validate.hpp"

#include <random>

#include "router/engine.hpp"
#include "router/graph_ops.hpp"

namespace router {

std::optional<std::string> validate_for_serving(const GraphFile& file, std::size_t pairs) {
    const std::size_t n = file.graph.node_count();
    if (n == 0) return "the graph is empty";
    if (strong_components(file.graph).count != 1) {
        return "the graph is not strongly connected";
    }
    RoutingEngine engine(file.graph, file.roads);
    for (const LandmarkTable& table : file.landmarks) engine.set_landmarks(table);

    std::mt19937_64 random(1);
    SearchWorkspace ws;
    for (std::size_t i = 0; i < pairs; ++i) {
        const auto source = static_cast<NodeId>(random() % n);
        const auto target = static_cast<NodeId>(random() % n);
        for (const Metric metric : {Metric::time, Metric::distance}) {
            const Route expected =
                engine.route(source, target, metric, Algorithm::dijkstra, ws);
            const std::string where = "from node " + std::to_string(source) + " to " +
                                      std::to_string(target) + " by " +
                                      std::string(to_string(metric));
            if (!expected.found()) return "no route " + where;
            for (const Algorithm algorithm : {Algorithm::astar, Algorithm::alt}) {
                if (algorithm == Algorithm::astar && !file.graph.has_coordinates()) continue;
                if (algorithm == Algorithm::alt && !engine.landmarks(metric)) continue;
                if (engine.route(source, target, metric, algorithm, ws).cost != expected.cost) {
                    return std::string(to_string(algorithm)) + " disagrees with Dijkstra " + where;
                }
            }
        }
    }
    if (file.roads.empty()) return std::nullopt;

    const auto somewhere = [&] {
        return RoadPoint{static_cast<RoadId>(random() % file.roads.road_count()),
                         static_cast<double>(random() % 1001) / 1000.0};
    };
    for (std::size_t i = 0; i < pairs; ++i) {
        const RoadPoint from = somewhere();
        const RoadPoint to = somewhere();
        for (const Metric metric : {Metric::time, Metric::distance}) {
            const Trip expected = engine.between(from, to, metric, Algorithm::dijkstra, ws);
            const std::string where = "from road " + std::to_string(from.road) + " to road " +
                                      std::to_string(to.road) + " by " +
                                      std::string(to_string(metric));
            if (!expected.found()) return "no route " + where;
            for (const Algorithm algorithm : {Algorithm::astar, Algorithm::alt}) {
                if (algorithm == Algorithm::alt && !engine.landmarks(metric)) continue;
                if (engine.between(from, to, metric, algorithm, ws).cost != expected.cost) {
                    return std::string(to_string(algorithm)) + " disagrees with Dijkstra " + where;
                }
            }
        }
    }
    return std::nullopt;
}

}  // namespace router

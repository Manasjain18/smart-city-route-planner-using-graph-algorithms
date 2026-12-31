#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include "router/closures.hpp"
#include "router/graph.hpp"
#include "router/landmarks.hpp"
#include "router/road_network.hpp"
#include "router/search.hpp"
#include "router/types.hpp"

namespace router {

enum class Algorithm { dijkstra, astar, alt };

[[nodiscard]] std::string_view to_string(Algorithm algorithm) noexcept;
[[nodiscard]] std::string_view to_string(Metric metric) noexcept;

/// A place on a road, possibly partway along it.
struct RoadPoint {
    RoadId road = 0;
    double fraction = 0;  ///< of the road's length, 0 at its from end, 1 at its to end
};

/// Part of one road, driven from fraction `from` to fraction `to`.
struct Piece {
    RoadId road = 0;
    double from = 0;
    double to = 1;
};

/// A route between two places on roads.
struct Trip {
    Cost cost = kUnreachable;   ///< in the requested metric
    std::uint64_t time_ms = 0;  ///< with any slowdowns in force
    std::uint64_t length_dm = 0;
    std::vector<Piece> pieces;  ///< the roads driven, in order
    SearchStats stats;

    [[nodiscard]] bool found() const noexcept { return cost != kUnreachable; }
};

/// A graph plus its preprocessing, ready to answer queries: the single entry point
/// for front ends.
///
/// The query functions are const and change only the caller's workspace, so one
/// engine serves many threads that each bring their own. Closures are passed per
/// query; the engine never changes.
class RoutingEngine {
public:
    /// Roads are needed only for between() and line().
    explicit RoutingEngine(Graph graph, RoadGeometry roads = {});

    /// Installs a table, replacing any for the same metric. Throws GraphError if
    /// it was built for a different graph: stale tables would give wrong routes.
    void set_landmarks(LandmarkTable table);

    [[nodiscard]] const Graph& graph() const noexcept { return graph_; }
    [[nodiscard]] const RoadGeometry& roads() const noexcept { return roads_; }
    [[nodiscard]] const LandmarkTable* landmarks(Metric metric) const noexcept;

    /// Node to node. Throws std::out_of_range for a bad node ID, and GraphError if
    /// the chosen algorithm lacks its data (coordinates for A*, landmarks for ALT).
    [[nodiscard]] Route route(NodeId source, NodeId target, Metric metric, Algorithm algorithm,
                              SearchWorkspace& ws,
                              const ClosureSnapshot* closures = nullptr) const;

    /// Place to place, respecting one-way roads and closures. A point within a
    /// metre of a road's end is that junction. Throws like route(), and
    /// GraphError without road geometry.
    [[nodiscard]] Trip between(RoadPoint from, RoadPoint to, Metric metric, Algorithm algorithm,
                               SearchWorkspace& ws,
                               const ClosureSnapshot* closures = nullptr) const;

    /// The trip's line on the map.
    [[nodiscard]] std::vector<Coordinate> line(const Trip& trip) const;

private:
    Route search_endpoints(std::span<const Endpoint> sources, std::span<const Endpoint> targets,
                           Cost limit, Metric metric, Algorithm algorithm, SearchWorkspace& ws,
                           const ClosureSnapshot* closures) const;

    Graph graph_;
    RoadGeometry roads_;
    std::uint64_t fingerprint_;
    std::array<double, 2> straight_line_scale_;
    std::array<std::optional<LandmarkTable>, 2> landmarks_;
};

}  // namespace router

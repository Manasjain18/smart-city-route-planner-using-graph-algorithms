// Roads: what the graph's arcs stand for on the ground.
//
// A road runs between two graph nodes and has a shape. A two-way road is one road
// with two arcs. Geometry is kept apart from the Graph so that searching touches
// only the compact arc array.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

/// Which way a road may be driven, relative to the order of its points.
enum class Direction { both, forward, backward };

/// A road as supplied to build a network.
struct RoadInput {
    NodeId from = 0;
    NodeId to = 0;
    Weight time_ms = 0;  ///< end to end
    Weight length_dm = 0;
    Direction direction = Direction::both;
    std::uint32_t kind = 0;         ///< merging joins only roads of equal kind
    std::vector<Coordinate> shape;  ///< points strictly between the two ends
};

/// A road as stored.
struct Road {
    NodeId from = 0;
    NodeId to = 0;
    ArcId forward = kNoArc;   ///< arc from -> to, if drivable that way
    ArcId backward = kNoArc;  ///< arc to -> from, if drivable that way
    std::uint32_t first_point = 0;  ///< its shape starts here in the point array
    friend bool operator==(const Road&, const Road&) = default;
};

/// The road table and shapes belonging to one Graph. Immutable; shares ownership
/// of its arrays, like Graph. Empty for a graph that has no geometry.
class RoadGeometry {
public:
    RoadGeometry() = default;
    RoadGeometry(const RoadGeometry&) = default;
    RoadGeometry& operator=(const RoadGeometry&) = default;
    ~RoadGeometry() = default;

    /// Adopts arrays. `roads` has one extra final entry whose first_point is the
    /// number of points. Throws GraphError unless the roads and the graph's arcs
    /// describe each other exactly.
    static RoadGeometry from_vectors(const Graph& graph, std::vector<Road> roads,
                                     std::vector<Coordinate> points);
    static RoadGeometry from_views(const Graph& graph, std::span<const Road> roads,
                                   std::span<const Coordinate> points,
                                   std::shared_ptr<const void> owner);

    [[nodiscard]] bool empty() const noexcept { return roads_.empty(); }
    [[nodiscard]] std::size_t road_count() const noexcept {
        return roads_.empty() ? 0 : roads_.size() - 1;
    }
    [[nodiscard]] const Road& road(RoadId r) const noexcept { return roads_[r]; }
    /// The points between the ends of road r, in from -> to order.
    [[nodiscard]] std::span<const Coordinate> shape(RoadId r) const noexcept {
        return points_.subspan(roads_[r].first_point,
                               roads_[r + 1].first_point - roads_[r].first_point);
    }
    /// The road's whole line: its ends and shape. Ends come from the graph.
    [[nodiscard]] std::vector<Coordinate> line(const Graph& graph, RoadId r) const;

    [[nodiscard]] std::span<const Road> roads() const noexcept { return roads_; }
    [[nodiscard]] std::span<const Coordinate> points() const noexcept { return points_; }
    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        return roads_.size_bytes() + points_.size_bytes();
    }

private:
    std::span<const Road> roads_;
    std::span<const Coordinate> points_;
    std::shared_ptr<const void> owner_;
};

struct Network {
    Graph graph;
    RoadGeometry roads;  ///< empty if built without coordinates
};

/// Builds a graph and its road table. Road i gets road ID i. Arcs leaving a node
/// are ordered by road ID, forward before backward. Coordinates are optional
/// (none, or one per node); without them shapes must be empty.
[[nodiscard]] Network build_network(std::size_t node_count, std::span<const RoadInput> roads,
                                    std::vector<Coordinate> coordinates);

/// Derives the road table from a graph's road IDs: each ID is one arc, or an arc
/// and its reverse with the same weights. IDs must be 0, 1, 2, ... without gaps.
/// Road shapes are empty. Arc order is preserved for graphs built from arcs in
/// road order. Throws GraphError otherwise.
[[nodiscard]] Network network_from_graph(const Graph& graph);

struct MergedRoads {
    std::vector<NodeId> nodes;   ///< old IDs of the nodes kept, increasing
    std::vector<RoadInput> roads;  ///< ends refer to positions in `nodes`
    /// Points that would have been removed but for joining roads of unequal kind.
    std::size_t kept_for_kind = 0;
};

/// Removes pass-through points: a node joined to exactly two different road
/// pieces of equal kind, through which traffic can only continue (both pieces
/// two-way, or one-way in and one-way out). Times and lengths are summed and the
/// removed points become shape, so shortest costs between kept nodes are
/// unchanged. A ring with no junction keeps its lowest node. Merged one-way
/// roads are oriented forward. Loops and parallel roads are preserved.
/// `coordinates` supplies the removed points and may be empty. O(n + m).
/// Throws GraphError if a merged weight does not fit 32 bits.
[[nodiscard]] MergedRoads merge_pass_through(std::size_t node_count,
                                             std::span<const RoadInput> roads,
                                             std::span<const Coordinate> coordinates);

/// The part of a line between two fractions of its length, in that order (so the
/// result runs backwards when from > to). The line needs at least two points.
[[nodiscard]] std::vector<Coordinate> slice_line(std::span<const Coordinate> line, double from,
                                                 double to);

/// Douglas-Peucker: drops points that stay within `tolerance_m` of the simplified
/// line. The first and last points are always kept.
[[nodiscard]] std::vector<Coordinate> simplify_line(std::span<const Coordinate> line,
                                                    double tolerance_m);

}  // namespace router

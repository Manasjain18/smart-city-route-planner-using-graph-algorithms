#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "router/types.hpp"

namespace router {

/// Latitude and longitude in units of 1e-7 degrees, as OpenStreetMap stores them.
struct Coordinate {
    std::int32_t lat_e7 = 0;
    std::int32_t lon_e7 = 0;
    friend bool operator==(const Coordinate&, const Coordinate&) = default;
};

/// Directed arc as stored in the graph.
struct Arc {
    NodeId head = 0;
    Weight time_ms = 0;
    Weight length_dm = 0;
    RoadId road = 0;

    [[nodiscard]] Weight weight(Metric metric) const noexcept {
        return metric == Metric::time ? time_ms : length_dm;
    }
    friend bool operator==(const Arc&, const Arc&) = default;
};

/// Directed arc as supplied to build a graph.
struct InputArc {
    NodeId from = 0;
    NodeId to = 0;
    Weight time_ms = 0;
    Weight length_dm = 0;
    RoadId road = 0;
};

/// Immutable directed multigraph in compressed sparse row (CSR) form.
///
/// The arcs leaving node v are arcs()[first_arc(v) .. end_arc(v)). Parallel arcs
/// and self-loops are allowed. Being immutable, a Graph can be shared by any
/// number of concurrent searches.
///
/// The arrays may live in memory or in a mapped file; the graph shares ownership
/// of whichever holds them, so copying a Graph is cheap.
class Graph {
public:
    Graph() = default;
    // No move operations on purpose: a move would leave the source's views
    // dangling, and copying costs only a reference count.
    Graph(const Graph&) = default;
    Graph& operator=(const Graph&) = default;
    ~Graph() = default;

    /// Builds from an arc list. Arcs with the same tail keep their input order.
    /// Coordinates are optional: pass none, or exactly one per node.
    /// Throws GraphError on an out-of-range node or coordinate.
    static Graph from_arcs(std::size_t node_count, std::span<const InputArc> arcs,
                           std::vector<Coordinate> coordinates = {});

    /// Adopts ready-made CSR arrays, validating every invariant.
    static Graph from_csr(std::vector<ArcId> first_out, std::vector<Arc> arcs,
                          std::vector<Coordinate> coordinates = {});

    /// Uses arrays owned by `owner` without copying them, validating every
    /// invariant exactly as from_csr does.
    static Graph from_views(std::span<const ArcId> first_out, std::span<const Arc> arcs,
                            std::span<const Coordinate> coordinates,
                            std::shared_ptr<const void> owner);

    [[nodiscard]] std::size_t node_count() const noexcept { return first_out_.size() - 1; }
    [[nodiscard]] std::size_t arc_count() const noexcept { return arcs_.size(); }

    // The node and arc accessors do not check bounds: they are on the search's hot path.
    [[nodiscard]] ArcId first_arc(NodeId v) const noexcept { return first_out_[v]; }
    [[nodiscard]] ArcId end_arc(NodeId v) const noexcept { return first_out_[v + 1]; }
    [[nodiscard]] const Arc& arc(ArcId a) const noexcept { return arcs_[a]; }

    [[nodiscard]] std::span<const ArcId> first_out() const noexcept { return first_out_; }
    [[nodiscard]] std::span<const Arc> arcs() const noexcept { return arcs_; }
    [[nodiscard]] bool has_coordinates() const noexcept { return !coordinates_.empty(); }
    [[nodiscard]] std::span<const Coordinate> coordinates() const noexcept { return coordinates_; }

    /// The same arcs pointing the other way. Coordinates are not copied.
    [[nodiscard]] Graph reversed() const;

    /// Hash of the topology and weights. Ties precomputed data to its graph.
    [[nodiscard]] std::uint64_t fingerprint() const noexcept;

    [[nodiscard]] std::size_t memory_bytes() const noexcept;

private:
    static constexpr ArcId kNoOffsets[1]{0};  // the empty graph

    std::span<const ArcId> first_out_{kNoOffsets};
    std::span<const Arc> arcs_;
    std::span<const Coordinate> coordinates_;
    std::shared_ptr<const void> owner_;
};

}  // namespace router

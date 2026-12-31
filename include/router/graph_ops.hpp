#pragma once

#include <cstdint>
#include <span>
#include <vector>

#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

struct StrongComponents {
    std::size_t count = 0;
    std::vector<NodeId> largest;  ///< its nodes in increasing order
};

/// Tarjan's algorithm, iterative so that long roads cannot overflow the stack.
/// O(n + m). Between equally large components the choice is deterministic.
[[nodiscard]] StrongComponents strong_components(const Graph& graph);

/// The listed nodes, renumbered so that new node i is old node nodes[i], with the
/// arcs that run between them. Road IDs are unchanged. A permutation of all nodes
/// reorders the graph. Throws GraphError on a repeated or unknown node.
[[nodiscard]] Graph induced_subgraph(const Graph& graph, std::span<const NodeId> nodes);

/// The graph's nodes sorted along a Hilbert curve, so that places close on the map
/// get close IDs and searches touch nearby memory. Needs coordinates.
[[nodiscard]] std::vector<NodeId> spatial_order(const Graph& graph);

/// Positions of the points sorted the same way.
[[nodiscard]] std::vector<std::uint32_t> spatial_order(std::span<const Coordinate> points);

}  // namespace router

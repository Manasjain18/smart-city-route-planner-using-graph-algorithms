#include "router/graph_ops.hpp"

#include <algorithm>
#include <cstdint>
#include <numeric>
#include <utility>

namespace router {

StrongComponents strong_components(const Graph& graph) {
    const std::size_t n = graph.node_count();
    constexpr NodeId kUnvisited = kNoNode;
    std::vector<NodeId> index(n, kUnvisited);
    std::vector<NodeId> low(n, 0);
    std::vector<bool> open(n, false);  // on the component stack
    std::vector<NodeId> component_stack;
    struct Frame {
        NodeId node;
        ArcId next;
    };
    std::vector<Frame> calls;  // replaces recursion
    NodeId visited = 0;
    StrongComponents result;

    const auto enter = [&](NodeId v) {
        index[v] = low[v] = visited++;
        open[v] = true;
        component_stack.push_back(v);
        calls.push_back({v, graph.first_arc(v)});
    };

    for (NodeId root = 0; root < n; ++root) {
        if (index[root] != kUnvisited) continue;
        enter(root);
        while (!calls.empty()) {
            const NodeId v = calls.back().node;
            if (calls.back().next != graph.end_arc(v)) {
                const NodeId w = graph.arc(calls.back().next++).head;
                if (index[w] == kUnvisited) {
                    enter(w);
                } else if (open[w]) {
                    low[v] = std::min(low[v], index[w]);
                }
                continue;
            }
            calls.pop_back();
            if (!calls.empty()) {
                const NodeId parent = calls.back().node;
                low[parent] = std::min(low[parent], low[v]);
            }
            if (low[v] != index[v]) continue;

            // v is the first node of its component: everything above it belongs.
            ++result.count;
            const auto first =
                std::find(component_stack.rbegin(), component_stack.rend(), v).base() - 1;
            const auto size = static_cast<std::size_t>(component_stack.end() - first);
            for (auto it = first; it != component_stack.end(); ++it) open[*it] = false;
            if (size > result.largest.size()) result.largest.assign(first, component_stack.end());
            component_stack.erase(first, component_stack.end());
        }
    }
    std::sort(result.largest.begin(), result.largest.end());
    return result;
}

Graph induced_subgraph(const Graph& graph, std::span<const NodeId> nodes) {
    std::vector<NodeId> renamed(graph.node_count(), kNoNode);
    for (std::size_t i = 0; i < nodes.size(); ++i) {
        const NodeId old = nodes[i];
        if (old >= graph.node_count() || renamed[old] != kNoNode) {
            throw GraphError("subgraph node list has an unknown or repeated node");
        }
        renamed[old] = static_cast<NodeId>(i);
    }

    std::vector<InputArc> arcs;
    std::vector<Coordinate> coordinates;
    for (const NodeId old : nodes) {
        for (ArcId a = graph.first_arc(old); a != graph.end_arc(old); ++a) {
            const Arc& e = graph.arc(a);
            if (renamed[e.head] == kNoNode) continue;
            arcs.push_back({renamed[old], renamed[e.head], e.time_ms, e.length_dm, e.road});
        }
        if (graph.has_coordinates()) coordinates.push_back(graph.coordinates()[old]);
    }
    return Graph::from_arcs(nodes.size(), arcs, std::move(coordinates));
}

namespace {

/// Position of (x, y) along the Hilbert curve filling a 65536 x 65536 square.
std::uint64_t hilbert_index(std::uint32_t x, std::uint32_t y) noexcept {
    constexpr std::uint32_t kSide = 1U << 16;
    std::uint64_t d = 0;
    for (std::uint32_t s = kSide / 2; s > 0; s /= 2) {
        const std::uint32_t rx = (x & s) ? 1 : 0;
        const std::uint32_t ry = (y & s) ? 1 : 0;
        d += std::uint64_t{s} * s * ((3 * rx) ^ ry);
        if (ry == 0) {  // rotate the quadrant so the curve stays continuous
            if (rx == 1) {
                x = kSide - 1 - x;
                y = kSide - 1 - y;
            }
            std::swap(x, y);
        }
    }
    return d;
}

}  // namespace

std::vector<std::uint32_t> spatial_order(std::span<const Coordinate> points) {
    std::vector<std::uint64_t> key(points.size());
    for (std::size_t i = 0; i < points.size(); ++i) {
        const Coordinate c = points[i];
        // The whole globe scaled to the square: a cell is a few hundred metres.
        const auto x = static_cast<std::uint32_t>((std::int64_t{c.lon_e7} + 1'800'000'000) *
                                                  65535 / 3'600'000'000);
        const auto y = static_cast<std::uint32_t>((std::int64_t{c.lat_e7} + 900'000'000) *
                                                  65535 / 1'800'000'000);
        key[i] = hilbert_index(x, y);
    }
    std::vector<std::uint32_t> order(points.size());
    std::iota(order.begin(), order.end(), std::uint32_t{0});
    std::stable_sort(order.begin(), order.end(),
                     [&key](std::uint32_t a, std::uint32_t b) { return key[a] < key[b]; });
    return order;
}

std::vector<NodeId> spatial_order(const Graph& graph) {
    if (graph.node_count() != 0 && !graph.has_coordinates()) {
        throw GraphError("spatial ordering needs coordinates");
    }
    return spatial_order(graph.coordinates());
}

}  // namespace router

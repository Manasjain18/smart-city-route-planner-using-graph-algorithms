#include "router/graph.hpp"

#include <string>
#include <utility>

namespace router {
namespace {

void check_size(std::size_t nodes, std::size_t arcs) {
    if (nodes >= kNoNode) throw GraphError("too many nodes for 32-bit IDs");
    if (arcs >= kNoArc) throw GraphError("too many arcs for 32-bit IDs");
}

void check_coordinates(std::size_t node_count, std::span<const Coordinate> coordinates) {
    if (coordinates.empty()) return;
    if (coordinates.size() != node_count) {
        throw GraphError("coordinate count does not match node count");
    }
    for (const Coordinate& c : coordinates) {
        if (c.lat_e7 < -900'000'000 || c.lat_e7 > 900'000'000 ||
            c.lon_e7 < -1'800'000'000 || c.lon_e7 > 1'800'000'000) {
            throw GraphError("coordinate out of range");
        }
    }
}

}  // namespace

Graph Graph::from_arcs(std::size_t node_count, std::span<const InputArc> arcs,
                       std::vector<Coordinate> coordinates) {
    check_size(node_count, arcs.size());
    check_coordinates(node_count, coordinates);

    // Counting sort by tail node: O(n + m), and stable.
    std::vector<ArcId> first_out(node_count + 1, 0);
    for (const InputArc& a : arcs) {
        if (a.from >= node_count || a.to >= node_count) {
            throw GraphError("arc " + std::to_string(a.from) + " -> " + std::to_string(a.to) +
                             " refers to a node outside the graph");
        }
        ++first_out[a.from + 1];
    }
    for (std::size_t v = 0; v < node_count; ++v) first_out[v + 1] += first_out[v];

    std::vector<ArcId> next(first_out.begin(), first_out.end() - 1);
    std::vector<Arc> sorted(arcs.size());
    for (const InputArc& a : arcs) {
        sorted[next[a.from]++] = Arc{a.to, a.time_ms, a.length_dm, a.road};
    }

    return from_csr(std::move(first_out), std::move(sorted), std::move(coordinates));
}

Graph Graph::from_csr(std::vector<ArcId> first_out, std::vector<Arc> arcs,
                      std::vector<Coordinate> coordinates) {
    struct Arrays {
        std::vector<ArcId> first_out;
        std::vector<Arc> arcs;
        std::vector<Coordinate> coordinates;
    };
    const auto owned = std::make_shared<const Arrays>(
        Arrays{std::move(first_out), std::move(arcs), std::move(coordinates)});
    return from_views(owned->first_out, owned->arcs, owned->coordinates, owned);
}

Graph Graph::from_views(std::span<const ArcId> first_out, std::span<const Arc> arcs,
                        std::span<const Coordinate> coordinates,
                        std::shared_ptr<const void> owner) {
    if (first_out.empty()) throw GraphError("node offset array is empty");
    const std::size_t node_count = first_out.size() - 1;
    check_size(node_count, arcs.size());
    check_coordinates(node_count, coordinates);
    if (first_out.front() != 0 || first_out.back() != arcs.size()) {
        throw GraphError("node offsets do not span the arc array");
    }
    for (std::size_t v = 0; v < node_count; ++v) {
        if (first_out[v] > first_out[v + 1]) throw GraphError("node offsets decrease");
    }
    for (const Arc& a : arcs) {
        if (a.head >= node_count) throw GraphError("arc head outside the graph");
    }

    Graph graph;
    graph.first_out_ = first_out;
    graph.arcs_ = arcs;
    graph.coordinates_ = coordinates;
    graph.owner_ = std::move(owner);
    return graph;
}

Graph Graph::reversed() const {
    std::vector<InputArc> back;
    back.reserve(arc_count());
    for (NodeId v = 0; v < node_count(); ++v) {
        for (ArcId a = first_arc(v); a != end_arc(v); ++a) {
            const Arc& e = arcs_[a];
            back.push_back({e.head, v, e.time_ms, e.length_dm, e.road});
        }
    }
    return from_arcs(node_count(), back);
}

std::uint64_t Graph::fingerprint() const noexcept {
    // FNV-1a over whole words. Detects mix-ups, not deliberate tampering.
    std::uint64_t hash = 1469598103934665603ULL;
    const auto mix = [&hash](std::uint64_t value) {
        hash = (hash ^ value) * 1099511628211ULL;
    };
    mix(node_count());
    for (const ArcId offset : first_out_) mix(offset);
    for (const Arc& a : arcs_) {
        mix((std::uint64_t{a.head} << 32) | a.time_ms);
        mix((std::uint64_t{a.length_dm} << 32) | a.road);
    }
    return hash;
}

std::size_t Graph::memory_bytes() const noexcept {
    return first_out_.size() * sizeof(ArcId) + arcs_.size() * sizeof(Arc) +
           coordinates_.size() * sizeof(Coordinate);
}

}  // namespace router

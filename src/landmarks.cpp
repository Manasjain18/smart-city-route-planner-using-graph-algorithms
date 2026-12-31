#include "router/landmarks.hpp"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include "router/search.hpp"

namespace router {
namespace {

void full_search(const Graph& graph, Metric metric, NodeId source, SearchWorkspace& ws) {
    static_cast<void>(search(graph, metric, source, kNoNode, ZeroBound{}, ws));
}

std::uint32_t narrow(Cost cost) {
    if (cost == kUnreachable) return kNoLandmarkPath;
    if (cost >= kNoLandmarkPath) {
        throw GraphError("a landmark distance does not fit in 32 bits");
    }
    return static_cast<std::uint32_t>(cost);
}

}  // namespace

LandmarkTable::LandmarkTable(Metric metric, std::uint64_t graph_fingerprint,
                             std::size_t node_count, std::vector<NodeId> landmarks,
                             std::vector<std::uint32_t> from_landmark,
                             std::vector<std::uint32_t> to_landmark)
    : metric_(metric), fingerprint_(graph_fingerprint), node_count_(node_count) {
    struct Arrays {
        std::vector<NodeId> landmarks;
        std::vector<std::uint32_t> from;
        std::vector<std::uint32_t> to;
    };
    const auto owned = std::make_shared<const Arrays>(
        Arrays{std::move(landmarks), std::move(from_landmark), std::move(to_landmark)});
    landmarks_ = owned->landmarks;
    from_ = owned->from;
    to_ = owned->to;
    owner_ = owned;
    check();
}

LandmarkTable LandmarkTable::from_views(Metric metric, std::uint64_t graph_fingerprint,
                                        std::size_t node_count,
                                        std::span<const NodeId> landmarks,
                                        std::span<const std::uint32_t> from_landmark,
                                        std::span<const std::uint32_t> to_landmark,
                                        std::shared_ptr<const void> owner) {
    LandmarkTable table;
    table.metric_ = metric;
    table.fingerprint_ = graph_fingerprint;
    table.node_count_ = node_count;
    table.landmarks_ = landmarks;
    table.from_ = from_landmark;
    table.to_ = to_landmark;
    table.owner_ = std::move(owner);
    table.check();
    return table;
}

void LandmarkTable::check() const {
    if (landmarks_.empty() || landmarks_.size() > kMaxLandmarks) {
        throw GraphError("landmark count must be between 1 and 64");
    }
    if (node_count_ >= kNoNode || from_.size() != node_count_ * landmarks_.size() ||
        to_.size() != from_.size()) {
        throw GraphError("landmark distance arrays have the wrong size");
    }
    for (const NodeId l : landmarks_) {
        if (l >= node_count_) throw GraphError("landmark outside the graph");
    }
}

std::size_t LandmarkTable::memory_bytes() const noexcept {
    return landmarks_.size() * sizeof(NodeId) +
           (from_.size() + to_.size()) * sizeof(std::uint32_t);
}

std::vector<NodeId> select_landmarks_farthest(const Graph& graph, Metric metric,
                                              std::size_t count) {
    std::vector<NodeId> chosen;
    const std::size_t n = graph.node_count();
    const auto usable = [&graph](NodeId v) { return graph.first_arc(v) != graph.end_arc(v); };

    NodeId start = 0;
    while (start < n && !usable(start)) ++start;
    if (start == n || count == 0) return chosen;

    SearchWorkspace ws;
    std::vector<bool> taken(n, false);
    // nearest[v] is the cost to v from the closest landmark chosen so far.
    std::vector<Cost> nearest(n, kUnreachable);

    // The first landmark is the node farthest from an arbitrary start.
    full_search(graph, metric, start, ws);
    NodeId next = start;
    Cost farthest = 0;
    for (NodeId v = 0; v < n; ++v) {
        const Cost d = ws.distance(v);
        if (usable(v) && d != kUnreachable && d > farthest) {
            farthest = d;
            next = v;
        }
    }

    while (chosen.size() < std::min(count, kMaxLandmarks)) {
        chosen.push_back(next);
        taken[next] = true;
        full_search(graph, metric, next, ws);
        next = kNoNode;
        farthest = 0;
        for (NodeId v = 0; v < n; ++v) {
            nearest[v] = std::min(nearest[v], ws.distance(v));
            if (!taken[v] && usable(v) && (next == kNoNode || nearest[v] > farthest)) {
                farthest = nearest[v];
                next = v;
            }
        }
        if (next == kNoNode) break;
    }
    return chosen;
}

LandmarkTable build_landmarks(const Graph& graph, Metric metric,
                              std::span<const NodeId> landmarks) {
    const std::size_t n = graph.node_count();
    const std::size_t k = landmarks.size();
    if (k == 0 || k > kMaxLandmarks) throw GraphError("landmark count must be between 1 and 64");
    for (const NodeId l : landmarks) {
        if (l >= n) throw std::out_of_range("landmark outside the graph");
    }

    std::vector<std::uint32_t> from(n * k);
    std::vector<std::uint32_t> to(n * k);
    const Graph backward = graph.reversed();  // needed only here, then discarded
    SearchWorkspace ws;
    for (std::size_t i = 0; i < k; ++i) {
        full_search(graph, metric, landmarks[i], ws);
        for (NodeId v = 0; v < n; ++v) from[v * k + i] = narrow(ws.distance(v));
        full_search(backward, metric, landmarks[i], ws);
        for (NodeId v = 0; v < n; ++v) to[v * k + i] = narrow(ws.distance(v));
    }
    return LandmarkTable(metric, graph.fingerprint(), n,
                         std::vector<NodeId>(landmarks.begin(), landmarks.end()), std::move(from),
                         std::move(to));
}

}  // namespace router

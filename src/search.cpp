#include "router/search.hpp"

namespace router {

void SearchWorkspace::prepare(std::size_t node_count) {
    if (stamp_.size() != node_count) {
        distance_.assign(node_count, kUnreachable);
        parent_arc_.assign(node_count, kNoArc);
        stamp_.assign(node_count, 0);
        epoch_ = 0;
    }
    if (++epoch_ == 0) {  // wrapped after 2^32 queries: old stamps would look current
        std::fill(stamp_.begin(), stamp_.end(), 0);
        epoch_ = 1;
    }
    heap_.clear();
}

Route dijkstra(const Graph& graph, Metric metric, NodeId source, NodeId target,
               SearchWorkspace& ws) {
    return search(graph, metric, source, target, ZeroBound{}, ws);
}

}  // namespace router

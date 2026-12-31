#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <vector>

#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

struct SearchStats {
    std::size_t settled = 0;  ///< nodes taken from the queue with their current cost
    std::size_t pushed = 0;   ///< queue insertions
};

struct Route {
    Cost cost = kUnreachable;
    std::vector<NodeId> nodes;  ///< source to target; empty if there is no route
    std::vector<ArcId> arcs;    ///< one fewer than nodes
    SearchStats stats;

    [[nodiscard]] bool found() const noexcept { return cost != kUnreachable; }
};

/// A node where a search may start or finish, and the cost already paid before
/// reaching it or still owed after it. A query from a point partway along a road
/// seeds both of the road's ends this way.
struct Endpoint {
    NodeId node = 0;
    Cost cost = 0;
};

/// Scratch memory for one search at a time. Reuse it across queries so that only
/// the first query allocates the per-node arrays. Each thread needs its own.
class SearchWorkspace {
public:
    /// Cost from the last search's source. After a search with a target, only the
    /// target's value and those of settled nodes are guaranteed to be final.
    [[nodiscard]] Cost distance(NodeId v) const noexcept {
        return v < stamp_.size() && stamp_[v] == epoch_ ? distance_[v] : kUnreachable;
    }

private:
    struct Entry {
        Cost key;   // cost so far plus lower bound on the rest
        Cost cost;  // cost so far when pushed
        NodeId node;
    };
    // Orders a max-heap so the smallest key is on top. Ties prefer the entry that
    // is furthest along, then the smaller ID, which makes results repeatable.
    struct Later {
        bool operator()(const Entry& a, const Entry& b) const noexcept {
            if (a.key != b.key) return a.key > b.key;
            if (a.cost != b.cost) return a.cost < b.cost;
            return a.node > b.node;
        }
    };

    void prepare(std::size_t node_count);
    void label(NodeId v, Cost cost, ArcId parent_arc) noexcept {
        stamp_[v] = epoch_;
        distance_[v] = cost;
        parent_arc_[v] = parent_arc;
    }

    std::vector<Cost> distance_;
    std::vector<ArcId> parent_arc_;
    std::vector<std::uint32_t> stamp_;  // a label is valid only if stamped this epoch
    std::uint32_t epoch_ = 0;
    std::vector<Entry> heap_;

    template <class ArcCost, class Bound>
    friend Route search_between(const Graph&, std::span<const Endpoint>,
                                std::span<const Endpoint>, Cost, const ArcCost&, const Bound&,
                                SearchWorkspace&);
};

/// The bound that turns A* into Dijkstra's algorithm.
struct ZeroBound {
    Cost operator()(NodeId) const noexcept { return 0; }
};

/// The plain cost of an arc: its stored weight.
struct MetricCost {
    Metric metric;
    Cost operator()(const Arc& arc) const noexcept { return arc.weight(metric); }
};

/// Best-first search with a lower bound, the one core behind Dijkstra,
/// straight-line A* and ALT.
///
/// Finds the cheapest way from any of `sources` to any of `targets`, counting
/// each endpoint's own cost. `arc_cost(arc)` may return kUnreachable to forbid an
/// arc. `bound(v)` must never exceed the true remaining cost from v, including the
/// target's own cost, and may return kUnreachable only if no target can be
/// reached from v. A node whose cost improves after being settled is queued
/// again, so an admissible bound is enough for a correct answer; a consistent
/// bound additionally settles each node at most once.
///
/// Only answers cheaper than `limit` are returned; otherwise the route is not
/// found. With no targets the search covers everything reachable and the result
/// carries only statistics.
///
/// In the result, nodes run from the source used to the target used.
/// Throws std::out_of_range for a node outside the graph.
template <class ArcCost, class Bound>
Route search_between(const Graph& graph, std::span<const Endpoint> sources,
                     std::span<const Endpoint> targets, Cost limit, const ArcCost& arc_cost,
                     const Bound& bound, SearchWorkspace& ws) {
    for (const auto endpoints : {sources, targets}) {
        for (const Endpoint& e : endpoints) {
            if (e.node >= graph.node_count()) {
                throw std::out_of_range("node ID outside the graph");
            }
        }
    }
    ws.prepare(graph.node_count());
    Route route;

    const auto push = [&ws, &route](Cost cost, Cost rest, NodeId v) {
        ws.heap_.push_back({cost + rest, cost, v});
        std::push_heap(ws.heap_.begin(), ws.heap_.end(), SearchWorkspace::Later{});
        ++route.stats.pushed;
    };

    for (const Endpoint& s : sources) {
        if (s.cost >= ws.distance(s.node)) continue;
        const Cost rest = bound(s.node);
        if (rest == kUnreachable) continue;
        ws.label(s.node, s.cost, kNoArc);
        push(s.cost, rest, s.node);
    }

    Cost best = limit;
    NodeId best_node = kNoNode;
    while (!ws.heap_.empty()) {
        std::pop_heap(ws.heap_.begin(), ws.heap_.end(), SearchWorkspace::Later{});
        const auto entry = ws.heap_.back();
        ws.heap_.pop_back();
        // Keys never overestimate, so nothing left can beat the best answer.
        if (entry.key >= best) break;
        const NodeId v = entry.node;
        if (entry.cost != ws.distance_[v]) continue;  // superseded by a cheaper label
        ++route.stats.settled;

        bool finished = false;
        for (const Endpoint& t : targets) {
            if (t.node == v && entry.cost + t.cost < best) {
                best = entry.cost + t.cost;
                best_node = v;
                finished = entry.key >= best;
            }
        }
        if (finished) break;

        for (ArcId a = graph.first_arc(v); a != graph.end_arc(v); ++a) {
            const Arc& arc = graph.arc(a);
            const Cost step = arc_cost(arc);
            if (step == kUnreachable) continue;
            const Cost cost = entry.cost + step;
            if (cost >= ws.distance(arc.head)) continue;
            const Cost rest = bound(arc.head);
            if (rest == kUnreachable) continue;
            ws.label(arc.head, cost, a);
            push(cost, rest, arc.head);
        }
    }

    if (best_node == kNoNode) return route;
    route.cost = best;
    // Walk back over parent arcs, which also tell parallel arcs apart. An arc's
    // tail is the node whose range of arcs holds it.
    const auto first_out = graph.first_out();
    NodeId at = best_node;
    while (ws.parent_arc_[at] != kNoArc) {
        const ArcId a = ws.parent_arc_[at];
        route.nodes.push_back(at);
        route.arcs.push_back(a);
        at = static_cast<NodeId>(std::upper_bound(first_out.begin(), first_out.end(), a) -
                                 first_out.begin() - 1);
    }
    route.nodes.push_back(at);
    std::reverse(route.nodes.begin(), route.nodes.end());
    std::reverse(route.arcs.begin(), route.arcs.end());
    return route;
}

/// Node-to-node search on the stored weights. With target == kNoNode the search
/// covers everything reachable from the source and the result carries only
/// statistics; read costs from the workspace.
template <class Bound>
Route search(const Graph& graph, Metric metric, NodeId source, NodeId target, const Bound& bound,
             SearchWorkspace& ws) {
    const Endpoint from{source, 0};
    const Endpoint to{target, 0};
    const std::span<const Endpoint> targets =
        target == kNoNode ? std::span<const Endpoint>{} : std::span<const Endpoint>(&to, 1);
    return search_between(graph, std::span<const Endpoint>(&from, 1), targets, kUnreachable,
                          MetricCost{metric}, bound, ws);
}

/// Dijkstra's algorithm from source to target.
Route dijkstra(const Graph& graph, Metric metric, NodeId source, NodeId target,
               SearchWorkspace& ws);

}  // namespace router

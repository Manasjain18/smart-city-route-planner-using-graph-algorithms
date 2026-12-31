#include "router/engine.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

#include "router/straight_line.hpp"

namespace router {
namespace {

std::size_t slot(Metric metric) noexcept { return metric == Metric::time ? 0 : 1; }

/// Points nearer than this to a road's end are treated as the junction itself.
constexpr double kAtEndDm = 10;

/// The stored weight under the closures in force.
struct ClosedCost {
    const ClosureSnapshot& closures;
    Metric metric;
    Cost operator()(const Arc& arc) const noexcept {
        return closures.cost(arc, metric).value_or(kUnreachable);
    }
};

/// The bound for several targets: the best of each target's bound plus what is
/// still owed after reaching it. The minimum of consistent bounds is consistent.
template <class Bound>
struct ManyTargets {
    std::array<std::optional<Bound>, 2> bounds;
    std::array<Cost, 2> extra{};

    Cost operator()(NodeId v) const noexcept {
        Cost best = kUnreachable;
        for (std::size_t i = 0; i < bounds.size(); ++i) {
            if (!bounds[i]) continue;
            const Cost rest = (*bounds[i])(v);
            if (rest != kUnreachable) best = std::min(best, rest + extra[i]);
        }
        return best;
    }
};

/// The part of a whole road's cost due for `share` of its length. Rounds up, so
/// that splitting a road never makes it cheaper.
Cost share_of(Cost whole, double share) noexcept {
    if (share >= 1) return whole;
    return static_cast<Cost>(std::ceil(static_cast<double>(whole) * std::max(share, 0.0) - 1e-6));
}

}  // namespace

std::string_view to_string(Algorithm algorithm) noexcept {
    switch (algorithm) {
        case Algorithm::dijkstra: return "dijkstra";
        case Algorithm::astar: return "astar";
        case Algorithm::alt: return "alt";
    }
    return "unknown";
}

std::string_view to_string(Metric metric) noexcept {
    return metric == Metric::time ? "time" : "distance";
}

RoutingEngine::RoutingEngine(Graph graph, RoadGeometry roads)
    : graph_(std::move(graph)),
      roads_(std::move(roads)),
      fingerprint_(graph_.fingerprint()),
      straight_line_scale_(straight_line_scales(graph_)) {}

void RoutingEngine::set_landmarks(LandmarkTable table) {
    if (table.node_count() != graph_.node_count() || table.graph_fingerprint() != fingerprint_) {
        throw GraphError("landmark table was built for a different graph");
    }
    const std::size_t index = slot(table.metric());
    landmarks_[index] = std::move(table);
}

const LandmarkTable* RoutingEngine::landmarks(Metric metric) const noexcept {
    const auto& table = landmarks_[slot(metric)];
    return table ? &*table : nullptr;
}

Route RoutingEngine::search_endpoints(std::span<const Endpoint> sources,
                                      std::span<const Endpoint> targets, Cost limit, Metric metric,
                                      Algorithm algorithm, SearchWorkspace& ws,
                                      const ClosureSnapshot* closures) const {
    // Bounds index by target, so reject a bad one before constructing any.
    for (const Endpoint& t : targets) {
        if (t.node >= graph_.node_count()) throw std::out_of_range("node ID outside the graph");
    }
    // Closures are indexed by each arc's road ID, which only a road table bounds.
    if (closures != nullptr && closures->road_count() != roads_.road_count()) {
        throw GraphError("closures belong to a different graph");
    }
    const auto run = [&](const auto& bound) {
        if (closures == nullptr || closures->affected().empty()) {
            return search_between(graph_, sources, targets, limit, MetricCost{metric}, bound, ws);
        }
        return search_between(graph_, sources, targets, limit, ClosedCost{*closures, metric},
                              bound, ws);
    };
    const auto for_each_target = [&](const auto& make) {
        ManyTargets<decltype(make(NodeId{0}))> bound;
        if (targets.size() > bound.bounds.size()) throw GraphError("too many targets");
        for (std::size_t i = 0; i < targets.size(); ++i) {
            bound.bounds[i].emplace(make(targets[i].node));
            bound.extra[i] = targets[i].cost;
        }
        return run(bound);
    };
    switch (algorithm) {
        case Algorithm::dijkstra:
            return run(ZeroBound{});
        case Algorithm::astar:
            if (!graph_.has_coordinates()) throw GraphError("A* needs node coordinates");
            return for_each_target([&](NodeId target) {
                return StraightLineBound(graph_, straight_line_scale_[slot(metric)], target);
            });
        case Algorithm::alt: {
            // Closures only raise costs or remove arcs, so these bounds still hold.
            const LandmarkTable* table = landmarks(metric);
            if (table == nullptr) throw GraphError("ALT needs landmarks for this metric");
            return for_each_target(
                [&](NodeId target) { return LandmarkBound(*table, target); });
        }
    }
    throw std::invalid_argument("unknown algorithm");
}

Route RoutingEngine::route(NodeId source, NodeId target, Metric metric, Algorithm algorithm,
                           SearchWorkspace& ws, const ClosureSnapshot* closures) const {
    const Endpoint from{source, 0};
    const Endpoint to{target, 0};
    return search_endpoints({&from, 1}, {&to, 1}, kUnreachable, metric, algorithm, ws, closures);
}

Trip RoutingEngine::between(RoadPoint from, RoadPoint to, Metric metric, Algorithm algorithm,
                            SearchWorkspace& ws, const ClosureSnapshot* closures) const {
    if (roads_.empty()) throw GraphError("routing between places needs road geometry");
    if (from.road >= roads_.road_count() || to.road >= roads_.road_count()) {
        throw std::out_of_range("road ID outside the graph");
    }
    if (!std::isfinite(from.fraction) || !std::isfinite(to.fraction)) {
        throw std::invalid_argument("a road fraction must be a finite number");
    }
    // Checked before anything below reads a factor by road ID.
    if (closures != nullptr && closures->road_count() != roads_.road_count()) {
        throw GraphError("closures belong to a different graph");
    }

    const auto arc_cost = [&](ArcId a, Metric m) -> Cost {
        const Arc& arc = graph_.arc(a);
        if (closures == nullptr) return arc.weight(m);
        return closures->cost(arc, m).value_or(kUnreachable);
    };
    // The cost of driving a road from one fraction to another, if allowed.
    const auto piece_cost = [&](const Piece& p, Metric m) -> Cost {
        const Road& road = roads_.road(p.road);
        const ArcId a = p.to > p.from ? road.forward : road.backward;
        if (a == kNoArc) return kUnreachable;
        const Cost whole = arc_cost(a, m);
        return whole == kUnreachable ? whole : share_of(whole, std::abs(p.to - p.from));
    };
    const auto settle = [this](RoadPoint& p) {
        const Road& road = roads_.road(p.road);
        const ArcId a = road.forward != kNoArc ? road.forward : road.backward;
        const double length = graph_.arc(a).length_dm;
        p.fraction = std::clamp(p.fraction, 0.0, 1.0);
        if (p.fraction * length < kAtEndDm) p.fraction = 0;
        if ((1 - p.fraction) * length < kAtEndDm) p.fraction = 1;
    };
    settle(from);
    settle(to);

    // Where the search may begin and end. A point at a junction is that node;
    // otherwise it leaves or arrives along its own road, in a permitted direction.
    struct Ends {
        std::array<Endpoint, 2> at{};
        std::array<Piece, 2> piece{};
        std::size_t count = 0;
    };
    const auto ends = [&](const RoadPoint& p, bool leaving) {
        Ends out;
        const Road& road = roads_.road(p.road);
        if (p.fraction == 0 || p.fraction == 1) {
            const NodeId node = p.fraction == 0 ? road.from : road.to;
            out.at[0] = {node, 0};
            out.piece[0] = {p.road, p.fraction, p.fraction};
            out.count = 1;
            return out;
        }
        for (const double end : {0.0, 1.0}) {
            const Piece piece = leaving ? Piece{p.road, p.fraction, end}
                                        : Piece{p.road, end, p.fraction};
            const Cost cost = piece_cost(piece, metric);
            if (cost == kUnreachable) continue;
            out.at[out.count] = {end == 0 ? road.from : road.to, cost};
            out.piece[out.count] = piece;
            ++out.count;
        }
        return out;
    };
    const Ends starts = ends(from, true);
    const Ends goals = ends(to, false);

    // Without leaving the road, when both points are on it.
    std::optional<Piece> direct;
    Cost limit = kUnreachable;
    if (from.road == to.road) {
        const Piece along{from.road, from.fraction, to.fraction};
        const Cost cost = from.fraction == to.fraction ? 0 : piece_cost(along, metric);
        if (cost != kUnreachable) {
            direct = along;
            limit = cost;
        }
    }

    // With nowhere to leave from or arrive at there is nothing to search for.
    Route found;
    if (starts.count != 0 && goals.count != 0) {
        found = search_endpoints({starts.at.data(), starts.count},
                                 {goals.at.data(), goals.count}, limit, metric, algorithm, ws,
                                 closures);
    }
    Trip trip;
    trip.stats = found.stats;
    const auto drive = [&](const Piece& piece) {
        if (piece.from == piece.to) return;
        trip.pieces.push_back(piece);
        trip.time_ms += piece_cost(piece, Metric::time);
        trip.length_dm += piece_cost(piece, Metric::distance);
    };
    if (found.found()) {
        trip.cost = found.cost;
        // Where two ends share a node (a loop road), the cheaper one was used.
        const auto used = [](const Ends& e, NodeId node) {
            std::size_t best = e.count;
            for (std::size_t i = 0; i < e.count; ++i) {
                if (e.at[i].node == node && (best == e.count || e.at[i].cost < e.at[best].cost)) {
                    best = i;
                }
            }
            return e.piece[best];
        };
        drive(used(starts, found.nodes.front()));
        for (const ArcId a : found.arcs) {
            const RoadId r = graph_.arc(a).road;
            drive(roads_.road(r).forward == a ? Piece{r, 0, 1} : Piece{r, 1, 0});
        }
        drive(used(goals, found.nodes.back()));
    } else if (direct) {
        trip.cost = limit;
        drive(*direct);
    }
    // A trip of no length still names where it is.
    if (trip.found() && trip.pieces.empty()) {
        trip.pieces.push_back({from.road, from.fraction, from.fraction});
    }
    return trip;
}

std::vector<Coordinate> RoutingEngine::line(const Trip& trip) const {
    std::vector<Coordinate> out;
    for (const Piece& piece : trip.pieces) {
        const std::vector<Coordinate> part =
            slice_line(roads_.line(graph_, piece.road), piece.from, piece.to);
        // Consecutive pieces meet at a junction: do not repeat it.
        const std::size_t skip = !out.empty() && out.back() == part.front() ? 1 : 0;
        out.insert(out.end(), part.begin() + static_cast<std::ptrdiff_t>(skip), part.end());
    }
    return out;
}

}  // namespace router

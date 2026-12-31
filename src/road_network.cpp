#include "router/road_network.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <utility>

#include "router/geo.hpp"

namespace router {

RoadGeometry RoadGeometry::from_vectors(const Graph& graph, std::vector<Road> roads,
                                        std::vector<Coordinate> points) {
    struct Arrays {
        std::vector<Road> roads;
        std::vector<Coordinate> points;
    };
    const auto owned =
        std::make_shared<const Arrays>(Arrays{std::move(roads), std::move(points)});
    return from_views(graph, owned->roads, owned->points, owned);
}

RoadGeometry RoadGeometry::from_views(const Graph& graph, std::span<const Road> roads,
                                      std::span<const Coordinate> points,
                                      std::shared_ptr<const void> owner) {
    if (roads.empty() || roads.size() - 1 >= std::numeric_limits<RoadId>::max()) {
        throw GraphError("bad road table size");
    }
    if (!graph.has_coordinates() && graph.node_count() != 0) {
        throw GraphError("road geometry needs node coordinates");
    }
    const std::size_t count = roads.size() - 1;
    if (roads.front().first_point != 0 || roads.back().first_point != points.size()) {
        throw GraphError("road shapes do not span the point array");
    }
    std::size_t arcs_claimed = 0;
    for (std::size_t r = 0; r < count; ++r) {
        const Road& road = roads[r];
        if (road.first_point > roads[r + 1].first_point) {
            throw GraphError("road shape offsets decrease");
        }
        if (road.from >= graph.node_count() || road.to >= graph.node_count()) {
            throw GraphError("road end outside the graph");
        }
        const auto check = [&](ArcId a, NodeId tail, NodeId head) {
            if (a == kNoArc) return;
            if (a < graph.first_arc(tail) || a >= graph.end_arc(tail) ||
                graph.arc(a).head != head || graph.arc(a).road != r) {
                throw GraphError("road " + std::to_string(r) + " does not match its arcs");
            }
            ++arcs_claimed;
        };
        check(road.forward, road.from, road.to);
        check(road.backward, road.to, road.from);
        if (road.forward == road.backward) {
            throw GraphError("road " + std::to_string(r) + " needs distinct arcs");
        }
    }
    // Every claimed arc names its road, so equal totals mean a one-to-one match.
    if (arcs_claimed != graph.arc_count()) throw GraphError("some arcs belong to no road");

    RoadGeometry geometry;
    geometry.roads_ = roads;
    geometry.points_ = points;
    geometry.owner_ = std::move(owner);
    return geometry;
}

std::vector<Coordinate> RoadGeometry::line(const Graph& graph, RoadId r) const {
    const auto between = shape(r);
    std::vector<Coordinate> out;
    out.reserve(between.size() + 2);
    out.push_back(graph.coordinates()[roads_[r].from]);
    out.insert(out.end(), between.begin(), between.end());
    out.push_back(graph.coordinates()[roads_[r].to]);
    return out;
}

Network build_network(std::size_t node_count, std::span<const RoadInput> roads,
                      std::vector<Coordinate> coordinates) {
    if (node_count >= kNoNode) throw GraphError("too many nodes for 32-bit IDs");
    if (roads.size() >= std::numeric_limits<std::uint32_t>::max() / 2) {
        throw GraphError("too many roads for 32-bit IDs");
    }
    const bool geometry = !coordinates.empty();

    // Counting sort of the arcs by tail node, noting where each road's arcs land.
    std::vector<ArcId> first_out(node_count + 1, 0);
    std::size_t point_count = 0;
    for (const RoadInput& road : roads) {
        if (road.from >= node_count || road.to >= node_count) {
            throw GraphError("road refers to a node outside the graph");
        }
        if (road.direction != Direction::backward) ++first_out[road.from + 1];
        if (road.direction != Direction::forward) ++first_out[road.to + 1];
        point_count += road.shape.size();
    }
    if (!geometry && point_count != 0) throw GraphError("road shapes need node coordinates");
    if (point_count >= std::numeric_limits<std::uint32_t>::max()) {
        throw GraphError("too many shape points");
    }
    for (std::size_t v = 0; v < node_count; ++v) first_out[v + 1] += first_out[v];

    std::vector<ArcId> next(first_out.begin(), first_out.end() - 1);
    std::vector<Arc> arcs(first_out.back());
    std::vector<Road> table;
    std::vector<Coordinate> points;
    table.reserve(roads.size() + 1);
    points.reserve(point_count);
    for (std::size_t i = 0; i < roads.size(); ++i) {
        const RoadInput& in = roads[i];
        const auto r = static_cast<RoadId>(i);
        Road road{in.from, in.to, kNoArc, kNoArc, static_cast<std::uint32_t>(points.size())};
        if (in.direction != Direction::backward) {
            road.forward = next[in.from]++;
            arcs[road.forward] = {in.to, in.time_ms, in.length_dm, r};
        }
        if (in.direction != Direction::forward) {
            road.backward = next[in.to]++;
            arcs[road.backward] = {in.from, in.time_ms, in.length_dm, r};
        }
        table.push_back(road);
        points.insert(points.end(), in.shape.begin(), in.shape.end());
    }
    table.push_back({0, 0, kNoArc, kNoArc, static_cast<std::uint32_t>(points.size())});

    Network network;
    network.graph =
        Graph::from_csr(std::move(first_out), std::move(arcs), std::move(coordinates));
    if (geometry) {
        network.roads =
            RoadGeometry::from_vectors(network.graph, std::move(table), std::move(points));
    }
    return network;
}

Network network_from_graph(const Graph& graph) {
    std::vector<RoadInput> roads;
    std::vector<std::uint8_t> arcs_seen;
    for (NodeId v = 0; v < graph.node_count(); ++v) {
        for (ArcId a = graph.first_arc(v); a != graph.end_arc(v); ++a) {
            const Arc& arc = graph.arc(a);
            if (arc.road >= graph.arc_count()) throw GraphError("road IDs have gaps");
            if (arc.road >= roads.size()) {
                roads.resize(std::size_t{arc.road} + 1);
                arcs_seen.resize(roads.size(), 0);
            }
            RoadInput& road = roads[arc.road];
            if (arcs_seen[arc.road]++ == 0) {
                road = {v, arc.head, arc.time_ms, arc.length_dm, Direction::forward, 0, {}};
            } else if (road.direction == Direction::forward && road.from == arc.head &&
                       road.to == v && road.time_ms == arc.time_ms &&
                       road.length_dm == arc.length_dm) {
                road.direction = Direction::both;
            } else {
                throw GraphError("arcs sharing a road ID are not a two-way road");
            }
        }
    }
    if (std::find(arcs_seen.begin(), arcs_seen.end(), 0) != arcs_seen.end()) {
        throw GraphError("road IDs have gaps");
    }
    return build_network(graph.node_count(), roads,
                         {graph.coordinates().begin(), graph.coordinates().end()});
}

MergedRoads merge_pass_through(std::size_t node_count, std::span<const RoadInput> roads,
                               std::span<const Coordinate> coordinates) {
    if (!coordinates.empty() && coordinates.size() != node_count) {
        throw GraphError("coordinate count does not match node count");
    }
    if (roads.size() >= std::numeric_limits<std::uint32_t>::max() / 2) {
        throw GraphError("too many roads");
    }

    // Which road pieces touch each node; a loop touches its node twice.
    std::vector<std::uint32_t> start(node_count + 1, 0);
    for (const RoadInput& r : roads) {
        if (r.from >= node_count || r.to >= node_count) {
            throw GraphError("road refers to a node outside the graph");
        }
        ++start[r.from + 1];
        ++start[r.to + 1];
    }
    for (std::size_t v = 0; v < node_count; ++v) start[v + 1] += start[v];
    std::vector<std::uint32_t> touching(2 * roads.size());
    {
        std::vector<std::uint32_t> next(start.begin(), start.end() - 1);
        for (std::uint32_t i = 0; i < roads.size(); ++i) {
            touching[next[roads[i].from]++] = i;
            touching[next[roads[i].to]++] = i;
        }
    }

    std::vector<bool> removable(node_count, false);
    MergedRoads out;
    for (NodeId v = 0; v < node_count; ++v) {
        if (start[v + 1] - start[v] != 2) continue;
        const std::uint32_t a = touching[start[v]];
        const std::uint32_t b = touching[start[v] + 1];
        if (a == b) continue;  // a loop on its own
        const RoadInput& p = roads[a];
        const RoadInput& q = roads[b];
        const bool two_way_p = p.direction == Direction::both;
        const bool two_way_q = q.direction == Direction::both;
        if (two_way_p != two_way_q) continue;
        if (!two_way_p) {
            // Traffic must be able to arrive on one and leave on the other.
            const auto arrives = [v](const RoadInput& r) {
                return r.direction == Direction::forward ? r.to == v : r.from == v;
            };
            if (arrives(p) == arrives(q)) continue;
        }
        if (p.kind != q.kind) {
            ++out.kept_for_kind;
            continue;
        }
        removable[v] = true;
    }

    std::vector<bool> used(roads.size(), false);

    // Follows pieces from a kept node until the next kept node.
    const auto walk = [&](NodeId origin, std::uint32_t first) {
        RoadInput merged;
        merged.from = origin;
        merged.kind = roads[first].kind;
        merged.direction = Direction::both;
        std::uint64_t time = 0;
        std::uint64_t length = 0;
        NodeId at = origin;
        std::uint32_t piece = first;
        while (true) {
            used[piece] = true;
            const RoadInput& r = roads[piece];
            const bool along = r.from == at;  // walking in the piece's own order
            time += r.time_ms;
            length += r.length_dm;
            if (along) {
                merged.shape.insert(merged.shape.end(), r.shape.begin(), r.shape.end());
            } else {
                merged.shape.insert(merged.shape.end(), r.shape.rbegin(), r.shape.rend());
            }
            if (r.direction != Direction::both) {
                const bool drivable_onwards = (r.direction == Direction::forward) == along;
                merged.direction = drivable_onwards ? Direction::forward : Direction::backward;
            }
            at = along ? r.to : r.from;
            if (!removable[at]) break;
            if (!coordinates.empty()) merged.shape.push_back(coordinates[at]);
            const std::uint32_t a = touching[start[at]];
            piece = a == piece ? touching[start[at] + 1] : a;
        }
        if (time > std::numeric_limits<Weight>::max() ||
            length > std::numeric_limits<Weight>::max()) {
            throw GraphError("a merged road is too long for 32-bit weights");
        }
        merged.to = at;
        merged.time_ms = static_cast<Weight>(time);
        merged.length_dm = static_cast<Weight>(length);
        if (merged.direction == Direction::backward) {
            std::swap(merged.from, merged.to);
            merged.shape = {merged.shape.rbegin(), merged.shape.rend()};
            merged.direction = Direction::forward;
        }
        out.roads.push_back(std::move(merged));
    };
    const auto walk_from = [&](NodeId v) {
        for (std::uint32_t i = start[v]; i != start[v + 1]; ++i) {
            if (!used[touching[i]]) walk(v, touching[i]);
        }
    };

    for (NodeId v = 0; v < node_count; ++v) {
        if (!removable[v]) walk_from(v);
    }
    // What is left are rings made only of pass-through nodes.
    for (NodeId v = 0; v < node_count; ++v) {
        if (removable[v] && !used[touching[start[v]]]) {
            removable[v] = false;
            walk_from(v);
        }
    }

    std::vector<NodeId> renamed(node_count, kNoNode);
    for (NodeId v = 0; v < node_count; ++v) {
        if (!removable[v]) {
            renamed[v] = static_cast<NodeId>(out.nodes.size());
            out.nodes.push_back(v);
        }
    }
    for (RoadInput& r : out.roads) {
        r.from = renamed[r.from];
        r.to = renamed[r.to];
    }
    return out;
}

std::vector<Coordinate> slice_line(std::span<const Coordinate> line, double from, double to) {
    if (line.size() < 2) throw GraphError("a line needs two points");
    from = std::clamp(from, 0.0, 1.0);
    to = std::clamp(to, 0.0, 1.0);
    const bool reversed = from > to;
    if (reversed) std::swap(from, to);

    std::vector<double> along(line.size(), 0);
    for (std::size_t i = 1; i < line.size(); ++i) {
        along[i] = along[i - 1] + great_circle_m(line[i - 1], line[i]);
    }
    const auto at = [&](double metres) {
        std::size_t i = 1;
        while (i + 1 < line.size() && along[i] < metres) ++i;
        const double span = along[i] - along[i - 1];
        const double t = span > 0 ? std::clamp((metres - along[i - 1]) / span, 0.0, 1.0) : 0.0;
        const Coordinate a = line[i - 1];
        const Coordinate b = line[i];
        return Coordinate{
            static_cast<std::int32_t>(
                std::llround(a.lat_e7 + t * (static_cast<double>(b.lat_e7) - a.lat_e7))),
            static_cast<std::int32_t>(
                std::llround(a.lon_e7 + t * (static_cast<double>(b.lon_e7) - a.lon_e7)))};
    };
    const double start = from * along.back();
    const double stop = to * along.back();
    std::vector<Coordinate> out{at(start)};
    for (std::size_t i = 1; i + 1 < line.size(); ++i) {
        if (along[i] > start && along[i] < stop) out.push_back(line[i]);
    }
    out.push_back(at(stop));
    if (reversed) std::reverse(out.begin(), out.end());
    return out;
}

std::vector<Coordinate> simplify_line(std::span<const Coordinate> line, double tolerance_m) {
    if (line.size() <= 2 || !(tolerance_m > 0)) return {line.begin(), line.end()};
    constexpr double kRadians = 1e-7 * std::numbers::pi / 180.0;
    constexpr double kMetres = 6'371'008.8 * kRadians;  // per coordinate unit
    const double shrink = std::cos(line.front().lat_e7 * kRadians);

    std::vector<bool> keep(line.size(), false);
    keep.front() = keep.back() = true;
    std::vector<std::pair<std::size_t, std::size_t>> spans{{0, line.size() - 1}};
    while (!spans.empty()) {  // an explicit stack: roads can be very long
        const auto [first, last] = spans.back();
        spans.pop_back();
        const double bx = (static_cast<double>(line[last].lon_e7) - line[first].lon_e7) * shrink;
        const double by = static_cast<double>(line[last].lat_e7) - line[first].lat_e7;
        const double squared = bx * bx + by * by;
        double worst = 0;
        std::size_t worst_at = 0;
        for (std::size_t i = first + 1; i < last; ++i) {
            const double x =
                (static_cast<double>(line[i].lon_e7) - line[first].lon_e7) * shrink;
            const double y = static_cast<double>(line[i].lat_e7) - line[first].lat_e7;
            double t = squared > 0 ? (x * bx + y * by) / squared : 0;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            const double distance = std::hypot(x - t * bx, y - t * by);
            if (distance > worst) {
                worst = distance;
                worst_at = i;
            }
        }
        if (worst * kMetres > tolerance_m) {
            keep[worst_at] = true;
            spans.emplace_back(first, worst_at);
            spans.emplace_back(worst_at, last);
        }
    }
    std::vector<Coordinate> out;
    for (std::size_t i = 0; i < line.size(); ++i) {
        if (keep[i]) out.push_back(line[i]);
    }
    return out;
}

}  // namespace router

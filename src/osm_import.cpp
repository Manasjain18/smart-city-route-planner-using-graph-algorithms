#include "router/osm_import.hpp"

#include <algorithm>
#include <cstdint>
#include <cmath>
#include <exception>
#include <numeric>
#include <osmium/io/any_input.hpp>
#include <optional>
#include <random>
#include <string_view>
#include <utility>
#include <vector>

#include "router/geo.hpp"
#include "router/graph_ops.hpp"
#include "router/road_rules.hpp"
#include "router/search.hpp"

namespace router {
namespace {

struct Way {
    std::size_t end;  // one past its last entry in refs
    WayRule road;
};

struct Ways {
    std::vector<std::int64_t> refs;  // OSM node IDs of every kept way, back to back
    std::vector<Way> ways;
    std::string timestamp;
    std::size_t turn_restrictions = 0;
};

Ways read_ways(const osmium::io::File& file) {
    Ways out;
    std::vector<std::int64_t> kept_ids;
    // Ways each restriction starts on; matched once every way has been seen.
    std::vector<std::vector<std::int64_t>> restrictions;
    osmium::io::Reader reader(file, osmium::osm_entity_bits::way |
                                        osmium::osm_entity_bits::relation);
    out.timestamp = reader.header().get("osmosis_replication_timestamp");
    while (const osmium::memory::Buffer buffer = reader.read()) {
        for (const auto& way : buffer.select<osmium::Way>()) {
            const auto road = classify_way([&way](const char* key) {
                const char* value = way.tags().get_value_by_key(key);
                return value ? std::optional<std::string_view>(value) : std::nullopt;
            });
            if (!road) continue;
            const std::size_t start = out.refs.size();
            for (const auto& node : way.nodes()) {
                // A point listed twice in a row is not a segment.
                if (out.refs.size() == start || out.refs.back() != node.ref()) {
                    out.refs.push_back(node.ref());
                }
            }
            if (out.refs.size() - start < 2) {
                out.refs.resize(start);
                continue;
            }
            out.ways.push_back({out.refs.size(), *road});
            kept_ids.push_back(way.id());
        }
        for (const auto& relation : buffer.select<osmium::Relation>()) {
            const char* type = relation.tags().get_value_by_key("type");
            if (!type || std::string_view(type) != "restriction" ||
                !relation.tags().has_key("restriction")) {
                continue;
            }
            auto& from = restrictions.emplace_back();
            for (const auto& member : relation.members()) {
                if (member.type() == osmium::item_type::way &&
                    std::string_view(member.role()) == "from") {
                    from.push_back(member.ref());
                }
            }
        }
    }
    reader.close();

    std::sort(kept_ids.begin(), kept_ids.end());
    for (const auto& from : restrictions) {
        out.turn_restrictions += std::any_of(from.begin(), from.end(), [&](std::int64_t id) {
            return std::binary_search(kept_ids.begin(), kept_ids.end(), id);
        });
    }
    return out;
}

void collect_place(const osmium::Node& node, std::vector<Place>& places) {
    const char* kind = node.tags().get_value_by_key("place");
    if (!kind || !node.location().valid()) return;
    const std::string_view value = kind;
    if (value != "city" && value != "town") return;
    const char* name = node.tags().get_value_by_key("name:en");
    if (!name) name = node.tags().get_value_by_key("name");
    if (!name || !*name) return;
    places.push_back({name,
                      {node.location().y(), node.location().x()},
                      value == "city" ? PlaceKind::city : PlaceKind::town});
}

/// Every road segment with both ends in the file, between indices into `points`.
struct Segments {
    std::vector<RoadInput> roads;
    std::vector<Coordinate> points;
};

Segments read_segments(const osmium::io::File& file, OsmImportReport& report) {
    // Two passes keep locations only for the points roads use, and work whatever
    // order the file is in.
    Ways ways = read_ways(file);
    report.ways = ways.ways.size();
    report.timestamp = ways.timestamp;
    report.turn_restrictions = ways.turn_restrictions;
    if (ways.ways.empty()) throw GraphError("no usable roads");

    std::vector<std::int64_t> ids = ways.refs;
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    ids.shrink_to_fit();
    if (ids.size() >= kNoNode) throw GraphError("too many road points for 32-bit IDs");
    const auto index_of = [&ids](std::int64_t id) {
        return static_cast<std::size_t>(std::lower_bound(ids.begin(), ids.end(), id) -
                                        ids.begin());
    };

    std::vector<Coordinate> coordinates(ids.size());
    std::vector<bool> located(ids.size(), false);
    osmium::io::Reader reader(file, osmium::osm_entity_bits::node);
    while (const osmium::memory::Buffer buffer = reader.read()) {
        for (const auto& node : buffer.select<osmium::Node>()) {
            collect_place(node, report.places);
            const std::size_t i = index_of(node.id());
            if (i == ids.size() || ids[i] != node.id() || !node.location().valid()) continue;
            // libosmium stores degrees as integers of 1e-7, as Coordinate does.
            coordinates[i] = {node.location().y(), node.location().x()};
            located[i] = true;
        }
    }
    reader.close();

    Segments out;
    out.roads.reserve(ways.refs.size() - ways.ways.size());
    std::vector<NodeId> renamed(ids.size(), kNoNode);
    const auto node_of = [&](std::size_t i) {
        if (renamed[i] == kNoNode) {
            renamed[i] = static_cast<NodeId>(out.points.size());
            out.points.push_back(coordinates[i]);
        }
        return renamed[i];
    };
    std::size_t begin = 0;
    for (const Way& way : ways.ways) {
        for (std::size_t i = begin; i + 1 < way.end; ++i) {
            const std::size_t a = index_of(ways.refs[i]);
            const std::size_t b = index_of(ways.refs[i + 1]);
            if (!located[a] || !located[b]) {  // the extract cut this road
                ++report.missing_segments;
                continue;
            }
            const double metres = great_circle_m(coordinates[a], coordinates[b]);
            const NodeId from = node_of(a);
            const NodeId to = node_of(b);
            out.roads.push_back({from, to, time_ms(metres, way.road.road_class),
                                 length_dm(metres), way.road.direction,
                                 static_cast<std::uint32_t>(way.road.road_class), {}});
        }
        begin = way.end;
    }
    if (out.roads.empty()) throw GraphError("no road segment has both ends in the file");
    report.total_nodes = out.points.size();
    for (const RoadInput& r : out.roads) report.total_arcs += r.direction == Direction::both ? 2 : 1;
    return out;
}

/// Drops everything outside the largest strongly connected component.
void keep_largest_component(Segments& all, OsmImportReport& report) {
    std::vector<NodeId> kept;
    {
        const Graph graph = build_network(all.points.size(), all.roads, {}).graph;
        StrongComponents components = strong_components(graph);
        report.strong_components = components.count;
        kept = std::move(components.largest);
    }
    std::vector<NodeId> renamed(all.points.size(), kNoNode);
    for (std::size_t i = 0; i < kept.size(); ++i) {
        renamed[kept[i]] = static_cast<NodeId>(i);
        all.points[i] = all.points[kept[i]];  // kept is increasing, so this is safe
    }
    all.points.resize(kept.size());
    std::erase_if(all.roads, [&renamed](const RoadInput& r) {
        return renamed[r.from] == kNoNode || renamed[r.to] == kNoNode;
    });
    for (RoadInput& r : all.roads) {
        r.from = renamed[r.from];
        r.to = renamed[r.to];
        report.component_arcs += r.direction == Direction::both ? 2 : 1;
    }
    report.component_nodes = all.points.size();
    if (all.roads.empty()) throw GraphError("no road can be driven out and back");
}

/// Costs between chosen points before merging, to compare after it.
struct Expected {
    std::vector<NodeId> sources;  // positions among the merged nodes
    std::vector<NodeId> targets;
    std::vector<Cost> costs;  // [metric][source][target]
};

Expected costs_before_merging(const Segments& all, std::span<const NodeId> kept,
                              std::size_t pairs) {
    Expected expected;
    if (pairs == 0) return expected;
    const Graph graph = build_network(all.points.size(), all.roads, {}).graph;
    std::mt19937_64 random(2);
    const std::size_t side = static_cast<std::size_t>(std::ceil(std::sqrt(pairs)));
    for (std::size_t i = 0; i < side; ++i) {
        expected.sources.push_back(static_cast<NodeId>(random() % kept.size()));
        expected.targets.push_back(static_cast<NodeId>(random() % kept.size()));
    }
    SearchWorkspace ws;
    for (const Metric metric : {Metric::time, Metric::distance}) {
        for (const NodeId s : expected.sources) {
            static_cast<void>(dijkstra(graph, metric, kept[s], kNoNode, ws));
            for (const NodeId t : expected.targets) {
                expected.costs.push_back(ws.distance(kept[t]));
            }
        }
    }
    return expected;
}

void compare_after_merging(const Graph& graph, const Expected& expected,
                           std::span<const NodeId> new_id, OsmImportReport& report) {
    SearchWorkspace ws;
    std::size_t at = 0;
    if (expected.costs.empty()) return;
    for (const Metric metric : {Metric::time, Metric::distance}) {
        for (const NodeId s : expected.sources) {
            static_cast<void>(dijkstra(graph, metric, new_id[s], kNoNode, ws));
            for (const NodeId t : expected.targets) {
                if (ws.distance(new_id[t]) != expected.costs[at++]) {
                    throw GraphError("merging changed a shortest cost");
                }
                ++report.merge_checked;
            }
        }
    }
}

}  // namespace

Network import_osm(const std::filesystem::path& path, const OsmImportOptions& options,
                   OsmImportReport& report) {
    report = {};
    try {
        Segments all = read_segments(osmium::io::File(path.string()), report);
        keep_largest_component(all, report);

        MergedRoads merged;
        if (options.merge) {
            merged = merge_pass_through(all.points.size(), all.roads, all.points);
        } else {
            merged.nodes.resize(all.points.size());
            std::iota(merged.nodes.begin(), merged.nodes.end(), NodeId{0});
            merged.roads = std::move(all.roads);
        }
        report.kept_for_speed = merged.kept_for_kind;
        const Expected expected =
            costs_before_merging(all, merged.nodes, options.merge ? options.merge_check_pairs : 0);
        std::vector<Coordinate> coordinates;
        coordinates.reserve(merged.nodes.size());
        for (const NodeId v : merged.nodes) coordinates.push_back(all.points[v]);
        all = {};

        if (options.simplify_tolerance_m > 0) {
            std::vector<Coordinate> line;
            for (RoadInput& r : merged.roads) {
                if (r.shape.empty()) continue;
                line.assign(1, coordinates[r.from]);
                line.insert(line.end(), r.shape.begin(), r.shape.end());
                line.push_back(coordinates[r.to]);
                const auto simple = simplify_line(line, options.simplify_tolerance_m);
                r.shape.assign(simple.begin() + 1, simple.end() - 1);
                r.shape.shrink_to_fit();
            }
        }

        // Number nodes along a space-filling curve, and roads by where they start,
        // so that a search touches nearby memory.
        const std::vector<NodeId> order = spatial_order(std::span<const Coordinate>(coordinates));
        std::vector<NodeId> new_id(order.size());
        std::vector<Coordinate> sorted(order.size());
        for (std::size_t i = 0; i < order.size(); ++i) {
            new_id[order[i]] = static_cast<NodeId>(i);
            sorted[i] = coordinates[order[i]];
        }
        for (RoadInput& r : merged.roads) {
            r.from = new_id[r.from];
            r.to = new_id[r.to];
        }
        std::stable_sort(merged.roads.begin(), merged.roads.end(),
                         [](const RoadInput& a, const RoadInput& b) {
                             return a.from != b.from ? a.from < b.from : a.to < b.to;
                         });
        const std::size_t node_count = sorted.size();  // read before moving from it
        Network network = build_network(node_count, merged.roads, std::move(sorted));
        merged.roads = {};

        report.kept_nodes = network.graph.node_count();
        report.kept_arcs = network.graph.arc_count();
        report.roads = network.roads.road_count();
        report.shape_points = network.roads.points().size();
        compare_after_merging(network.graph, expected, new_id, report);
        return network;
    } catch (const GraphError& error) {
        throw GraphError(path.string() + ": " + error.what());
    } catch (const std::exception& error) {  // libosmium's parse and I/O errors
        throw GraphError("cannot read " + path.string() + ": " + error.what());
    }
}

}  // namespace router

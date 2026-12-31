#pragma once

#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

#include "router/road_network.hpp"
#include "router/serialization.hpp"

namespace router {

struct OsmImportOptions {
    /// Remove pass-through points from the graph, keeping them as road shape.
    bool merge = true;
    /// Drop shape points that stay this close to the simplified line. Lengths and
    /// times are always taken from the full geometry. 0 keeps every point.
    double simplify_tolerance_m = 0;
    /// Compare shortest costs before and after merging on about this many pairs.
    std::size_t merge_check_pairs = 0;
};

struct OsmImportReport {
    std::size_t ways = 0;              ///< ways kept as roads
    std::size_t missing_segments = 0;  ///< dropped: an end point is not in the file
    std::size_t total_nodes = 0;       ///< road points before keeping the largest component
    std::size_t total_arcs = 0;
    std::size_t strong_components = 0;
    std::size_t component_nodes = 0;  ///< in the largest component, before merging
    std::size_t component_arcs = 0;
    std::size_t kept_nodes = 0;  ///< in the finished graph
    std::size_t kept_arcs = 0;
    std::size_t roads = 0;
    std::size_t shape_points = 0;
    std::size_t kept_for_speed = 0;  ///< pass-through points kept: the speed changes there
    std::size_t merge_checked = 0;   ///< pairs compared, counting each metric
    std::size_t turn_restrictions = 0;  ///< starting on a kept road; NOT applied
    std::string timestamp;  ///< replication timestamp from the file header, if any
    std::vector<Place> places;  ///< named cities and towns, English name preferred
};

/// Builds a car routing network from an OpenStreetMap file (.osm or .osm.pbf):
/// road classes and direction per road_rules.hpp, lengths from the geometry, only
/// the largest strongly connected component, pass-through points merged away,
/// nodes and roads in spatial order. Turn restrictions are ignored.
///
/// Throws GraphError if the file cannot be read, holds no usable road, or merging
/// changes a checked cost.
[[nodiscard]] Network import_osm(const std::filesystem::path& path,
                                 const OsmImportOptions& options, OsmImportReport& report);

}  // namespace router

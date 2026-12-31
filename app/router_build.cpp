// Offline graph builder: OpenStreetMap file in, graph file out. Never deployed.

#include <charconv>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>

#include "router/landmarks.hpp"
#include "router/osm_import.hpp"
#include "router/road_rules.hpp"
#include "router/serialization.hpp"
#include "router/validate.hpp"

namespace {

constexpr const char* kUsage =
    "usage: router_build --input MAP.osm[.pbf] --out GRAPH [--landmarks 4]\n"
    "                    [--source-date D] [--validate PAIRS] [--merge yes|no]\n"
    "                    [--simplify METRES]\n";

bool parse_count(const std::string& text, std::size_t& value) {
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    return error == std::errc{} && stop == end;
}

}  // namespace

int main(int argc, char** argv) {
    using namespace router;
    std::map<std::string, std::string> options{
        {"--landmarks", "4"}, {"--source-date", ""}, {"--validate", "100"},
        {"--merge", "yes"},   {"--simplify", "0"}};
    for (int i = 1; i < argc; i += 2) {
        const std::string name = argv[i];
        const bool known = name == "--input" || name == "--out" || name == "--landmarks" ||
                           name == "--source-date" || name == "--validate" ||
                           name == "--merge" || name == "--simplify";
        if (!known || i + 1 >= argc) {
            std::cerr << kUsage;
            return 2;
        }
        options[name] = argv[i + 1];
    }
    std::size_t landmarks = 0;
    std::size_t pairs = 0;
    std::size_t simplify_m = 0;
    if (options["--input"].empty() || options["--out"].empty() ||
        !parse_count(options["--landmarks"], landmarks) || landmarks > kMaxLandmarks ||
        !parse_count(options["--validate"], pairs) ||
        !parse_count(options["--simplify"], simplify_m) ||
        (options["--merge"] != "yes" && options["--merge"] != "no")) {
        std::cerr << kUsage;
        return 2;
    }

    try {
        OsmImportReport report;
        GraphFile file;
        OsmImportOptions import_options;
        import_options.merge = options["--merge"] == "yes";
        import_options.simplify_tolerance_m = static_cast<double>(simplify_m);
        import_options.merge_check_pairs = pairs;
        {
            Network network = import_osm(options["--input"], import_options, report);
            file.graph = network.graph;
            file.roads = network.roads;
        }
        file.index = RoadIndex::build(file.graph, file.roads);
        if (landmarks > 0) {
            // Travel time only: shortest distance uses the straight-line bound.
            file.landmarks.push_back(build_landmarks(
                file.graph, Metric::time,
                select_landmarks_farthest(file.graph, Metric::time, landmarks)));
        }
        std::ostringstream id;
        id << "osm-" << kSpeedTableVersion << '-' << std::hex << file.graph.fingerprint();
        // The fingerprint covers topology and weights only, so say how the shapes,
        // which decide snapping, were made.
        if (simplify_m > 0) id << "-s" << std::dec << simplify_m;
        if (!import_options.merge) id << "-unmerged";
        file.metadata.build_id = id.str();
        file.metadata.source_date =
            options["--source-date"].empty() ? report.timestamp : options["--source-date"];
        file.metadata.description = import_options.merge
                                        ? "OpenStreetMap main roads"
                                        : "OpenStreetMap main roads, unmerged (for comparison)";
        file.places = report.places;

        // Check what is actually on disk, and only then give it its final name, so
        // a failed build never replaces a good graph.
        const std::string unchecked = options["--out"] + ".unchecked";
        save_graph(unchecked, file);
        if (const auto problem = validate_for_serving(load_graph(unchecked), pairs)) {
            std::filesystem::remove(unchecked);
            std::cerr << "error: validation failed: " << *problem << '\n';
            return 3;
        }
        std::filesystem::rename(unchecked, options["--out"]);

        std::cout << "ways: " << report.ways << "\nsegments_missing_points: "
                  << report.missing_segments << "\ntotal_nodes: " << report.total_nodes
                  << "\ntotal_arcs: " << report.total_arcs
                  << "\nstrong_components: " << report.strong_components
                  << "\ncomponent_nodes: " << report.component_nodes
                  << "\ncomponent_arcs: " << report.component_arcs
                  << "\nkept_nodes: " << report.kept_nodes << "\nkept_arcs: " << report.kept_arcs
                  << "\nroads: " << report.roads << "\nshape_points: " << report.shape_points
                  << "\nkept_for_speed_change: " << report.kept_for_speed
                  << "\nmerge_checked: " << report.merge_checked
                  << "\nturn_restrictions_ignored: " << report.turn_restrictions
                  << "\nplaces: " << report.places.size()
                  << "\nvalidated_pairs: " << pairs
                  << "\nbuild_id: " << file.metadata.build_id << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return 3;
    }
}

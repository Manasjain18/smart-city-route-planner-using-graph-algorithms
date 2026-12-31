// The importer on a hand-written map.

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "router/engine.hpp"
#include "router/geo.hpp"
#include "router/osm_import.hpp"

namespace router {
namespace {

std::filesystem::path write_map(const std::string& name, std::string_view body) {
    const auto path = std::filesystem::temp_directory_path() / ("router_osm_" + name + ".osm");
    std::ofstream(path) << "<?xml version='1.0'?>\n<osm version='0.6'>\n" << body << "</osm>\n";
    return path;
}

// A two-way triangle 1-2-3, a one-way road to 4 that cannot be left, a
// residential street, and a way that refers to a point outside the file.
constexpr std::string_view kTown = R"(
<node id='1' lat='28.60' lon='77.20' version='1'/>
<node id='2' lat='28.60' lon='77.21' version='1'/>
<node id='3' lat='28.61' lon='77.21' version='1'/>
<node id='4' lat='28.61' lon='77.22' version='1'/>
<node id='5' lat='28.62' lon='77.22' version='1'/>
<way id='10' version='1'><nd ref='1'/><nd ref='2'/><nd ref='2'/><nd ref='3'/>
  <tag k='highway' v='primary'/></way>
<way id='11' version='1'><nd ref='3'/><nd ref='1'/><tag k='highway' v='tertiary'/></way>
<way id='12' version='1'><nd ref='3'/><nd ref='4'/>
  <tag k='highway' v='secondary'/><tag k='oneway' v='yes'/></way>
<way id='13' version='1'><nd ref='4'/><nd ref='5'/><tag k='highway' v='residential'/></way>
<way id='14' version='1'><nd ref='2'/><nd ref='99'/><tag k='highway' v='primary'/></way>
<node id='6' lat='28.605' lon='77.205' version='1'>
  <tag k='place' v='town'/><tag k='name' v='Local'/><tag k='name:en' v='Rampur'/></node>
<node id='7' lat='28.606' lon='77.206' version='1'>
  <tag k='place' v='city'/><tag k='name' v='Sitapur'/></node>
<node id='8' lat='28.607' lon='77.207' version='1'>
  <tag k='place' v='village'/><tag k='name' v='Too Small'/></node>
<relation id='20' version='1'><member type='way' ref='10' role='from'/>
  <member type='way' ref='12' role='to'/>
  <tag k='type' v='restriction'/><tag k='restriction' v='no_left_turn'/></relation>
<relation id='21' version='1'><member type='way' ref='13' role='from'/>
  <tag k='type' v='restriction'/><tag k='restriction' v='no_u_turn'/></relation>
)";

TEST(OsmImport, KeepsTheMainComponentWithDirectionsAndWeights) {
    OsmImportReport report;
    const Network network =
        import_osm(write_map("town", kTown), {.merge = false}, report);
    const Graph& g = network.graph;
    EXPECT_EQ(report.ways, 4U);
    EXPECT_EQ(report.turn_restrictions, 1U);  // the other starts on a residential street
    ASSERT_EQ(report.places.size(), 2U);
    EXPECT_EQ(report.places[0].name, "Rampur");
    EXPECT_EQ(report.places[0].kind, PlaceKind::town);
    EXPECT_EQ(report.places[1].name, "Sitapur");
    EXPECT_EQ(report.places[1].at, (Coordinate{286'060'000, 772'060'000}));
    EXPECT_EQ(report.missing_segments, 1U);
    EXPECT_EQ(report.total_nodes, 4U);
    EXPECT_EQ(report.total_arcs, 7U);
    EXPECT_EQ(report.strong_components, 2U);
    EXPECT_EQ(g.node_count(), 3U);
    EXPECT_EQ(g.arc_count(), 6U);
    ASSERT_TRUE(g.has_coordinates());
    for (NodeId v = 0; v < g.node_count(); ++v) {
        for (ArcId a = g.first_arc(v); a != g.end_arc(v); ++a) {
            const double metres =
                great_circle_m(g.coordinates()[v], g.coordinates()[g.arc(a).head]);
            EXPECT_GE(g.arc(a).length_dm, metres * 10);
            EXPECT_LT(g.arc(a).length_dm, metres * 10 + 1);
        }
    }
    const RoutingEngine engine(g);
    SearchWorkspace ws;
    for (NodeId s = 0; s < 3; ++s) {
        for (NodeId t = 0; t < 3; ++t) {
            EXPECT_TRUE(engine.route(s, t, Metric::time, Algorithm::astar, ws).found());
        }
    }
}

TEST(OsmImport, MergesPassThroughPointsIntoRoadShape) {
    // A two-way square with one corner where the road class changes, and a bend
    // that is only shape.
    constexpr std::string_view square = R"(
<node id='1' lat='28.60' lon='77.20' version='1'/>
<node id='2' lat='28.60' lon='77.21' version='1'/>
<node id='3' lat='28.61' lon='77.21' version='1'/>
<node id='4' lat='28.61' lon='77.20' version='1'/>
<way id='1' version='1'><nd ref='1'/><nd ref='2'/><nd ref='3'/><tag k='highway' v='primary'/></way>
<way id='2' version='1'><nd ref='3'/><nd ref='4'/><nd ref='1'/><tag k='highway' v='tertiary'/></way>
)";
    OsmImportReport report;
    const Network network =
        import_osm(write_map("square", square), {.merge_check_pairs = 16}, report);
    EXPECT_EQ(report.component_nodes, 4U);
    EXPECT_EQ(network.graph.node_count(), 2U);  // where the speed changes
    EXPECT_EQ(network.roads.road_count(), 2U);
    EXPECT_EQ(network.graph.arc_count(), 4U);
    EXPECT_EQ(report.shape_points, 2U);
    EXPECT_EQ(report.kept_for_speed, 2U);
    EXPECT_GE(report.merge_checked, 32U);
}

TEST(OsmImport, KeepsTheSameOneOfTwoEquallyLargeComponentsEveryTime) {
    // Two separate two-way roads of the same size.
    constexpr std::string_view twins = R"(
<node id='1' lat='28.60' lon='77.20' version='1'/>
<node id='2' lat='28.60' lon='77.21' version='1'/>
<node id='3' lat='28.70' lon='77.20' version='1'/>
<node id='4' lat='28.70' lon='77.21' version='1'/>
<way id='1' version='1'><nd ref='1'/><nd ref='2'/><tag k='highway' v='primary'/></way>
<way id='2' version='1'><nd ref='3'/><nd ref='4'/><tag k='highway' v='primary'/></way>
)";
    const auto path = write_map("twins", twins);
    OsmImportReport report;
    const Network first = import_osm(path, {}, report);
    EXPECT_EQ(report.strong_components, 2U);
    EXPECT_EQ(report.component_nodes, 2U);
    EXPECT_EQ(report.component_arcs, 2U);
    ASSERT_EQ(first.graph.node_count(), 2U);
    const Network second = import_osm(path, {}, report);
    EXPECT_EQ(first.graph.fingerprint(), second.graph.fingerprint());
    EXPECT_EQ(first.graph.coordinates()[0], second.graph.coordinates()[0]);
}

TEST(OsmImport, FailsClearly) {
    OsmImportReport report;
    EXPECT_THROW(static_cast<void>(import_osm("does_not_exist.osm", {}, report)), GraphError);
    EXPECT_THROW(static_cast<void>(import_osm(write_map("empty", ""), {}, report)), GraphError);
    EXPECT_THROW(static_cast<void>(import_osm(write_map("broken", "<way"), {}, report)), GraphError);
    constexpr std::string_view no_points =
        "<way id='1' version='1'><nd ref='1'/><nd ref='2'/><tag k='highway' v='trunk'/></way>";
    EXPECT_THROW(static_cast<void>(import_osm(write_map("nopoints", no_points), {}, report)),
                 GraphError);
}

}  // namespace
}  // namespace router

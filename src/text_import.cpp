#include "router/text_import.hpp"

#include <charconv>
#include <cmath>
#include <sstream>
#include <string>
#include <vector>

namespace router {
namespace {

// A typo in the node count must not ask for gigabytes of memory.
constexpr std::uint32_t kMaxTextNodes = 10'000'000;

[[noreturn]] void fail(std::size_t line, const std::string& what) {
    throw GraphError("line " + std::to_string(line) + ": " + what);
}

template <class T>
T parse(const std::string& text, std::size_t line) {
    T value{};
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || stop != end) fail(line, "bad number '" + text + "'");
    return value;
}

std::int32_t degrees(const std::string& text, double limit, std::size_t line) {
    const double value = parse<double>(text, line);
    if (!std::isfinite(value) || std::abs(value) > limit) fail(line, "coordinate out of range");
    return static_cast<std::int32_t>(std::llround(value * 1e7));
}

}  // namespace

Graph read_text_graph(std::istream& in) {
    bool have_nodes = false;
    std::uint32_t node_count = 0;
    std::vector<InputArc> arcs;
    std::vector<Coordinate> coordinates;
    std::vector<bool> placed;
    std::size_t placed_count = 0;
    RoadId road = 0;

    std::string text;
    for (std::size_t line = 1; std::getline(in, text); ++line) {
        std::istringstream words(text.substr(0, text.find('#')));
        std::vector<std::string> w;
        for (std::string word; words >> word;) w.push_back(word);
        if (w.empty()) continue;

        const auto expect = [&w, line](std::size_t arguments) {
            if (w.size() != arguments + 1) {
                fail(line, "'" + w[0] + "' takes " + std::to_string(arguments) + " values");
            }
        };
        const auto node = [&](const std::string& word) {
            const auto id = parse<NodeId>(word, line);
            if (id >= node_count) fail(line, "node " + word + " does not exist");
            return id;
        };

        if (w[0] == "nodes") {
            expect(1);
            if (have_nodes) fail(line, "'nodes' given twice");
            node_count = parse<std::uint32_t>(w[1], line);
            if (node_count > kMaxTextNodes) fail(line, "too many nodes for a text graph");
            have_nodes = true;
            coordinates.resize(node_count);
            placed.resize(node_count, false);
            continue;
        }
        if (!have_nodes) fail(line, "'nodes' must come first");

        if (w[0] == "coord") {
            expect(3);
            const NodeId v = node(w[1]);
            if (placed[v]) fail(line, "node already has coordinates");
            placed[v] = true;
            ++placed_count;
            coordinates[v] = {degrees(w[2], 90.0, line), degrees(w[3], 180.0, line)};
        } else if (w[0] == "arc" || w[0] == "road") {
            expect(4);
            const NodeId a = node(w[1]);
            const NodeId b = node(w[2]);
            const auto time = parse<Weight>(w[3], line);
            const auto length = parse<Weight>(w[4], line);
            arcs.push_back({a, b, time, length, road});
            if (w[0] == "road") arcs.push_back({b, a, time, length, road});
            ++road;
        } else {
            fail(line, "unknown statement '" + w[0] + "'");
        }
    }
    if (in.bad()) throw GraphError("could not read the graph text");
    if (!have_nodes) throw GraphError("missing 'nodes' statement");
    if (placed_count == 0) {
        coordinates.clear();
    } else if (placed_count != node_count) {
        throw GraphError("give coordinates for every node or for none");
    }
    return Graph::from_arcs(node_count, arcs, std::move(coordinates));
}

}  // namespace router

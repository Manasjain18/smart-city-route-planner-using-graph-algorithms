// Command-line front end. Parsing and printing only: routing lives in the library.

#include <charconv>
#include <chrono>
#include <cstdio>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "router/engine.hpp"
#include "router/serialization.hpp"
#include "router/synthetic.hpp"
#include "router/text_import.hpp"

namespace {

using namespace router;

enum ExitCode { kOk = 0, kNoRoute = 1, kUsage = 2, kBadData = 3 };

constexpr const char* kUsageText = R"(usage:
  router_cli generate  --width W --height H [--seed S] --out FILE   synthetic grid
  router_cli import    --text FILE --out FILE [--source-date D]
  router_cli landmarks --graph FILE [--count 4] [--metric time|distance]
  router_cli info      --graph FILE
  router_cli route     --graph FILE --from ID --to ID
                       [--metric time|distance] [--algorithm dijkstra|astar|alt]
exit codes: 0 ok, 1 no route, 2 bad usage, 3 bad or unreadable data
)";

class UsageError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

/// "--name value" pairs. Every option must be asked for, or done() rejects it.
class Options {
public:
    Options(int argc, char** argv) {
        for (int i = 2; i < argc; i += 2) {
            const std::string name = argv[i];
            if (name.rfind("--", 0) != 0 || i + 1 >= argc) {
                throw UsageError("expected '--name value', got '" + name + "'");
            }
            if (!values_.emplace(name.substr(2), argv[i + 1]).second) {
                throw UsageError(name + " given twice");
            }
        }
    }

    std::string text(const std::string& name, const std::string& fallback) {
        const auto found = values_.find(name);
        if (found == values_.end()) return fallback;
        const std::string value = found->second;
        values_.erase(found);
        return value;
    }

    std::string required(const std::string& name) {
        if (!values_.contains(name)) throw UsageError("missing --" + name);
        return text(name, "");
    }

    static std::uint64_t to_number(const std::string& name, const std::string& value) {
        std::uint64_t result = 0;
        const char* end = value.data() + value.size();
        const auto [stop, error] = std::from_chars(value.data(), end, result);
        if (error != std::errc{} || stop != end) {
            throw UsageError("--" + name + " needs a non-negative integer");
        }
        return result;
    }

    std::uint64_t number(const std::string& name) { return to_number(name, required(name)); }
    std::uint64_t number(const std::string& name, std::uint64_t fallback) {
        return to_number(name, text(name, std::to_string(fallback)));
    }

    void done() const {
        if (!values_.empty()) throw UsageError("unknown option --" + values_.begin()->first);
    }

private:
    std::map<std::string, std::string> values_;
};

Metric parse_metric(const std::string& name) {
    if (name == "time") return Metric::time;
    if (name == "distance") return Metric::distance;
    throw UsageError("metric must be time or distance");
}

Algorithm parse_algorithm(const std::string& name) {
    if (name == "dijkstra") return Algorithm::dijkstra;
    if (name == "astar") return Algorithm::astar;
    if (name == "alt") return Algorithm::alt;
    throw UsageError("algorithm must be dijkstra, astar or alt");
}

NodeId node_id(Options& options, const std::string& name) {
    const std::uint64_t value = options.number(name);
    if (value >= kNoNode) throw UsageError("--" + name + " is not a valid node ID");
    return static_cast<NodeId>(value);
}

int generate(Options& options) {
    GridOptions grid;
    grid.width = options.number("width");
    grid.height = options.number("height");
    grid.seed = options.number("seed", 1);
    const std::string out = options.required("out");
    options.done();

    GraphFile file;
    Network network = network_from_graph(make_grid_graph(grid));
    file.graph = network.graph;
    file.roads = network.roads;
    file.metadata.build_id = "synthetic-seed-" + std::to_string(grid.seed);
    file.metadata.description = "SYNTHETIC grid; not real road data";
    save_graph(out, file);
    std::cout << "wrote " << out << ": " << file.graph.node_count() << " nodes, "
              << file.graph.arc_count() << " arcs (synthetic)\n";
    return kOk;
}

int import(Options& options) {
    const std::string source = options.required("text");
    const std::string out = options.required("out");
    const std::string date = options.text("source-date", "");
    options.done();

    std::ifstream in(source);
    if (!in) throw GraphError("cannot open " + source);
    GraphFile file;
    file.graph = read_text_graph(in);
    if (file.graph.has_coordinates()) {
        Network network = network_from_graph(file.graph);
        file.graph = network.graph;
        file.roads = network.roads;
    }
    file.metadata.source_date = date;
    file.metadata.description = "imported from text";
    save_graph(out, file);
    std::cout << "wrote " << out << ": " << file.graph.node_count() << " nodes, "
              << file.graph.arc_count() << " arcs\n";
    return kOk;
}

int landmarks(Options& options) {
    const std::string path = options.required("graph");
    const std::uint64_t count = options.number("count", 4);
    const Metric metric = parse_metric(options.text("metric", "time"));
    options.done();
    if (count == 0 || count > kMaxLandmarks) throw UsageError("--count must be 1 to 64");

    GraphFile file = load_graph(path);
    const auto chosen = select_landmarks_farthest(file.graph, metric, count);
    if (chosen.empty()) throw GraphError("the graph has no arcs to place landmarks on");
    LandmarkTable table = build_landmarks(file.graph, metric, chosen);
    std::erase_if(file.landmarks,
                  [metric](const LandmarkTable& t) { return t.metric() == metric; });
    file.landmarks.push_back(std::move(table));
    save_graph(path, file);

    std::cout << "added " << chosen.size() << " " << to_string(metric) << " landmarks:";
    for (const NodeId v : chosen) std::cout << ' ' << v;
    std::cout << '\n';
    return kOk;
}

int info(Options& options) {
    const std::string path = options.required("graph");
    options.done();
    const GraphFile file = load_graph(path);
    std::cout << "description: " << file.metadata.description
              << "\nsource date: " << file.metadata.source_date
              << "\nbuild id:    " << file.metadata.build_id
              << "\nnodes:       " << file.graph.node_count()
              << "\narcs:        " << file.graph.arc_count()
              << "\nroads:       " << file.roads.road_count()
              << "\nshape points: " << file.roads.points().size()
              << "\ncoordinates: " << (file.graph.has_coordinates() ? "yes" : "no")
              << "\nlandmarks:   ";
    if (file.landmarks.empty()) std::cout << "none";
    for (const LandmarkTable& t : file.landmarks) {
        std::cout << t.count() << " for " << to_string(t.metric()) << "  ";
    }
    std::cout << "\nplaces:      " << file.places.size();
    std::cout << '\n';
    return kOk;
}

int route(Options& options) {
    const std::string path = options.required("graph");
    const NodeId from = node_id(options, "from");
    const NodeId to = node_id(options, "to");
    const Metric metric = parse_metric(options.text("metric", "time"));
    const Algorithm algorithm = parse_algorithm(options.text("algorithm", "dijkstra"));
    options.done();

    GraphFile file = load_graph(path);
    RoutingEngine engine(std::move(file.graph));
    for (const LandmarkTable& table : file.landmarks) engine.set_landmarks(table);

    SearchWorkspace ws;
    const auto start = std::chrono::steady_clock::now();
    const Route result = engine.route(from, to, metric, algorithm, ws);
    const std::chrono::duration<double, std::milli> elapsed =
        std::chrono::steady_clock::now() - start;

    std::cout << "algorithm: " << to_string(algorithm) << "\nmetric:    " << to_string(metric)
              << "\nsettled:   " << result.stats.settled << " nodes\n";
    std::printf("search:    %.3f ms\n", elapsed.count());
    if (!result.found()) {
        std::cout << "no route from " << from << " to " << to << '\n';
        return kNoRoute;
    }
    std::uint64_t time_ms = 0;
    std::uint64_t length_dm = 0;
    for (const ArcId a : result.arcs) {
        time_ms += engine.graph().arc(a).time_ms;
        length_dm += engine.graph().arc(a).length_dm;
    }
    std::printf("cost:      %llu\ntime:      %.1f s\ndistance:  %.3f km\npath:     ",
                static_cast<unsigned long long>(result.cost),
                static_cast<double>(time_ms) / 1000.0, static_cast<double>(length_dm) / 10'000.0);
    std::fflush(stdout);
    constexpr std::size_t kShown = 30;
    const std::size_t n = result.nodes.size();
    for (std::size_t i = 0; i < n; ++i) {
        if (n > kShown && i == kShown / 2) {
            std::cout << " ...";
            i = n - kShown / 2;
        }
        std::cout << ' ' << result.nodes[i];
    }
    std::cout << "  (" << n << " nodes)\n";
    return kOk;
}

int run(int argc, char** argv) {
    if (argc < 2) throw UsageError("no command");
    const std::string command = argv[1];
    if (command == "help" || command == "--help") {
        std::cout << kUsageText;
        return kOk;
    }
    Options options(argc, argv);
    if (command == "generate") return generate(options);
    if (command == "import") return import(options);
    if (command == "landmarks") return landmarks(options);
    if (command == "info") return info(options);
    if (command == "route") return route(options);
    throw UsageError("unknown command '" + command + "'");
}

}  // namespace

int main(int argc, char** argv) {
    try {
        return run(argc, argv);
    } catch (const UsageError& error) {
        std::cerr << "error: " << error.what() << '\n' << kUsageText;
        return kUsage;
    } catch (const std::out_of_range& error) {
        std::cerr << "error: " << error.what() << '\n';
        return kUsage;
    } catch (const std::exception& error) {
        std::cerr << "error: " << error.what() << '\n';
        return kBadData;
    }
}

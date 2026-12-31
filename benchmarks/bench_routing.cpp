// Compares Dijkstra, straight-line A* and ALT on identical query pairs over
// SYNTHETIC grid graphs. Prints Markdown. Results say nothing about India.
//
// usage: router_bench [--sizes 100,300,1000] [--queries 1000] [--landmarks 4] [--seed 1]

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <string>
#include <vector>

#include "router/engine.hpp"
#include "router/synthetic.hpp"

namespace {

using namespace router;
using Clock = std::chrono::steady_clock;

struct Settings {
    std::vector<std::size_t> sides{100, 300, 1000};
    std::size_t queries = 1000;
    std::size_t landmarks = 4;
    std::uint64_t seed = 1;
};

[[noreturn]] void usage() {
    std::fputs(
        "usage: router_bench [--sizes 100,300] [--queries N] [--landmarks K] [--seed S]\n",
        stderr);
    std::exit(2);
}

std::uint64_t number(const std::string& text) {
    std::uint64_t value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || stop != end || value == 0) usage();
    return value;
}

Settings parse(int argc, char** argv) {
    Settings s;
    for (int i = 1; i < argc; i += 2) {
        if (i + 1 >= argc) usage();
        const std::string name = argv[i];
        const std::string value = argv[i + 1];
        if (name == "--queries") {
            s.queries = number(value);
        } else if (name == "--landmarks") {
            s.landmarks = number(value);
        } else if (name == "--seed") {
            s.seed = number(value);
        } else if (name == "--sizes") {
            s.sides.clear();
            for (std::size_t start = 0; start <= value.size();) {
                const std::size_t comma = std::min(value.find(',', start), value.size());
                s.sides.push_back(number(value.substr(start, comma - start)));
                start = comma + 1;
            }
        } else {
            usage();
        }
    }
    return s;
}

double seconds_since(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

double mib(std::size_t bytes) { return static_cast<double>(bytes) / (1024.0 * 1024.0); }

/// A field such as VmRSS or VmHWM from /proc/self/status in MiB; -1 if unavailable.
double process_mib(const std::string& field) {
    std::ifstream status("/proc/self/status");
    for (std::string line; std::getline(status, line);) {
        if (line.rfind(field + ":", 0) == 0) {
            return std::strtod(line.c_str() + field.size() + 1, nullptr) / 1024.0;
        }
    }
    return -1;
}

/// Nearest-rank percentile.
template <class T>
T percentile(std::vector<T> values, int p) {
    std::sort(values.begin(), values.end());
    const std::size_t rank = (values.size() * static_cast<std::size_t>(p) + 99) / 100;
    return values[rank == 0 ? 0 : rank - 1];
}

struct Query {
    NodeId source;
    NodeId target;
};

/// "anywhere": two independent nodes. "nearby": within 20 grid steps each way.
std::vector<Query> make_queries(std::size_t side, std::size_t count, bool nearby, Random& random) {
    std::vector<Query> queries(count);
    constexpr std::size_t kReach = 20;
    const auto near = [&](std::size_t at) {
        const std::size_t low = at > kReach ? at - kReach : 0;
        const std::size_t high = std::min(side - 1, at + kReach);
        return low + random.below(high - low + 1);
    };
    for (Query& q : queries) {
        const std::size_t x = random.below(side);
        const std::size_t y = random.below(side);
        const std::size_t tx = nearby ? near(x) : random.below(side);
        const std::size_t ty = nearby ? near(y) : random.below(side);
        q = {static_cast<NodeId>(y * side + x), static_cast<NodeId>(ty * side + tx)};
    }
    return queries;
}

struct Measured {
    std::vector<double> ms;
    std::vector<std::size_t> settled;
    std::vector<Cost> costs;
};

Measured measure(const RoutingEngine& engine, const std::vector<Query>& queries, Metric metric,
                 Algorithm algorithm, SearchWorkspace& ws) {
    // Untimed warm-up, so the first algorithm does not pay for cold memory.
    for (std::size_t i = 0; i < std::min<std::size_t>(queries.size(), 20); ++i) {
        static_cast<void>(
            engine.route(queries[i].source, queries[i].target, metric, algorithm, ws));
    }
    Measured m;
    for (const Query& q : queries) {
        const auto start = Clock::now();
        const Route r = engine.route(q.source, q.target, metric, algorithm, ws);
        m.ms.push_back(seconds_since(start) * 1000);
        m.settled.push_back(r.stats.settled);
        m.costs.push_back(r.cost);
    }
    return m;
}

/// Returns the number of queries whose cost differed from Dijkstra's.
std::size_t run_size(std::size_t side, const Settings& settings) {
    auto start = Clock::now();
    GridOptions options;
    options.width = side;
    options.height = side;
    options.seed = settings.seed;
    Graph graph = make_grid_graph(options);
    const double generate_s = seconds_since(start);

    std::vector<LandmarkTable> tables;
    std::array<double, 2> preprocess_s{};
    for (const Metric metric : {Metric::time, Metric::distance}) {
        start = Clock::now();
        const auto chosen = select_landmarks_farthest(graph, metric, settings.landmarks);
        tables.push_back(build_landmarks(graph, metric, chosen));
        preprocess_s[static_cast<std::size_t>(metric)] = seconds_since(start);
    }
    const std::size_t graph_bytes = graph.memory_bytes();
    const std::size_t table_bytes = tables.front().memory_bytes();
    RoutingEngine engine(std::move(graph));
    for (LandmarkTable& t : tables) engine.set_landmarks(std::move(t));

    std::printf("\n## SYNTHETIC grid %zu x %zu: %zu nodes, %zu arcs\n\n", side, side,
                engine.graph().node_count(), engine.graph().arc_count());
    std::printf("Generated in %.2f s. Landmark selection and tables: time %.2f s, distance %.2f s.\n",
                generate_s, preprocess_s[0], preprocess_s[1]);
    std::printf("Graph arrays %.1f MiB; %zu landmarks %.1f MiB per metric.\n",
                mib(graph_bytes), settings.landmarks, mib(table_bytes));

    std::size_t mismatches = 0;
    SearchWorkspace ws;
    Random random(settings.seed + side);
    for (const bool nearby : {true, false}) {
        const auto queries = make_queries(side, settings.queries, nearby, random);
        for (const Metric metric : {Metric::time, Metric::distance}) {
            std::printf("\n%s pairs, %s metric, %zu queries\n\n",
                        nearby ? "Nearby" : "Anywhere", std::string(to_string(metric)).c_str(),
                        queries.size());
            std::printf(
                "| algorithm | median ms | p95 ms | median settled | p95 settled | mismatches |\n"
                "|---|---|---|---|---|---|\n");
            std::vector<Cost> reference;
            for (const Algorithm a : {Algorithm::dijkstra, Algorithm::astar, Algorithm::alt}) {
                const Measured m = measure(engine, queries, metric, a, ws);
                if (a == Algorithm::dijkstra) reference = m.costs;
                std::size_t wrong = 0;
                for (std::size_t i = 0; i < queries.size(); ++i) {
                    wrong += m.costs[i] != reference[i];
                }
                mismatches += wrong;
                std::printf("| %s | %.3f | %.3f | %zu | %zu | %zu |\n",
                            std::string(to_string(a)).c_str(), percentile(m.ms, 50),
                            percentile(m.ms, 95), percentile(m.settled, 50),
                            percentile(m.settled, 95), wrong);
            }
            const auto unreachable = std::count(reference.begin(), reference.end(), kUnreachable);
            std::printf("\nUnreachable pairs in this set: %td.\n", unreachable);
        }
    }
    std::printf("\nProcess memory with this graph loaded: %.0f MiB resident, %.0f MiB peak so far.\n",
                process_mib("VmRSS"), process_mib("VmHWM"));
    std::fflush(stdout);
    return mismatches;
}

}  // namespace

int main(int argc, char** argv) {
    const Settings settings = parse(argc, argv);
    std::printf("# Routing benchmark (SYNTHETIC data only)\n\nSeed %llu, one thread.",
                static_cast<unsigned long long>(settings.seed));
#ifdef __VERSION__
    std::printf(" Compiler %s.", __VERSION__);
#endif
#ifndef NDEBUG
    std::printf("\n\n**WARNING: not an optimised build. Timings are meaningless.**");
#endif
    std::printf("\n");
    std::size_t mismatches = 0;
    try {
        for (const std::size_t side : settings.sides) mismatches += run_size(side, settings);
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 3;
    }
    std::printf("\nTotal mismatches against Dijkstra: %zu\n", mismatches);
    return mismatches == 0 ? 0 : 1;
}

// Benchmarks a graph FILE: place-to-place queries through RoutingEngine, with and
// without closures. Every algorithm's cost is compared with Dijkstra's on the
// same query. Prints Markdown.
//
// usage: router_bench_graph --graph FILE [--queries 1000] [--seed 1]

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <numbers>
#include <optional>
#include <string>
#include <vector>

#include "router/engine.hpp"
#include "router/geo.hpp"
#include "router/serialization.hpp"
#include "router/synthetic.hpp"

namespace {

using namespace router;
using Clock = std::chrono::steady_clock;

double milliseconds_since(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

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
    if (values.empty()) return T{};
    std::sort(values.begin(), values.end());
    const std::size_t rank = (values.size() * static_cast<std::size_t>(p) + 99) / 100;
    return values[rank == 0 ? 0 : rank - 1];
}

struct Query {
    RoadPoint from;
    RoadPoint to;
};

struct Set {
    std::string name;
    std::vector<Query> queries;
};

class Sampler {
public:
    Sampler(const GraphFile& file, std::uint64_t seed) : file_(file), random_(seed) {}

    RoadPoint anywhere() {
        return {static_cast<RoadId>(random_.below(file_.roads.road_count())), random_.unit()};
    }

    /// The place on a road nearest to a coordinate, if one is within 5 km.
    std::optional<RoadPoint> near(Coordinate c) {
        const auto snap = file_.index.nearest(file_.graph, file_.roads, c, 5000);
        if (!snap) return std::nullopt;
        return RoadPoint{snap->road, snap->fraction};
    }

    /// Pairs whose straight-line separation lies in [low_km, high_km).
    Set band(double low_km, double high_km, std::size_t count) {
        Set set{std::to_string(static_cast<int>(low_km)) + " to " +
                    std::to_string(static_cast<int>(high_km)) + " km apart",
                {}};
        for (std::size_t tries = 0; set.queries.size() < count && tries < 100 * count; ++tries) {
            const RoadPoint from = anywhere();
            const Coordinate a = where(from);
            const double km = low_km + random_.unit() * (high_km - low_km);
            const double bearing = random_.unit() * 2 * std::numbers::pi;
            const double lat = a.lat_e7 / 1e7 + km / 111.2 * std::cos(bearing);
            const double lon = a.lon_e7 / 1e7 + km / 111.2 * std::sin(bearing) /
                                                    std::cos(a.lat_e7 / 1e7 * std::numbers::pi / 180);
            if (std::abs(lat) > 89 || std::abs(lon) > 179) continue;
            const auto to = near({static_cast<std::int32_t>(lat * 1e7),
                                  static_cast<std::int32_t>(lon * 1e7)});
            if (!to) continue;
            const double got = great_circle_m(a, where(*to)) / 1000;
            if (got >= low_km && got < high_km) set.queries.push_back({from, *to});
        }
        return set;
    }

    Set cities(std::size_t count) {
        std::vector<RoadPoint> points;
        for (const Place& place : file_.places) {
            if (place.kind != PlaceKind::city) continue;
            if (const auto p = near(place.at)) points.push_back(*p);
        }
        Set set{"city to city (" + std::to_string(points.size()) + " cities)", {}};
        while (points.size() > 1 && set.queries.size() < count) {
            const std::size_t a = random_.below(points.size());
            const std::size_t b = random_.below(points.size());
            if (a != b) set.queries.push_back({points[a], points[b]});
        }
        return set;
    }

    Coordinate where(RoadPoint p) const {
        const auto line = file_.roads.line(file_.graph, p.road);
        return slice_line(line, p.fraction, p.fraction).front();
    }

    Random& random() { return random_; }

private:
    const GraphFile& file_;
    Random random_;
};

/// The nearest road found by checking every segment: the reference for the index.
/// Returns the distance on the same flat map the index uses, in coordinate units.
double nearest_by_brute_force(const GraphFile& file, Coordinate q, double limit_units) {
    const double shrink = std::max(0.0, std::cos(q.lat_e7 * 1e-7 * std::numbers::pi / 180));
    double best = limit_units * limit_units;
    for (RoadId r = 0; r < file.roads.road_count(); ++r) {
        const Road& road = file.roads.road(r);
        const auto shape = file.roads.shape(r);
        Coordinate a = file.graph.coordinates()[road.from];
        for (std::size_t i = 0; i <= shape.size(); ++i) {
            const Coordinate b =
                i < shape.size() ? shape[i] : file.graph.coordinates()[road.to];
            const double ax = (static_cast<double>(a.lon_e7) - q.lon_e7) * shrink;
            const double ay = static_cast<double>(a.lat_e7) - q.lat_e7;
            const double dx = (static_cast<double>(b.lon_e7) - a.lon_e7) * shrink;
            const double dy = static_cast<double>(b.lat_e7) - a.lat_e7;
            const double squared = dx * dx + dy * dy;
            const double t =
                squared > 0 ? std::clamp(-(ax * dx + ay * dy) / squared, 0.0, 1.0) : 0.0;
            const double px = ax + t * dx;
            const double py = ay + t * dy;
            best = std::min(best, px * px + py * py);
            a = b;
        }
    }
    return std::sqrt(best);
}

/// Times snapping for points scattered around roads, and checks some of them
/// against brute force. Returns the number that disagree.
std::size_t snapping(const GraphFile& file, Sampler& sample, std::size_t count) {
    constexpr double kUnitsPerMetre = 1.0 / (6'371'008.8 * 1e-7 * std::numbers::pi / 180);
    std::printf("\n## Nearest road\n\n");
    std::printf("| points scattered within | queries | median us | p95 us | p99 us | found |\n");
    std::printf("|---|---|---|---|---|---|\n");
    std::size_t mismatches = 0;
    std::size_t checked = 0;
    for (const double spread_m : {20.0, 500.0, 5000.0, 50'000.0}) {
        std::vector<Coordinate> points;
        for (std::size_t i = 0; i < count; ++i) {
            const Coordinate c = sample.where(sample.anywhere());
            const auto jitter = [&] {
                return static_cast<std::int32_t>((sample.random().unit() * 2 - 1) * spread_m *
                                                 kUnitsPerMetre);
            };
            points.push_back({c.lat_e7 + jitter(), c.lon_e7 + jitter()});
        }
        std::vector<double> us;
        std::size_t found = 0;
        for (const Coordinate p : points) {
            const auto start = Clock::now();
            const auto snap = file.index.nearest(file.graph, file.roads, p, 5000);
            us.push_back(milliseconds_since(start) * 1000);
            found += snap.has_value();
        }
        std::printf("| %.0f m | %zu | %.1f | %.1f | %.1f | %zu |\n", spread_m, count,
                    percentile(us, 50), percentile(us, 95), percentile(us, 99), found);

        for (std::size_t i = 0; i < std::min<std::size_t>(count, 50); ++i, ++checked) {
            const Coordinate p = points[i];
            const double limit = 5000 * kUnitsPerMetre;
            const double expected = nearest_by_brute_force(file, p, limit);
            const auto snap = file.index.nearest(file.graph, file.roads, p, 5000);
            if (!snap) {
                mismatches += expected < limit;
                continue;
            }
            // Measure the reported point on the same flat map.
            const double shrink =
                std::max(0.0, std::cos(p.lat_e7 * 1e-7 * std::numbers::pi / 180));
            const double got = std::hypot(
                (static_cast<double>(snap->point.lon_e7) - p.lon_e7) * shrink,
                static_cast<double>(snap->point.lat_e7) - p.lat_e7);
            mismatches += std::abs(got - expected) > 2;  // the point is rounded
        }
    }
    std::printf("\nChecked against every segment: %zu queries, %zu mismatches.\n", checked,
                mismatches);
    return mismatches;
}

/// Runs one set under one metric and closure state; returns mismatches.
std::size_t run(const RoutingEngine& engine, const Set& set, Metric metric,
                const ClosureSnapshot* closures, SearchWorkspace& ws) {
    if (set.queries.empty()) return 0;
    std::printf("\n### %s, %s metric, %zu queries\n\n", set.name.c_str(),
                std::string(to_string(metric)).c_str(), set.queries.size());
    std::printf(
        "| algorithm | median ms | p95 ms | p99 ms | max ms | median settled | p95 settled | "
        "mismatches |\n|---|---|---|---|---|---|---|---|\n");
    std::vector<Cost> reference;
    std::vector<double> km;
    std::size_t mismatches = 0;
    for (const Algorithm algorithm : {Algorithm::dijkstra, Algorithm::astar, Algorithm::alt}) {
        if (algorithm == Algorithm::alt && engine.landmarks(metric) == nullptr) continue;
        std::vector<double> ms;
        std::vector<std::size_t> settled;
        std::size_t wrong = 0;
        for (std::size_t i = 0; i < std::min<std::size_t>(set.queries.size(), 5); ++i) {
            static_cast<void>(engine.between(set.queries[i].from, set.queries[i].to, metric,
                                             algorithm, ws, closures));  // warm-up
        }
        for (std::size_t i = 0; i < set.queries.size(); ++i) {
            const Query& q = set.queries[i];
            const auto start = Clock::now();
            const Trip trip = engine.between(q.from, q.to, metric, algorithm, ws, closures);
            ms.push_back(milliseconds_since(start));
            settled.push_back(trip.stats.settled);
            if (algorithm == Algorithm::dijkstra) {
                reference.push_back(trip.cost);
                if (trip.found()) km.push_back(static_cast<double>(trip.length_dm) / 10'000);
            } else {
                wrong += trip.cost != reference[i];
            }
        }
        mismatches += wrong;
        std::printf("| %s | %.2f | %.2f | %.2f | %.2f | %zu | %zu | %zu |\n",
                    std::string(to_string(algorithm)).c_str(), percentile(ms, 50),
                    percentile(ms, 95), percentile(ms, 99), percentile(ms, 100),
                    percentile(settled, 50), percentile(settled, 95), wrong);
        std::fflush(stdout);
    }
    std::printf("\nRoute length: median %.0f km, longest %.0f km. No route: %td.\n",
                percentile(km, 50), percentile(km, 100),
                std::count(reference.begin(), reference.end(), kUnreachable));
    return mismatches;
}

std::uint64_t number(const std::string& text) {
    std::uint64_t value = 0;
    const char* end = text.data() + text.size();
    const auto [stop, error] = std::from_chars(text.data(), end, value);
    if (error != std::errc{} || stop != end || value == 0) {
        std::fputs("bad number\n", stderr);
        std::exit(2);
    }
    return value;
}

}  // namespace

int main(int argc, char** argv) {
    std::string path;
    std::size_t count = 1000;
    std::uint64_t seed = 1;
    for (int i = 1; i + 1 < argc; i += 2) {
        const std::string name = argv[i];
        if (name == "--graph") path = argv[i + 1];
        else if (name == "--queries") count = number(argv[i + 1]);
        else if (name == "--seed") seed = number(argv[i + 1]);
        else path.clear();
    }
    if (path.empty() || argc % 2 == 0) {
        std::fputs("usage: router_bench_graph --graph FILE [--queries N] [--seed S]\n", stderr);
        return 2;
    }
    try {
        auto start = Clock::now();
        const GraphFile file = load_graph(path, Verify::structure);
        const double load_ms = milliseconds_since(start);
        if (file.roads.empty()) throw GraphError("this graph has no roads");

        start = Clock::now();
        RoutingEngine engine(file.graph, file.roads);
        for (const LandmarkTable& table : file.landmarks) engine.set_landmarks(table);
        const double engine_ms = milliseconds_since(start);

        std::printf("# Graph benchmark\n\n");
        std::printf("Graph: %s, build %s, data %s. %zu nodes, %zu arcs, %zu roads.\n",
                    file.metadata.description.c_str(), file.metadata.build_id.c_str(),
                    file.metadata.source_date.c_str(), file.graph.node_count(),
                    file.graph.arc_count(), file.roads.road_count());
        std::printf("Loaded in %.0f ms (structure check), engine ready in %.0f ms. ", load_ms,
                    engine_ms);
        std::printf("Seed %llu, one thread.", static_cast<unsigned long long>(seed));
#ifdef __VERSION__
        std::printf(" Compiler %s.", __VERSION__);
#endif
#ifndef NDEBUG
        std::printf("\n\n**WARNING: not an optimised build. Timings are meaningless.**");
#endif
        std::printf("\n");

        Sampler sample(file, seed);
        std::size_t mismatches = snapping(file, sample, count);
        std::vector<Set> sets;
        Set random{"random places", {}};
        while (random.queries.size() < count) {
            random.queries.push_back({sample.anywhere(), sample.anywhere()});
        }
        sets.push_back(std::move(random));
        sets.push_back(sample.cities(count));
        const std::size_t band = std::max<std::size_t>(count / 4, 1);
        sets.push_back(sample.band(0, 10, band));
        sets.push_back(sample.band(10, 100, band));
        sets.push_back(sample.band(100, 500, band));
        sets.push_back(sample.band(500, 2000, band));

        SearchWorkspace ws;
        std::printf("\n## No closures\n");
        for (const Set& set : sets) mismatches += run(engine, set, Metric::time, nullptr, ws);
        mismatches += run(engine, sets[0], Metric::distance, nullptr, ws);

        // Scattered: 500 random roads closed, 500 slowed.
        ClosureStore scattered(file.roads.road_count());
        std::vector<RoadChange> changes;
        for (int i = 0; i < 1000; ++i) {
            changes.push_back({sample.anywhere().road,
                               i % 2 == 0 ? kClosed : static_cast<RoadFactor>(3 * kNormal)});
        }
        scattered.apply(changes);
        std::printf("\n## Scattered closures: %zu roads closed or slowed\n",
                    scattered.current()->affected().size());
        mismatches += run(engine, sets[0], Metric::time, scattered.current().get(), ws);
        mismatches += run(engine, sets[1], Metric::time, scattered.current().get(), ws);

        // Regional: everything within 100 km of Mumbai slowed four-fold, within
        // 30 km closed.
        ClosureStore flood(file.roads.road_count());
        const Coordinate centre{190'760'000, 728'777'000};
        changes.clear();
        for (RoadId r = 0; r < file.roads.road_count(); ++r) {
            const double metres =
                great_circle_m(centre, file.graph.coordinates()[file.roads.road(r).from]);
            if (metres < 30'000) {
                changes.push_back({r, kClosed});
            } else if (metres < 100'000) {
                changes.push_back({r, static_cast<RoadFactor>(4 * kNormal)});
            }
        }
        if (!changes.empty()) {
            flood.apply(changes);
            std::printf("\n## Regional closure around Mumbai: %zu roads closed or slowed\n",
                        flood.current()->affected().size());
            mismatches += run(engine, sets[1], Metric::time, flood.current().get(), ws);
            mismatches += run(engine, sets[4], Metric::time, flood.current().get(), ws);
        }

        std::printf("\nProcess memory: %.0f MiB resident, %.0f MiB peak.\n", process_mib("VmRSS"),
                    process_mib("VmHWM"));
        std::printf("\nTotal mismatches against Dijkstra: %zu\n", mismatches);
        return mismatches == 0 ? 0 : 1;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "error: %s\n", error.what());
        return 3;
    }
}

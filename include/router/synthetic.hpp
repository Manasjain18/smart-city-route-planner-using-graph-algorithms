#pragma once

#include <cstddef>
#include <cstdint>
#include <random>

#include "router/graph.hpp"

namespace router {

/// Repeatable random numbers. std::mt19937_64's output is fixed by the standard;
/// the standard distributions are not, so they are avoided.
class Random {
public:
    explicit Random(std::uint64_t seed) : engine_(seed) {}
    /// Uniform enough in [0, bound) for test data. bound must be positive.
    std::uint64_t below(std::uint64_t bound) { return engine_() % bound; }
    double unit() { return static_cast<double>(engine_() >> 11) * 0x1.0p-53; }

private:
    std::mt19937_64 engine_;
};

struct GridOptions {
    std::size_t width = 100;
    std::size_t height = 100;
    std::uint64_t seed = 1;
    double missing_fraction = 0.08;  ///< streets left out
    double one_way_fraction = 0.10;  ///< streets (not highways) that are one-way
    std::size_t highway_every = 16;  ///< every n-th row and column is fast; 0 for none
};

/// A SYNTHETIC road-like graph: a jittered grid with invented speeds, placed near
/// central India only so that coordinates are plausible. It says nothing about
/// real roads. Some nodes may be unreachable. Throws GraphError on bad options.
[[nodiscard]] Graph make_grid_graph(const GridOptions& options);

}  // namespace router

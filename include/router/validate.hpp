#pragma once

#include <cstddef>
#include <optional>
#include <string>

#include "router/serialization.hpp"

namespace router {

/// Checks a graph file fit for serving: one strongly connected component, and on
/// `pairs` repeatable random node pairs, and as many random places partway along
/// roads, a route exists and every available algorithm agrees on its cost for
/// both metrics. Returns the first problem
/// found, or nullopt. These are consistency checks: they cannot tell whether the
/// map data itself is right.
[[nodiscard]] std::optional<std::string> validate_for_serving(const GraphFile& file,
                                                              std::size_t pairs);

}  // namespace router

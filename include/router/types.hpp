#pragma once

#include <cstdint>
#include <limits>
#include <stdexcept>

namespace router {

using NodeId = std::uint32_t;
using ArcId = std::uint32_t;
using RoadId = std::uint32_t;

/// Cost of one arc. Time is in milliseconds, length in decimetres. Integers keep
/// every algorithm's answer exactly comparable.
using Weight = std::uint32_t;

/// Cost of a path. 64 bits cannot overflow: fewer than 2^32 arcs of under 2^32 each.
using Cost = std::uint64_t;

inline constexpr NodeId kNoNode = std::numeric_limits<NodeId>::max();
inline constexpr ArcId kNoArc = std::numeric_limits<ArcId>::max();
inline constexpr Cost kUnreachable = std::numeric_limits<Cost>::max();

enum class Metric : std::uint32_t { time = 0, distance = 1 };

/// Thrown when graph or landmark input breaks an invariant.
class GraphError : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

}  // namespace router

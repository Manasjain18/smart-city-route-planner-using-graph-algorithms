// Finds the point on a road nearest to a coordinate.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "router/graph.hpp"
#include "router/road_network.hpp"

namespace router {

struct RoadSnap {
    RoadId road = 0;
    double fraction = 0;  ///< position along the road's length, 0 at from, 1 at to
    Coordinate point;     ///< the nearest point on the road
    double distance_m = 0;
};

/// A static, packed R-tree over short runs of road segments.
///
/// Runs of up to kRun consecutive segments are sorted along a Hilbert curve and
/// grouped kFanout at a time, level by level, keeping only a bounding box per
/// group. Built offline, stored in the graph file and used where it lies.
///
/// Distance is measured on a locally flat map (longitude shrunk by the cosine of
/// the query's latitude), accurate over snapping distances; it does not wrap at
/// 180 degrees. Query cost is about O(log n) plus the runs near the point.
class RoadIndex {
public:
    static constexpr std::size_t kRun = 8;
    static constexpr std::size_t kFanout = 16;

    struct Entry {
        RoadId road;
        std::uint32_t first_segment;
    };
    struct Box {
        std::int32_t min_lat, min_lon, max_lat, max_lon;
    };

    RoadIndex() = default;
    RoadIndex(const RoadIndex&) = default;
    RoadIndex& operator=(const RoadIndex&) = default;
    ~RoadIndex() = default;

    [[nodiscard]] static RoadIndex build(const Graph& graph, const RoadGeometry& roads);
    /// Uses stored arrays. Throws GraphError unless they fit the roads.
    static RoadIndex from_views(const RoadGeometry& roads, std::span<const Entry> entries,
                                std::span<const Box> boxes, std::shared_ptr<const void> owner);

    [[nodiscard]] bool empty() const noexcept { return entries_.empty(); }
    [[nodiscard]] std::span<const Entry> entries() const noexcept { return entries_; }
    [[nodiscard]] std::span<const Box> boxes() const noexcept { return boxes_; }
    [[nodiscard]] std::size_t memory_bytes() const noexcept {
        return entries_.size_bytes() + boxes_.size_bytes();
    }

    /// Decides whether a road may be snapped to, for example "is not closed".
    using Accept = bool (*)(const void* context, RoadId road);

    /// The nearest accepted road within max_metres, the lowest road ID among
    /// equally near ones. `graph` and `roads` must be those it was built from.
    [[nodiscard]] std::optional<RoadSnap> nearest(const Graph& graph, const RoadGeometry& roads,
                                                  Coordinate point, double max_metres,
                                                  Accept accept = nullptr,
                                                  const void* context = nullptr) const;

private:
    void set_levels(std::size_t entry_count);

    std::span<const Entry> entries_;
    std::span<const Box> boxes_;
    std::vector<std::size_t> level_start_;  // into boxes_, lowest level first
    std::shared_ptr<const void> owner_;
};

}  // namespace router

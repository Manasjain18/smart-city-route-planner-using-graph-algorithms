#include "router/road_index.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <queue>
#include <utility>

#include "router/geo.hpp"
#include "router/graph_ops.hpp"

namespace router {
namespace {

constexpr double kRadians = 1e-7 * std::numbers::pi / 180.0;
constexpr double kMetresPerUnit = 6'371'008.8 * kRadians;

/// Point i of road r's line: an end node or a shape point.
struct Line {
    Coordinate first;
    std::span<const Coordinate> between;
    Coordinate last;
    [[nodiscard]] std::size_t segments() const noexcept { return between.size() + 1; }
    [[nodiscard]] Coordinate at(std::size_t i) const noexcept {
        if (i == 0) return first;
        return i <= between.size() ? between[i - 1] : last;
    }
};

Line line_of(const Graph& graph, const RoadGeometry& roads, RoadId r) {
    return {graph.coordinates()[roads.road(r).from], roads.shape(r),
            graph.coordinates()[roads.road(r).to]};
}

void grow(RoadIndex::Box& box, const RoadIndex::Box& other) {
    box.min_lat = std::min(box.min_lat, other.min_lat);
    box.min_lon = std::min(box.min_lon, other.min_lon);
    box.max_lat = std::max(box.max_lat, other.max_lat);
    box.max_lon = std::max(box.max_lon, other.max_lon);
}

constexpr RoadIndex::Box kEmptyBox{
    std::numeric_limits<std::int32_t>::max(), std::numeric_limits<std::int32_t>::max(),
    std::numeric_limits<std::int32_t>::min(), std::numeric_limits<std::int32_t>::min()};

std::size_t groups(std::size_t n) { return (n + RoadIndex::kFanout - 1) / RoadIndex::kFanout; }

}  // namespace

void RoadIndex::set_levels(std::size_t entry_count) {
    level_start_.clear();
    if (entry_count == 0) return;
    std::size_t total = 0;
    for (std::size_t n = groups(entry_count);; n = groups(n)) {
        level_start_.push_back(total);
        total += n;
        if (n <= kFanout) break;
    }
    level_start_.push_back(total);
}

RoadIndex RoadIndex::build(const Graph& graph, const RoadGeometry& roads) {
    std::vector<Entry> entries;
    std::vector<Coordinate> centres;
    std::vector<Box> run_boxes;
    for (RoadId r = 0; r < roads.road_count(); ++r) {
        const Line line = line_of(graph, roads, r);
        for (std::size_t first = 0; first < line.segments(); first += kRun) {
            Box box = kEmptyBox;
            const std::size_t end = std::min(line.segments(), first + kRun);
            for (std::size_t i = first; i <= end; ++i) {
                const Coordinate c = line.at(i);
                grow(box, {c.lat_e7, c.lon_e7, c.lat_e7, c.lon_e7});
            }
            entries.push_back({r, static_cast<std::uint32_t>(first)});
            run_boxes.push_back(box);
            centres.push_back(
                {static_cast<std::int32_t>((std::int64_t{box.min_lat} + box.max_lat) / 2),
                 static_cast<std::int32_t>((std::int64_t{box.min_lon} + box.max_lon) / 2)});
        }
    }
    const std::vector<NodeId> order = spatial_order(std::span<const Coordinate>(centres));

    struct Arrays {
        std::vector<Entry> entries;
        std::vector<Box> boxes;
    };
    const auto owned = std::make_shared<Arrays>();
    owned->entries.reserve(entries.size());
    for (const NodeId i : order) owned->entries.push_back(entries[i]);

    RoadIndex index;
    index.set_levels(entries.size());
    if (!entries.empty()) {
        owned->boxes.assign(index.level_start_.back(), kEmptyBox);
        for (std::size_t i = 0; i < order.size(); ++i) {
            grow(owned->boxes[i / kFanout], run_boxes[order[i]]);
        }
        for (std::size_t level = 1; level + 1 < index.level_start_.size(); ++level) {
            const std::size_t below = index.level_start_[level - 1];
            const std::size_t here = index.level_start_[level];
            for (std::size_t i = below; i < here; ++i) {
                grow(owned->boxes[here + (i - below) / kFanout], owned->boxes[i]);
            }
        }
    }
    index.entries_ = owned->entries;
    index.boxes_ = owned->boxes;
    index.owner_ = owned;
    return index;
}

RoadIndex RoadIndex::from_views(const RoadGeometry& roads, std::span<const Entry> entries,
                                std::span<const Box> boxes, std::shared_ptr<const void> owner) {
    RoadIndex index;
    index.set_levels(entries.size());
    const std::size_t expected = entries.empty() ? 0 : index.level_start_.back();
    if (boxes.size() != expected) throw GraphError("road index has the wrong number of boxes");
    for (const Entry& e : entries) {
        if (e.road >= roads.road_count() || e.first_segment > roads.shape(e.road).size()) {
            throw GraphError("road index entry outside the roads");
        }
    }
    index.entries_ = entries;
    index.boxes_ = boxes;
    index.owner_ = std::move(owner);
    return index;
}

std::optional<RoadSnap> RoadIndex::nearest(const Graph& graph, const RoadGeometry& roads,
                                           Coordinate point, double max_metres, Accept accept,
                                           const void* context) const {
    if (entries_.empty() || !(max_metres >= 0)) return std::nullopt;
    const double shrink = std::max(0.0, std::cos(point.lat_e7 * kRadians));
    const double limit = max_metres / kMetresPerUnit;

    // Everything below works in coordinate units on a flat map centred on the point.
    const auto x_of = [&](std::int32_t lon) {
        return (static_cast<double>(lon) - point.lon_e7) * shrink;
    };
    const auto y_of = [&](std::int32_t lat) {
        return static_cast<double>(lat) - point.lat_e7;
    };
    const auto box_distance = [&](const Box& b) {
        const double x = std::max({x_of(b.min_lon), -x_of(b.max_lon), 0.0});
        const double y = std::max({y_of(b.min_lat), -y_of(b.max_lat), 0.0});
        return x * x + y * y;
    };

    double best = limit * limit;
    bool found = false;
    RoadId best_road = 0;
    std::size_t best_segment = 0;
    double best_t = 0;

    const auto scan = [&](const Entry& entry) {
        if (accept != nullptr && !accept(context, entry.road)) return;
        const Line line = line_of(graph, roads, entry.road);
        const std::size_t end = std::min(line.segments(), std::size_t{entry.first_segment} + kRun);
        for (std::size_t i = entry.first_segment; i < end; ++i) {
            const Coordinate a = line.at(i);
            const Coordinate b = line.at(i + 1);
            const double ax = x_of(a.lon_e7);
            const double ay = y_of(a.lat_e7);
            const double dx = x_of(b.lon_e7) - ax;
            const double dy = y_of(b.lat_e7) - ay;
            const double squared = dx * dx + dy * dy;
            const double t =
                squared > 0 ? std::clamp(-(ax * dx + ay * dy) / squared, 0.0, 1.0) : 0.0;
            const double px = ax + t * dx;
            const double py = ay + t * dy;
            const double distance = px * px + py * py;
            const bool better =
                distance < best || (distance == best && (!found || entry.road < best_road ||
                                                         (entry.road == best_road &&
                                                          i < best_segment)));
            if (better) {
                best = distance;
                found = true;
                best_road = entry.road;
                best_segment = i;
                best_t = t;
            }
        }
    };

    // Best-first: always open the closest box left, and stop once even that is
    // farther than the best road found.
    struct Node {
        double distance;
        std::size_t level;
        std::size_t index;  // within its level
        bool operator<(const Node& other) const noexcept { return distance > other.distance; }
    };
    std::priority_queue<Node> queue;
    const std::size_t levels = level_start_.size() - 1;
    const std::size_t top = levels - 1;
    for (std::size_t i = 0; i < level_start_[top + 1] - level_start_[top]; ++i) {
        queue.push({box_distance(boxes_[level_start_[top] + i]), top, i});
    }
    while (!queue.empty()) {
        const Node node = queue.top();
        queue.pop();
        if (node.distance > best) break;
        const std::size_t first = node.index * kFanout;
        if (node.level == 0) {
            const std::size_t end = std::min(entries_.size(), first + kFanout);
            for (std::size_t i = first; i < end; ++i) scan(entries_[i]);
        } else {
            const std::size_t below = level_start_[node.level - 1];
            const std::size_t count = level_start_[node.level] - below;
            for (std::size_t i = first; i < std::min(count, first + kFanout); ++i) {
                queue.push({box_distance(boxes_[below + i]), node.level - 1, i});
            }
        }
    }
    if (!found) return std::nullopt;

    // Turn (segment, t) into a fraction of the road's length.
    const Line line = line_of(graph, roads, best_road);
    double before = 0;
    double total = 0;
    double on = 0;
    for (std::size_t i = 0; i < line.segments(); ++i) {
        const double metres = great_circle_m(line.at(i), line.at(i + 1));
        if (i < best_segment) before += metres;
        if (i == best_segment) on = metres;
        total += metres;
    }
    const Coordinate a = line.at(best_segment);
    const Coordinate b = line.at(best_segment + 1);
    RoadSnap snap;
    snap.road = best_road;
    snap.fraction = total > 0 ? std::clamp((before + best_t * on) / total, 0.0, 1.0) : 0.0;
    snap.point = {static_cast<std::int32_t>(std::llround(a.lat_e7 + best_t * (double(b.lat_e7) - a.lat_e7))),
                  static_cast<std::int32_t>(std::llround(a.lon_e7 + best_t * (double(b.lon_e7) - a.lon_e7)))};
    snap.distance_m = great_circle_m(point, snap.point);
    return snap;
}

}  // namespace router

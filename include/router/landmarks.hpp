#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

/// Stored landmark distance meaning "no path".
inline constexpr std::uint32_t kNoLandmarkPath = std::numeric_limits<std::uint32_t>::max();

/// More landmarks than this cost far more memory than they could repay.
inline constexpr std::size_t kMaxLandmarks = 64;

/// Precomputed distances between landmark nodes and every node, for one graph and
/// one metric. Rows are node-major: the values for node v and landmark i are at
/// [v * count() + i], so one bound evaluation reads adjacent memory.
class LandmarkTable {
public:
    LandmarkTable() = default;
    // Copy only, for the same reason as Graph.
    LandmarkTable(const LandmarkTable&) = default;
    LandmarkTable& operator=(const LandmarkTable&) = default;
    ~LandmarkTable() = default;

    /// Adopts ready-made arrays. Throws GraphError if the sizes disagree.
    LandmarkTable(Metric metric, std::uint64_t graph_fingerprint, std::size_t node_count,
                  std::vector<NodeId> landmarks, std::vector<std::uint32_t> from_landmark,
                  std::vector<std::uint32_t> to_landmark);

    /// Uses arrays owned by `owner` without copying them, with the same checks.
    static LandmarkTable from_views(Metric metric, std::uint64_t graph_fingerprint,
                                    std::size_t node_count, std::span<const NodeId> landmarks,
                                    std::span<const std::uint32_t> from_landmark,
                                    std::span<const std::uint32_t> to_landmark,
                                    std::shared_ptr<const void> owner);

    [[nodiscard]] Metric metric() const noexcept { return metric_; }
    [[nodiscard]] std::uint64_t graph_fingerprint() const noexcept { return fingerprint_; }
    [[nodiscard]] std::size_t node_count() const noexcept { return node_count_; }
    [[nodiscard]] std::size_t count() const noexcept { return landmarks_.size(); }
    [[nodiscard]] std::span<const NodeId> landmarks() const noexcept { return landmarks_; }
    [[nodiscard]] std::span<const std::uint32_t> from_landmark() const noexcept { return from_; }
    [[nodiscard]] std::span<const std::uint32_t> to_landmark() const noexcept { return to_; }
    [[nodiscard]] std::size_t memory_bytes() const noexcept;

private:
    void check() const;

    Metric metric_ = Metric::time;
    std::uint64_t fingerprint_ = 0;
    std::size_t node_count_ = 0;
    std::span<const NodeId> landmarks_;
    std::span<const std::uint32_t> from_;  // d(L, v)
    std::span<const std::uint32_t> to_;    // d(v, L)
    std::shared_ptr<const void> owner_;
};

/// Farthest-point selection: each landmark is the node farthest from those already
/// chosen, and a node none of them reaches counts as infinitely far. Only nodes
/// with outgoing arcs are candidates. Deterministic. May return fewer than
/// `count` landmarks on a very small graph.
[[nodiscard]] std::vector<NodeId> select_landmarks_farthest(const Graph& graph, Metric metric,
                                                            std::size_t count);

/// Runs one forward and one backward Dijkstra per landmark. Throws GraphError if
/// a finite distance does not fit in 32 bits, since clipping it would silently
/// break the bound, and std::out_of_range for a bad landmark ID.
[[nodiscard]] LandmarkTable build_landmarks(const Graph& graph, Metric metric,
                                            std::span<const NodeId> landmarks);

/// The ALT lower bound on d(v, target). By the triangle inequality, both
/// d(L,target) - d(L,v) and d(v,L) - d(target,L) are at most d(v,target).
/// The table must belong to the searched graph; RoutingEngine checks that.
class LandmarkBound {
public:
    LandmarkBound(const LandmarkTable& table, NodeId target) noexcept
        : from_(table.from_landmark().data()),
          to_(table.to_landmark().data()),
          count_(table.count()),
          target_(target) {}

    Cost operator()(NodeId v) const noexcept {
        const std::size_t row_v = std::size_t{v} * count_;
        const std::size_t row_t = std::size_t{target_} * count_;
        std::uint32_t best = 0;
        for (std::size_t i = 0; i < count_; ++i) {
            const std::uint32_t from_v = from_[row_v + i];
            const std::uint32_t from_t = from_[row_t + i];
            if (from_v != kNoLandmarkPath) {
                // L reaches v but not the target, so v cannot reach the target.
                if (from_t == kNoLandmarkPath) return kUnreachable;
                if (from_t > from_v && from_t - from_v > best) best = from_t - from_v;
            }
            const std::uint32_t to_v = to_[row_v + i];
            const std::uint32_t to_t = to_[row_t + i];
            if (to_t != kNoLandmarkPath) {
                // The target reaches L but v does not, so v cannot reach the target.
                if (to_v == kNoLandmarkPath) return kUnreachable;
                if (to_v > to_t && to_v - to_t > best) best = to_v - to_t;
            }
        }
        return best;
    }

private:
    const std::uint32_t* from_;
    const std::uint32_t* to_;
    std::size_t count_;
    NodeId target_;
};

}  // namespace router

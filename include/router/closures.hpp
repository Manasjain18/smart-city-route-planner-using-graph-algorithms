// Road closures and slowdowns, applied on top of the unchanged graph.
//
// Weights may only rise: a factor is 1 or more, or the road is closed. Landmark
// and straight-line bounds computed on the original weights therefore stay
// admissible and consistent, and need no recomputation.

#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "router/graph.hpp"
#include "router/types.hpp"

namespace router {

/// The state of one road, in hundredths: 100 is normal, 250 means 2.5 times as
/// slow, and 0 means closed.
using RoadFactor = std::uint16_t;
inline constexpr RoadFactor kClosed = 0;
inline constexpr RoadFactor kNormal = 100;
inline constexpr RoadFactor kSlowest = 10'000;  ///< 100 times as slow

/// An immutable set of closures. A query holds one from start to finish, so it
/// never sees a half-applied change.
class ClosureSnapshot {
public:
    explicit ClosureSnapshot(std::size_t road_count) : factors_(road_count, kNormal) {}

    [[nodiscard]] std::size_t road_count() const noexcept { return factors_.size(); }
    [[nodiscard]] RoadFactor factor(RoadId road) const noexcept { return factors_[road]; }
    [[nodiscard]] bool is_closed(RoadId road) const noexcept { return factors_[road] == kClosed; }
    /// Roads that differ from normal, in increasing order.
    [[nodiscard]] const std::vector<RoadId>& affected() const noexcept { return affected_; }

    /// The arc's cost under these closures, or nullopt if its road is closed.
    /// Slowdowns change travel time only, never distance. Rounds up, so a cost
    /// can never fall below the original.
    [[nodiscard]] std::optional<Cost> cost(const Arc& arc, Metric metric) const noexcept {
        const RoadFactor factor = factors_[arc.road];
        if (factor == kClosed) return std::nullopt;
        if (metric == Metric::distance) return arc.length_dm;
        return (Cost{arc.time_ms} * factor + kNormal - 1) / kNormal;
    }

private:
    friend class ClosureStore;
    std::vector<RoadFactor> factors_;
    std::vector<RoadId> affected_;
};

struct RoadChange {
    RoadId road = 0;
    RoadFactor factor = kNormal;  ///< kNormal restores the road
};

/// Holds the current snapshot. Readers take a shared pointer; a writer copies the
/// snapshot, edits the copy and swaps it in, so readers are never blocked for the
/// length of an update. Safe from any thread.
class ClosureStore {
public:
    explicit ClosureStore(std::size_t road_count);

    [[nodiscard]] std::shared_ptr<const ClosureSnapshot> current() const;

    /// Applies all changes as one step. Throws std::out_of_range for an unknown
    /// road and std::invalid_argument for a factor that would speed a road up or
    /// exceeds kSlowest; nothing is changed then.
    void apply(const std::vector<RoadChange>& changes);

private:
    mutable std::mutex current_mutex_;  // held only to copy or swap the pointer
    std::mutex writer_mutex_;           // one writer at a time
    std::shared_ptr<const ClosureSnapshot> current_;
};

}  // namespace router

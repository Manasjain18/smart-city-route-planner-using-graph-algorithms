#include "router/closures.hpp"

#include <algorithm>
#include <stdexcept>

namespace router {

ClosureStore::ClosureStore(std::size_t road_count)
    : current_(std::make_shared<const ClosureSnapshot>(road_count)) {}

std::shared_ptr<const ClosureSnapshot> ClosureStore::current() const {
    const std::scoped_lock lock(current_mutex_);
    return current_;
}

void ClosureStore::apply(const std::vector<RoadChange>& changes) {
    const std::scoped_lock writer(writer_mutex_);
    auto next = std::make_shared<ClosureSnapshot>(*current());
    for (const RoadChange& change : changes) {
        if (change.road >= next->factors_.size()) throw std::out_of_range("unknown road ID");
        if (change.factor != kClosed && (change.factor < kNormal || change.factor > kSlowest)) {
            throw std::invalid_argument("a road may only be closed, restored or slowed");
        }
        next->factors_[change.road] = change.factor;
        auto& affected = next->affected_;
        const auto at = std::lower_bound(affected.begin(), affected.end(), change.road);
        const bool listed = at != affected.end() && *at == change.road;
        if (change.factor == kNormal) {
            if (listed) affected.erase(at);
        } else if (!listed) {
            affected.insert(at, change.road);
        }
    }
    const std::scoped_lock lock(current_mutex_);
    current_ = std::move(next);
}

}  // namespace router
